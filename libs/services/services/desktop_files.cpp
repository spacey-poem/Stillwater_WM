#include "services/desktop_files.hpp"
#include "util/account.hpp"
#include "util/media_kind.hpp"

#include "util/desktop_launcher.hpp"
#include "util/icon_theme_spec.hpp"
#include "util/icons.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <map>
#include <poll.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr size_t kMaxShelf = 200;  // desktopshelf.cpp's kMaxEntries
constexpr int kSettleMs = 150;

std::string home() { return stillwater::account::home(); }

std::string envOr(const char *name, const std::string &fallback) {
    const char *v = std::getenv(name);
    return v && *v ? std::string(v) : fallback;
}

std::vector<std::string> dataDirs() {
    std::vector<std::string> out{stillwater::account::dataHome()};
    const std::string all = envOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share");
    std::stringstream ss(all);
    for (std::string d; std::getline(ss, d, ':');)
        if (!d.empty()) out.push_back(d);
    return out;
}

std::string dirOf(const std::string &p) {
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? "." : slash == 0 ? "/" : p.substr(0, slash);
}

// mkdir -p.
void makeDirs(const std::string &dir) {
    for (size_t i = 1; i <= dir.size(); ++i)
        if (i == dir.size() || dir[i] == '/') ::mkdir(dir.substr(0, i).c_str(), 0700);
}

// The folder itself, or its nearest ancestor that exists (watched until it comes).
std::string nearestExisting(std::string dir) {
    struct stat st{};
    while (dir.size() > 1 && ::stat(dir.c_str(), &st) != 0) dir = dirOf(dir);
    return dir;
}

std::string baseOf(const std::string &p) {
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Natural order, ignoring case: "file2" before "file10".
bool naturalLess(const std::string &a, const std::string &b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const unsigned char ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            size_t ei = i, ej = j;
            while (ei < a.size() && std::isdigit(static_cast<unsigned char>(a[ei]))) ++ei;
            while (ej < b.size() && std::isdigit(static_cast<unsigned char>(b[ej]))) ++ej;
            std::string na = a.substr(i, ei - i), nb = b.substr(j, ej - j);
            na.erase(0, std::min(na.find_first_not_of('0'), na.size()));
            nb.erase(0, std::min(nb.find_first_not_of('0'), nb.size()));
            if (na.size() != nb.size()) return na.size() < nb.size();
            if (na != nb) return na < nb;
            i = ei, j = ej;
            continue;
        }
        const int la = std::tolower(ca), lb = std::tolower(cb);
        if (la != lb) return la < lb;
        ++i, ++j;
    }
    return a.size() - i < b.size() - j;
}

// Network and FUSE mounts: inotify tells nothing there, and touching them can block.
bool remote(const std::string &path) {
    struct statfs fs{};
    if (::statfs(path.c_str(), &fs) != 0) return false;
    switch (static_cast<unsigned long>(fs.f_type)) {
    case 0x6969:      // NFS
    case 0x65735546:  // FUSE
    case 0x517B:      // SMB
    case 0xFF534D42:  // CIFS
    case 0xFE534D42:  // SMB2
        return true;
    default:
        return false;
    }
}

// ---- MIME types: the shared-mime-info globs, no GIO ----------------------------------------

struct Glob {
    int weight = 50;
    std::string mime, pattern;
    bool caseSensitive = false;
};

class Mime {
public:
    void load() {
        if (loaded_) return;
        loaded_ = true;
        const auto dirs = dataDirs();
        // Lower-priority dirs first, so the user's own definitions win ties by coming later.
        for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
            std::ifstream f(*it + "/mime/globs2");
            for (std::string line; std::getline(f, line);) {
                if (line.empty() || line[0] == '#') continue;
                std::stringstream ss(line);
                std::string w, mime, pat, flags;
                std::getline(ss, w, ':');
                std::getline(ss, mime, ':');
                std::getline(ss, pat, ':');
                std::getline(ss, flags, ':');
                if (mime.empty() || pat.empty()) continue;
                Glob g{std::atoi(w.c_str()), mime, pat, flags.find("cs") != std::string::npos};
                if (!g.caseSensitive) g.pattern = lower(g.pattern);
                if (pat.size() > 2 && pat[0] == '*' && pat[1] == '.' && pat.find_first_of("*?[", 2) == std::string::npos)
                    ext_[g.pattern.substr(2)].push_back(g);
                else
                    other_.push_back(g);
            }
            std::ifstream ic(*it + "/mime/icons");
            for (std::string line; std::getline(ic, line);)
                if (const size_t c = line.find(':'); c != std::string::npos) icons_[line.substr(0, c)] = line.substr(c + 1);
            std::ifstream gi(*it + "/mime/generic-icons");
            for (std::string line; std::getline(gi, line);)
                if (const size_t c = line.find(':'); c != std::string::npos) generic_[line.substr(0, c)] = line.substr(c + 1);
        }
    }

    std::string typeOf(const std::string &name) const {
        const std::string lname = lower(name);
        const Glob *best = nullptr;
        auto consider = [&](const Glob &g) {
            if (!best || g.weight > best->weight || (g.weight == best->weight && g.pattern.size() > best->pattern.size())) best = &g;
        };
        // Every suffix after a dot ("tar.gz", then "gz").
        for (size_t dot = lname.find('.'); dot != std::string::npos; dot = lname.find('.', dot + 1)) {
            auto it = ext_.find(lname.substr(dot + 1));
            if (it == ext_.end()) continue;
            for (const Glob &g : it->second)
                if (!g.caseSensitive || name.substr(dot + 1) == g.pattern.substr(2)) consider(g);
        }
        for (const Glob &g : other_)
            if (match(g.pattern, g.caseSensitive ? name : lname)) consider(g);
        return best ? best->mime : "";
    }

    // The theme icon names to try for a type, best first.
    std::vector<std::string> iconNames(const std::string &mime) const {
        std::vector<std::string> out;
        if (mime.empty()) return {"text-x-generic", "unknown"};
        if (auto it = icons_.find(mime); it != icons_.end()) out.push_back(it->second);
        std::string dashed = mime;
        std::replace(dashed.begin(), dashed.end(), '/', '-');
        out.push_back(dashed);
        if (auto it = generic_.find(mime); it != generic_.end()) out.push_back(it->second);
        out.push_back(mime.substr(0, mime.find('/')) + "-x-generic");
        out.emplace_back("text-x-generic");
        return out;
    }

private:
    // fnmatch for globs2's patterns: * ? and [...].
    static bool match(const std::string &p, const std::string &s, size_t pi = 0, size_t si = 0) {
        while (pi < p.size()) {
            if (p[pi] == '*') {
                for (size_t k = si; k <= s.size(); ++k)
                    if (match(p, s, pi + 1, k)) return true;
                return false;
            }
            if (si >= s.size()) return false;
            if (p[pi] == '?') {
                ++pi, ++si;
            } else if (p[pi] == '[') {
                const size_t end = p.find(']', pi + 1);
                if (end == std::string::npos) return false;
                bool hit = false;
                for (size_t k = pi + 1; k < end; ++k)
                    if (k + 2 < end && p[k + 1] == '-') {
                        if (s[si] >= p[k] && s[si] <= p[k + 2]) hit = true;
                        k += 2;
                    } else if (p[k] == s[si]) {
                        hit = true;
                    }
                if (!hit) return false;
                pi = end + 1, ++si;
            } else {
                if (p[pi] != s[si]) return false;
                ++pi, ++si;
            }
        }
        return si == s.size();
    }

    bool loaded_ = false;
    std::map<std::string, std::vector<Glob>> ext_;
    std::vector<Glob> other_;
    std::map<std::string, std::string> icons_, generic_;
};

std::string firstIcon(const std::vector<std::string> &names, const char *context) {
    for (const std::string &n : names)
        if (std::string p = iface::themeIconPath(n, context); !p.empty()) return p;
    return "";
}

std::string fileIcon(Mime &mime, const std::string &path, bool isDir) {
    if (isDir) {
        if (path == home()) return firstIcon({"user-home", "folder-home", "folder"}, "Places");
        return firstIcon({"folder"}, "Places");
    }
    mime.load();
    const std::string type = mime.typeOf(baseOf(path));
    std::string p = firstIcon(mime.iconNames(type), "MimeTypes");
    if (p.empty()) p = firstIcon({"unknown", "text-x-generic"}, "MimeTypes");
    return p;
}

// Entries in the trash (counted to 16: past 15 it is full).
size_t trashCount() {
    DIR *d = ::opendir(DesktopFiles::trashFiles().c_str());
    if (!d) return 0;
    size_t n = 0;
    while (dirent *e = ::readdir(d))
        if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0 && ++n > 15) break;
    ::closedir(d);
    return n;
}

std::vector<DesktopEntry> scanFolder(Mime &mime, const std::string &folder) {
    std::vector<DesktopEntry> out;
    if (folder.empty()) return out;
    const size_t trashed = trashCount();
    out.push_back({home(), "Home", firstIcon({"user-home", "folder-home", "folder"}, "Places"), "home", "", "", 0, 0, false, "folder-home"});
    out.push_back({"trash:///", "Trash", firstIcon({trashed ? "user-trash-full" : "user-trash", "user-trash"}, "Places"), "trash", "", "", 0, 0, false,
                   icons::trashIconFor(trashed)});
    std::vector<DesktopEntry> dirs, files;
    if (DIR *d = ::opendir(folder.c_str())) {
        while (dirent *e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name.empty() || name[0] == '.') continue;
            const std::string path = folder + "/" + name;
            struct stat st{};
            if (::stat(path.c_str(), &st) != 0) continue;
            DesktopEntry de{path, name, "", "file", "", "", 0, 0, false};
            if (S_ISDIR(st.st_mode)) {
                de.kind = "dir";
                de.icon = fileIcon(mime, path, true);
                de.glyph = icons::folderIconFor(name);
                dirs.push_back(std::move(de));
                continue;
            }
            if (auto l = launcher::resolve(path, st)) {
                de.kind = l->kind;
                if (!l->name.empty()) de.name = l->name;
                de.target = l->target;
                de.icon = l->icon;
            }
            if (de.icon.empty()) de.icon = fileIcon(mime, path, false);
            // Fill thumbnail metadata for plain files (not launchers/links – those show their own icon)
            if (de.kind == "file") {
                mime.load();
                de.mime  = mime.typeOf(baseOf(path));
                de.mtime = int64_t(st.st_mtime);
                de.size  = int64_t(st.st_size);
                de.thumbable = de.mime.rfind("image/", 0) == 0 ||
                               de.mime.rfind("video/", 0) == 0 ||
                               de.mime.rfind("audio/", 0) == 0 ||
                               stillwater::media::isAudio(de.mime, path) ||
                               de.mime == "application/pdf";
            }
            files.push_back(std::move(de));
        }
        ::closedir(d);
    }
    auto byName = [](const DesktopEntry &a, const DesktopEntry &b) { return naturalLess(a.name, b.name); };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    out.insert(out.end(), dirs.begin(), dirs.end());
    out.insert(out.end(), files.begin(), files.end());
    return out;
}

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

struct RawShelf {
    std::string path, appId;
    int64_t added = 0;
};

std::vector<RawShelf> readShelf() {
    std::vector<RawShelf> out;
    const json::Value root = json::parse(readFile(DesktopFiles::shelfFile()));
    const json::Value *entries = root.get("entries");
    if (!entries || !entries->isArray()) return out;
    for (const json::Value &e : entries->a) {
        RawShelf r{e.str("path"), e.str("app_id"), int64_t(e.num("added"))};
        if (!r.path.empty()) out.push_back(std::move(r));
    }
    return out;
}

// As QJsonDocument::toJson() indents, so a diff against the shell's own writes stays small.
bool writeShelf(const std::vector<RawShelf> &entries) {
    std::string o = "{\n    \"entries\": [\n";
    for (size_t i = 0; i < entries.size(); ++i) {
        const RawShelf &e = entries[i];
        o += "        {\n            \"added\": " + json::number(double(e.added)) + ",\n            \"app_id\": " + json::quote(e.appId) +
             ",\n            \"path\": " + json::quote(e.path) + "\n        }" + (i + 1 < entries.size() ? ",\n" : "\n");
    }
    o += "    ]\n}\n";
    const std::string path = DesktopFiles::shelfFile();
    makeDirs(dirOf(path));
    const std::string tmp = path + ".tmp-" + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << o;
        if (!f.good()) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

std::string comment(const std::string &path) {
    char buf[4096];
    const ssize_t n = ::getxattr(path.c_str(), "user.xdg.comment", buf, sizeof buf);
    if (n <= 0) return "";
    std::string s(buf, size_t(n));
    while (!s.empty() && (s.back() == '\0' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

std::vector<ShelfEntry> scanShelf(Mime &mime) {
    std::vector<ShelfEntry> out;
    for (const RawShelf &r : readShelf()) {
        ShelfEntry e;
        e.path = r.path, e.appId = r.appId, e.added = r.added;
        e.name = baseOf(r.path);
        struct stat st{};
        e.exists = ::stat(r.path.c_str(), &st) == 0;
        e.isDir = e.exists && S_ISDIR(st.st_mode);
        if (e.exists) e.comment = comment(r.path);
        e.icon = fileIcon(mime, r.path, e.isDir);
        // Fill thumbnail metadata for existing non-directory files
        if (e.exists && !e.isDir) {
            mime.load();
            e.mime  = mime.typeOf(baseOf(r.path));
            e.mtime = int64_t(st.st_mtime);
            e.size  = int64_t(st.st_size);
            e.thumbable = e.mime.rfind("image/", 0) == 0 ||
                          e.mime.rfind("video/", 0) == 0 ||
                          e.mime.rfind("audio/", 0) == 0 ||
                          stillwater::media::isAudio(e.mime, r.path) ||
                          e.mime == "application/pdf";
        }
        out.push_back(std::move(e));
    }
    return out;
}

}  // namespace

std::string DesktopFiles::shelfFile() { return stillwater::account::dataHome() + "/MyShell/TelemetryService/desktop_shelf.json"; }

std::string DesktopFiles::trashFiles() { return stillwater::account::dataHome() + "/Trash/files"; }

// XDG_DESKTOP_DIR from user-dirs.dirs, else ~/Desktop (QStandardPaths::DesktopLocation).
std::string DesktopFiles::desktopFolder() {
    const std::string h = home();
    std::string dir = h + "/Desktop";
    std::ifstream f(stillwater::account::configHome() + "/user-dirs.dirs");
    for (std::string line; std::getline(f, line);) {
        if (line.rfind("XDG_DESKTOP_DIR=", 0) != 0) continue;
        std::string v = line.substr(16);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = h + v.substr(5);
        if (!v.empty()) dir = v;
    }
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    if (dir == h) return "";
    return dir;
}

DesktopFiles::DesktopFiles() {
    wakeFd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    outFd_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wakeFd_ < 0 || outFd_ < 0) return;
    thread_ = std::thread([this] { run(); });
}

DesktopFiles::~DesktopFiles() {
    stop_ = true;
    wake();
    if (thread_.joinable()) thread_.join();
    if (wakeFd_ >= 0) ::close(wakeFd_);
    if (outFd_ >= 0) ::close(outFd_);
}

void DesktopFiles::wake() {
    if (wakeFd_ < 0) return;
    const uint64_t one = 1;
    [[maybe_unused]] const ssize_t n = ::write(wakeFd_, &one, sizeof one);
}

void DesktopFiles::refresh() { wake(); }

bool DesktopFiles::take(DesktopSnapshot &out) {
    uint64_t v;
    while (::read(outFd_, &v, sizeof v) > 0) {
    }
    std::lock_guard<std::mutex> lk(mu_);
    if (!fresh_) return false;
    fresh_ = false;
    out = ready_;
    return true;
}

int DesktopFiles::shelfAdd(const std::string &appId, const std::vector<std::string> &paths) {
    std::vector<RawShelf> entries = readShelf();
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    int added = 0;
    // Reversed, so a multi-file drop keeps its own order at the top.
    for (auto it = paths.rbegin(); it != paths.rend(); ++it) {
        std::string p = *it;
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        if (p.empty() || p[0] != '/') continue;
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const RawShelf &e) { return e.path == p; }), entries.end());
        entries.insert(entries.begin(), {p, appId, now});
        ++added;
    }
    if (entries.size() > kMaxShelf) entries.resize(kMaxShelf);
    if (added && writeShelf(entries)) wake();
    return added;
}

void DesktopFiles::shelfRemove(const std::string &path) {
    std::vector<RawShelf> entries = readShelf();
    const size_t before = entries.size();
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const RawShelf &e) { return e.path == path; }), entries.end());
    if (entries.size() != before && writeShelf(entries)) wake();
}

void DesktopFiles::run() {
    Mime mime;
    const int in = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    std::map<std::string, int> watches;  // dir -> wd
    constexpr uint32_t kMask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    DesktopSnapshot last;
    bool first = true;
    bool due = true;  // a scan is owed
    auto rewatch = [&](const DesktopSnapshot &snap) {
        if (in < 0) return;
        std::vector<std::string> want;
        if (!snap.folder.empty()) want.push_back(nearestExisting(snap.folder));
        want.push_back(nearestExisting(trashFiles()));
        want.push_back(nearestExisting(dirOf(shelfFile())));
        for (const ShelfEntry &e : snap.shelf) {
            const std::string d = dirOf(e.path);
            if (!remote(d)) want.push_back(d);
            if (e.isDir && !remote(e.path)) want.push_back(e.path);
        }
        std::sort(want.begin(), want.end());
        want.erase(std::unique(want.begin(), want.end()), want.end());
        for (auto it = watches.begin(); it != watches.end();) {
            if (!std::binary_search(want.begin(), want.end(), it->first)) {
                ::inotify_rm_watch(in, it->second);
                it = watches.erase(it);
            } else {
                ++it;
            }
        }
        for (const std::string &d : want) {
            if (watches.count(d)) continue;
            const int wd = ::inotify_add_watch(in, d.c_str(), kMask | IN_ONLYDIR);
            if (wd >= 0) watches[d] = wd;
        }
    };
    while (!stop_) {
        if (due) {
            due = false;
            DesktopSnapshot snap;
            snap.folder = desktopFolder();
            snap.icons = scanFolder(mime, snap.folder);
            snap.shelf = scanShelf(mime);
            rewatch(snap);
            if (first || !(snap == last)) {
                first = false;
                last = snap;
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    ready_ = std::move(snap);
                    fresh_ = true;
                }
                const uint64_t one = 1;
                [[maybe_unused]] const ssize_t n = ::write(outFd_, &one, sizeof one);
            }
        }
        pollfd fds[2] = {{wakeFd_, POLLIN, 0}, {in, POLLIN, 0}};
        // A periodic look as well (a remote shelf entry, a watch that couldn't be added).
        const int r = ::poll(fds, in >= 0 ? 2 : 1, 30000);
        if (stop_) break;
        if (r == 0) {
            due = true;
            continue;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & POLLIN) {
            uint64_t v;
            while (::read(wakeFd_, &v, sizeof v) > 0) {
            }
            due = true;
        }
        if (in >= 0 && (fds[1].revents & POLLIN)) {
            // Let a burst (a copy of many files, an editor's save) settle, then rescan once.
            do {
                alignas(inotify_event) char buf[16384];
                while (::read(in, buf, sizeof buf) > 0) {
                }
                pollfd p{in, POLLIN, 0};
                if (::poll(&p, 1, kSettleMs) <= 0 || stop_) break;
            } while (!stop_);
            due = true;
        }
    }
    if (in >= 0) ::close(in);
}

std::string fileMimeType(const std::string &path) {
    thread_local Mime mime;
    mime.load();
    return mime.typeOf(baseOf(path));
}

std::string fileIconPath(const std::string &path) {
    thread_local Mime mime;
    return fileIcon(mime, path, false);
}

std::string fileRevealCommand(const std::string &path) {
    std::string url = "file://";
    static const char *hex = "0123456789ABCDEF";
    for (const char ch : path) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') url += char(c);
        else url += '%', url += hex[c >> 4], url += hex[c & 15];
    }
    const size_t slash = path.rfind('/');
    const std::string dir = slash == std::string::npos || slash == 0 ? "/" : path.substr(0, slash);
    std::string q = "'";
    for (const char c : dir) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    q += "'";
    return "gdbus call --session --dest org.freedesktop.FileManager1 --object-path /org/freedesktop/FileManager1 "
           "--method org.freedesktop.FileManager1.ShowItems \"['" + url + "']\" '' >/dev/null 2>&1 || xdg-open " + q;
}

}  // namespace stillwater::svc
