#include "fs_model.hpp"
#include "app_storage.hpp"
#include "folder_style.hpp"
#include "archives.hpp"
#include "plugins/archive_wasm_plugin.hpp"
#include "file_mime.hpp"
#include "fsguard.hpp"
#include "picker.hpp"
#include "plugin_registry.hpp"
#include "sd_detect.hpp"
#include "spawn.hpp"
#include "stacks.hpp"
#include "tracker_index.hpp"

#include "util/account.hpp"
#include "util/desktop_launcher.hpp"
#include "util/icon_theme_spec.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <mntent.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <thread>
#include <cerrno>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

namespace files {

namespace fs = std::filesystem;

namespace {

std::string urlDecode(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            auto hexVal = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int h1 = hexVal(in[i + 1]);
            int h2 = hexVal(in[i + 2]);
            if (h1 >= 0 && h2 >= 0) {
                out.push_back(static_cast<char>((h1 << 4) | h2));
                i += 2;
                continue;
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

std::string getHomeDir() {
    const char *h = std::getenv("HOME");
    return h ? std::string(h) : "/home";
}

std::string toLower(std::string_view s) {
    std::string res;
    res.reserve(s.size());
    for (char c : s) res.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    return res;
}

// Case-insensitive natural-like comparison
bool compareNames(const std::string &a, const std::string &b) {
    auto itA = a.begin(), itB = b.begin();
    while (itA != a.end() && itB != b.end()) {
        const char ca = char(std::tolower(static_cast<unsigned char>(*itA)));
        const char cb = char(std::tolower(static_cast<unsigned char>(*itB)));
        if (ca != cb) return ca < cb;
        ++itA; ++itB;
    }
    return a.size() < b.size();
}

std::string detectMime(const std::string &name, bool isDir) {
    if (isDir) return "inode/directory";
    const size_t dot = name.find_last_of('.');
    const std::string ext = (dot != std::string::npos) ? toLower(name.substr(dot + 1)) : "";
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "gif") return "image/gif";
    if (ext == "webp") return "image/webp";
    if (ext == "bmp") return "image/bmp";
    if (ext == "ico") return "image/x-icon";
    if (ext == "mp4" || ext == "m4v") return "video/mp4";
    if (ext == "mkv") return "video/x-matroska";
    if (ext == "webm") return "video/webm";
    if (ext == "avi") return "video/x-msvideo";
    if (ext == "mov") return "video/quicktime";
    if (ext == "pdf") return "application/pdf";
    if (ext == "mp3") return "audio/mpeg";
    if (ext == "wav") return "audio/wav";
    if (ext == "ogg" || ext == "oga") return "audio/ogg";
    if (ext == "flac") return "audio/flac";
    if (ext == "m4a") return "audio/mp4";
    if (ext == "aac") return "audio/aac";
    if (ext == "opus") return "audio/opus";
    if (ext == "wma") return "audio/x-ms-wma";
    if (ext == "aiff" || ext == "aif") return "audio/x-aiff";
    if (ext == "ape") return "audio/x-ape";
    if (ext == "txt") return "text/plain";
    if (ext == "html" || ext == "htm") return "text/html";
    if (ext == "json") return "application/json";
    if (ext == "geojson") return "application/geo+json";
    if (ext == "gpx") return "application/gpx+xml";
    if (ext == "kml") return "application/vnd.google-earth.kml+xml";
    if (ext == "kmz") return "application/vnd.google-earth.kmz";
    if (ext == "sql") return "application/sql";
    if (ext == "csv") return "text/csv";
    if (ext == "tsv") return "text/tab-separated-values";
    if (ext == "zip") return "application/zip";
    if (ext == "tar" || ext == "gz" || ext == "xz") return "application/x-archive";
    // Everything else the system's shared-mime-info knows by name (.py, .md, .docx, Makefile, …)
    if (std::string m = mime::byName(name); !m.empty()) return m;
    return "application/octet-stream";
}

std::string unescapeMount(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size() &&
            s[i+1] >= '0' && s[i+1] <= '7' &&
            s[i+2] >= '0' && s[i+2] <= '7' &&
            s[i+3] >= '0' && s[i+3] <= '7') {
            int c = ((s[i+1] - '0') << 6) | ((s[i+2] - '0') << 3) | (s[i+3] - '0');
            out.push_back(static_cast<char>(c));
            i += 3;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

std::string freeText(const std::string &path) {
    struct statvfs st{};
    if (::statvfs(path.c_str(), &st) != 0) return "";
    if (st.f_blocks == 0) return "";
    const int64_t total = int64_t(st.f_blocks) * int64_t(st.f_frsize);
    const int64_t free = int64_t(st.f_bavail) * int64_t(st.f_frsize);
    if (total <= 0) return "";

    auto fmt = [](int64_t bytes) -> std::string {
        if (bytes <= 0) return "0 GB";
        const double d = double(bytes);
        char buf[32];
        if (d >= 9.5e11) {
            snprintf(buf, sizeof(buf), "%d TB", int(std::round(d / 1e12)));
        } else if (d >= 9.5e8) {
            snprintf(buf, sizeof(buf), "%d GB", int(std::round(d / 1e9)));
        } else if (d >= 9.5e5) {
            snprintf(buf, sizeof(buf), "%d MB", int(std::round(d / 1e6)));
        } else {
            snprintf(buf, sizeof(buf), "%d KB", int(std::round(d / 1e3)));
        }
        return buf;
    };

    return fmt(free) + " free of " + fmt(total);
}

}  // namespace

std::string FsModel::getHomeDir() {
    return ::files::getHomeDir();
}

std::string FsModel::detectMime(const std::string &name, bool isDir) {
    return ::files::detectMime(name, isDir);
}

std::vector<PlaceItem> FsModel::loadDevices() const {
    std::vector<PlaceItem> out;
    std::unordered_set<std::string> seen;

    // Root filesystem: "Computer"
    PlaceItem comp;
    comp.id = "dev_computer";
    comp.section = "Devices";
    comp.name = "Computer";
    comp.icon = "computer";
    comp.path = "/";
    comp.subtitle = freeText("/");
    comp.ejectable = false;
    comp.removable = false;
    out.push_back(std::move(comp));
    seen.insert("/");

    FILE *f = setmntent("/proc/self/mounts", "r");
    if (!f) return out;

    struct mntent m;
    char buf[4096];
    while (getmntent_r(f, &m, buf, sizeof(buf))) {
        if (!m.mnt_dir) continue;
        std::string root = unescapeMount(m.mnt_dir);
        if (seen.count(root)) continue;

        const bool media = (root.rfind("/run/media/", 0) == 0 || root.rfind("/media/", 0) == 0);
        const bool inMnt = (root.rfind("/mnt/", 0) == 0);
        const std::string mtype = m.mnt_type ? m.mnt_type : "";
        if (mtype == "fuse.myshell-drive") continue;  // shown under Cloud by the plugin, not Devices
        bool network = false;
        for (const char *prefix : {"nfs", "cifs", "smb", "sshfs", "rclone", "fuse.sshfs", "fuse.rclone", "9p", "davfs",
                                   "fuse.s3fs", "afs", "ceph"}) {
            if (mtype.rfind(prefix, 0) == 0) { network = true; break; }
        }

        if (!media && !inMnt && !network) continue;
        seen.insert(root);

        const std::string source = m.mnt_fsname ? m.mnt_fsname : "";
        const bool sd = isSdCardSource(source);
        const bool optical = (mtype == "iso9660" || mtype == "udf" || source.rfind("/dev/sr", 0) == 0);

        PlaceItem p;
        p.id = "dev_" + std::to_string(out.size());
        p.section = "Devices";
        p.path = root;
        // Not asked of a network mount: statvfs on one whose server went away never returns
        // and a local one that stopped answering (a USB disk mid-reset) gets none after 300 ms
        p.subtitle = network ? std::string()
                             : fsguard::call<std::string>(root, std::string(), [root] { return freeText(root); }, 300);

        std::string name = fs::path(root).filename().string();
        if (name.empty()) name = root;
        p.name = name;

        if (network) p.icon = "lan";
        else if (sd) p.icon = "sd_card";
        else if (optical) p.icon = "disc_full";
        else if (media) p.icon = "usb";
        else p.icon = "hard_drive";

        p.ejectable = media;
        p.removable = false;
        out.push_back(std::move(p));
    }
    endmntent(f);

    return out;
}

std::vector<PlaceItem> FsModel::loadShortcuts() const {
    std::vector<PlaceItem> out;
    const std::string configHome = getHomeDir() + "/.config";
    const std::string bpath = configHome + "/gtk-3.0/bookmarks";

    std::ifstream f(bpath);
    if (!f.is_open()) return out;

    const std::string home = getHomeDir();
    std::unordered_set<std::string> builtIn = {
        home,
        xdgDir("DESKTOP"),
        xdgDir("DOCUMENTS"),
        xdgDir("DOWNLOAD"),
        xdgDir("PICTURES"),
        xdgDir("MUSIC"),
        xdgDir("VIDEOS"),
        home + "/.local/share/Trash/files",
        "/"
    };

    std::string line;
    size_t count = 0;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        size_t start = 0;
        while (start < line.size() && line[start] == ' ') start++;
        if (start >= line.size() || line[start] == '#') continue;
        std::string trimmed = line.substr(start);

        size_t sp = trimmed.find(' ');
        std::string urlStr = (sp == std::string::npos) ? trimmed : trimmed.substr(0, sp);
        std::string customName = (sp == std::string::npos) ? "" : trimmed.substr(sp + 1);

        if (urlStr.rfind("file://", 0) != 0) continue;
        std::string path = urlDecode(urlStr.substr(7));
        while (path.size() > 1 && path.back() == '/') path.pop_back();

        if (builtIn.count(path)) continue;

        std::string name;
        if (!customName.empty()) {
            name = customName;
        } else {
            name = fs::path(path).filename().string();
            if (name.empty()) name = path;
        }

        std::error_code ec;
        const bool exists = fs::is_directory(path, ec);

        PlaceItem p;
        p.id = "shortcut_" + std::to_string(++count);
        p.section = "Shortcuts";
        p.name = name;
        p.path = path;
        p.icon = exists ? "folder" : "folder_off";
        p.subtitle = "";
        p.ejectable = false;
        p.removable = true;
        out.push_back(std::move(p));
    }
    return out;
}

void FsModel::refreshPlaces() {
    places_.clear();
    const std::string home = getHomeDir();

    // 1. Places section
    places_.push_back({"recent", "Places", "Recent", "schedule", "recent:///", "", false, false});
    places_.push_back({"home", "Places", "Home", "home", home, "", false, false});

    struct StandardPlace {
        const char *id;
        const char *name;
        const char *icon;
        const char *key;   // user-dirs.dirs
    };
    const StandardPlace kPlaces[] = {
        {"desktop",   "Desktop",   "desktop_windows", "DESKTOP"},
        {"documents", "Documents", "description",     "DOCUMENTS"},
        {"downloads", "Downloads", "download",        "DOWNLOAD"},
        {"pictures",  "Pictures",  "image",           "PICTURES"},
        {"music",     "Music",     "music_note",      "MUSIC"},
        {"videos",    "Videos",    "movie",           "VIDEOS"},
    };

    std::unordered_set<std::string> shown;
    for (const auto &sp : kPlaces) {
        const std::string p = xdgDir(sp.key);
        std::error_code ec;
        // A folder set to $HOME means "none" (user-dirs.dirs does that for a disabled one)
        if (p == home || shown.count(p) || !fs::is_directory(p, ec)) continue;
        shown.insert(p);
        // The folder's own name when the user's locale named it (Bilder, Téléchargements)
        std::string name = fs::path(p).filename().string();
        if (name.empty() || name == sp.name) name = sp.name;
        places_.push_back({sp.id, "Places", name, sp.icon, p, "", false, false});
    }

    const std::string trash = picker::trashFolder();
    places_.push_back({"trash", "Places", "Trash", "delete_outline", trash, "", false, false});

    // Not a place: an app's encrypted storage, opened once a stack of its is shown (app_storage.hpp)
    appstorage::closeIfLocked();

    // 2. Devices section
    auto devs = loadDevices();
    for (auto &d : devs) {
        places_.push_back(std::move(d));
    }

    // 3. Shortcuts section
    auto shortcuts = loadShortcuts();
    for (auto &s : shortcuts) {
        places_.push_back(std::move(s));
    }

    // 4. Cloud section (from plugins)
    if (registry_) {
        for (const auto &p : registry_->plugins()) {
            auto cloudPlaces = p->sidebarPlaces();
            for (auto &cp : cloudPlaces) {
                if (cp.section.empty()) cp.section = p->sidebarSection();
                places_.push_back(std::move(cp));
            }
        }
    }

    // 5. Mounted Google Drive FUSE roots (fuse.myshell-drive), in case a plugin doesn't expose
    // them via namedRoots() or uses a virtual URI in sidebarPlaces().
    driveMounts_.clear();
    if (FILE *f = setmntent("/proc/self/mounts", "r")) {
        struct mntent m;
        char buf[4096];
        while (getmntent_r(f, &m, buf, sizeof(buf))) {
            if (!m.mnt_dir || !m.mnt_type) continue;
            if (std::string_view(m.mnt_type) != "fuse.myshell-drive") continue;
            std::string root = unescapeMount(m.mnt_dir);
            while (root.size() > 1 && root.back() == '/') root.pop_back();
            if (root.empty() || root == "/") continue;
            PlaceItem dp;
            dp.id = "drive_" + std::to_string(driveMounts_.size());
            dp.section = "Cloud";
            dp.path = root;
            dp.icon = "cloud";
            dp.name = fs::path(root).filename().string();
            if (dp.name.empty()) dp.name = "Google Drive";
            for (const auto &pl : places_) {
                if (pl.path == root && !pl.name.empty()) {
                    dp.name = pl.name;
                    if (!pl.icon.empty()) dp.icon = pl.icon;
                    break;
                }
            }
            driveMounts_.push_back(std::move(dp));
        }
        endmntent(f);
    }
}

void FsModel::setPluginRegistry(PluginRegistry *reg) {
    registry_ = reg;
    refreshPlaces();
}

void FsModel::initPlaces() {
    refreshPlaces();
}

FsModel::FsModel() {
    initPlaces();
}

FsModel::~FsModel() = default;

std::vector<PlaceItem> FsModel::mountRoots() const {
    std::vector<PlaceItem> out;
    std::unordered_set<std::string> seen;
    auto add = [&](const PlaceItem &pl) {
        if (pl.path.empty() || pl.path[0] != '/' || pl.path == "/") return;
        if (seen.insert(pl.path).second) out.push_back(pl);
    };
    for (const auto &pl : places_) {
        if (pl.section == "Devices" && (pl.ejectable || pl.icon == "lan")) {
            add(pl);
        } else if (pl.section != "Places" && pl.section != "Devices" &&
                   pl.section != "Shortcuts") {
            add(pl);
        }
    }
    for (const auto &dp : driveMounts_) add(dp);
    return out;
}

std::string FsModel::treeRootFor(const std::string &path) const {
    std::string best;
    for (const auto &pl : mountRoots()) {
        if (pl.path.size() > best.size() && (path == pl.path || path.rfind(pl.path + "/", 0) == 0)) best = pl.path;
    }
    return best;
}

const PlaceItem *FsModel::networkMountFor(const std::string &path) const {
    if (path.empty()) return nullptr;
    std::string norm = path;
    while (norm.size() > 1 && norm.back() == '/') norm.pop_back();
    const PlaceItem *best = nullptr;
    auto check = [&](const PlaceItem &pl) {
        if (pl.path.empty() || pl.path[0] != '/' || pl.path == "/") return;
        if (norm == pl.path || norm.rfind(pl.path + "/", 0) == 0) {
            if (!best || pl.path.size() > best->path.size()) best = &pl;
        }
    };
    for (const auto &pl : places_) {
        if ((pl.section == "Devices" && pl.icon == "lan") ||
            (pl.section != "Places" && pl.section != "Devices" &&
             pl.section != "Shortcuts")) {
            check(pl);
        }
    }
    for (const auto &dp : driveMounts_) check(dp);
    return best;
}

bool FsModel::isBookmarked(const std::string &path) const {
    for (const auto &pl : places_) {
        if (pl.section == "Shortcuts" && pl.path == path) return true;
    }
    return false;
}

void FsModel::addBookmark(const std::string &path) {
    if (path.empty() || isBookmarked(path)) return;
    const std::string configHome = getHomeDir() + "/.config/gtk-3.0";
    std::error_code ec;
    fs::create_directories(configHome, ec);
    const std::string bpath = configHome + "/bookmarks";

    std::ofstream f(bpath, std::ios::app);
    if (f.is_open()) {
        // percent-encode like GTK does: a space would end the URL and start the label
        std::string enc;
        for (unsigned char ch : path) {
            if (std::isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') enc.push_back(char(ch));
            else { char b[4]; std::snprintf(b, sizeof(b), "%%%02X", ch); enc += b; }
        }
        f << "file://" << enc << "\n";
    }
    refreshPlaces();
}

void FsModel::removeBookmark(const std::string &path) {
    const std::string bpath = getHomeDir() + "/.config/gtk-3.0/bookmarks";
    std::ifstream in(bpath);
    if (!in.is_open()) return;

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        std::string trimmed = line;
        while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == '\n')) trimmed.pop_back();
        size_t sp = trimmed.find(' ');
        std::string urlStr = (sp == std::string::npos) ? trimmed : trimmed.substr(0, sp);
        if (urlStr.rfind("file://", 0) == 0) {
            std::string p = urlDecode(urlStr.substr(7));
            while (p.size() > 1 && p.back() == '/') p.pop_back();
            if (p == path) continue;
        }
        lines.push_back(line);
    }
    in.close();

    std::ofstream out(bpath, std::ios::trunc);
    for (const auto &l : lines) {
        out << l << "\n";
    }
    refreshPlaces();
}

std::string FsModel::expandHome(const std::string &path) {
    if (path == "recent" || path == "recent:///" || path == "recent:") return "recent:///";
    if (path.empty()) return getHomeDir();
    if (path == "~") return getHomeDir();
    if (path.size() >= 2 && path[0] == '~' && path[1] == '/') {
        return getHomeDir() + path.substr(1);
    }
    return path;
}

std::string FsModel::collapseHome(const std::string &path) {
    if (path == "recent:///" || path == "recent:" || path == "recent") return "Recent";
    const std::string home = getHomeDir();
    if (path == home) return "~";
    if (path.rfind(home + "/", 0) == 0) {
        return "~" + path.substr(home.size());
    }
    return path;
}

void FsModel::rebuildCrumbs() {
    crumbs_.clear();
    if (isRecent()) {
        crumbs_.push_back({"Recent", "recent:///"});
        return;
    }
    if (isStack()) {
        const StackStore::Stack *st = stacks_ ? stacks_->forUri(currentPath_) : nullptr;
        crumbs_.push_back({st ? st->name : "Stack", currentPath_});
        return;
    }
    // In an open archive: the crumbs of the folder holding the archive file, the archive (its
    // root), then the folders inside it ("Home › Downloads › photos.zip › 2019")
    if (const std::string root = Archives::rootFor(currentPath_); !root.empty()) {
        const std::string source = Archives::sourceFor(root);
        if (!source.empty()) {
            const std::string saved = currentPath_;
            currentPath_ = fs::path(source).parent_path().string();
            rebuildCrumbs();  // nested archives read through
            currentPath_ = saved;
            crumbs_.push_back({fs::path(source).filename().string(), root});
            std::string accum = root;
            std::string rest = currentPath_.substr(root.size());
            size_t pos = 0;
            while (pos < rest.size()) {
                if (rest[pos] == '/') { ++pos; continue; }
                const size_t e = rest.find('/', pos);
                const std::string seg = rest.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
                accum += "/" + seg;
                crumbs_.push_back({seg, accum});
                pos = e == std::string::npos ? rest.size() : e;
            }
            return;
        }
    }
    auto appendSubCrumbs = [&](const std::string &rootPath, const std::string &fullPath) {
        std::string accum = rootPath;
        const std::string rest = fullPath.substr(rootPath.size());
        for (size_t pos = 0; pos < rest.size();) {
            if (rest[pos] == '/') { ++pos; continue; }
            const size_t e = rest.find('/', pos);
            const std::string seg = rest.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            accum += "/" + seg;
            crumbs_.push_back({seg, accum});
            pos = e == std::string::npos ? rest.size() : e;
        }
    };
    // In an app's encrypted space: its name, then the folders inside.
    if (const appstorage::Space *sp = appstorage::spaceFor(currentPath_)) {
        crumbs_.push_back({sp->name, sp->path});
        appendSubCrumbs(sp->path, currentPath_);
        return;
    }
    // Inside an archive opened by the lazy WASM archive plugin:
    if (ArchiveWasmHost::isUri(currentPath_)) {
        if (archiveWasm_) {
            crumbs_ = archiveWasm_->crumbsFor(currentPath_);
        }
        return;
    }
    // In a folder a plugin names (an unlocked vault): its name, then the folders inside
    if (NamedRoot nr; registry_ && registry_->namedRootFor(currentPath_, &nr)) {
        crumbs_.push_back({nr.name, nr.path});
        appendSubCrumbs(nr.path, currentPath_);
        return;
    }
    // On a network mount: its name as root, then the folders inside
    if (const PlaceItem *nm = networkMountFor(currentPath_)) {
        crumbs_.push_back({nm->name, nm->path});
        appendSubCrumbs(nm->path, currentPath_);
        return;
    }
    const std::string home = getHomeDir();
    std::string norm = currentPath_;
    while (norm.size() > 1 && norm.back() == '/') norm.pop_back();

    if (norm == home || norm.rfind(home + "/", 0) == 0) {
        crumbs_.push_back({"Home", home});
        if (norm.size() > home.size()) {
            std::string sub = norm.substr(home.size() + 1);
            std::string accum = home;
            size_t pos = 0;
            while (pos < sub.size()) {
                size_t next = sub.find('/', pos);
                std::string segment = (next == std::string::npos) ? sub.substr(pos) : sub.substr(pos, next - pos);
                accum += "/" + segment;
                crumbs_.push_back({segment, accum});
                if (next == std::string::npos) break;
                pos = next + 1;
            }
        }
    } else {
        crumbs_.push_back({"Computer", "/"});
        if (norm != "/") {
            std::string sub = (norm[0] == '/') ? norm.substr(1) : norm;
            std::string accum;
            size_t pos = 0;
            while (pos < sub.size()) {
                size_t next = sub.find('/', pos);
                std::string segment = (next == std::string::npos) ? sub.substr(pos) : sub.substr(pos, next - pos);
                accum += "/" + segment;
                crumbs_.push_back({segment, accum});
                if (next == std::string::npos) break;
                pos = next + 1;
            }
        }
    }
}

std::string FsModel::parentPath() const {
    if (isRecent()) return "recent:///";
    if (isStack()) return currentPath_;  // a stack has no folder above it
    if (ArchiveWasmHost::isUri(currentPath_)) {
        uint32_t h = 0;
        std::string inner;
        if (ArchiveWasmHost::parseUri(currentPath_, &h, &inner)) {
            if (inner.empty()) {
                if (archiveWasm_) {
                    const std::string src = archiveWasm_->sourcePathFor(h);
                    if (!src.empty()) return fs::path(src).parent_path().string();
                }
                return currentPath_;
            }
            const size_t slash = inner.rfind('/');
            return ArchiveWasmHost::makeUri(h, slash == std::string::npos ? std::string() : inner.substr(0, slash));
        }
        return currentPath_;
    }
    if (currentPath_.empty() || currentPath_ == "/") return "/";
    // Up from an archive's root leaves it, into the folder that holds the archive file
    if (const std::string root = Archives::rootFor(currentPath_); !root.empty() && root == currentPath_) {
        const std::string source = Archives::sourceFor(root);
        if (!source.empty()) return fs::path(source).parent_path().string();
    }
    // Up from an encrypted space's root stays in it (above it is /proc, not the person's).
    if (const appstorage::Space *sp = appstorage::spaceFor(currentPath_); sp && sp->path == currentPath_) return currentPath_;
    // So does Up from a named folder's (a vault's: above it is the runtime folder) or a network mount's root
    if (NamedRoot nr; registry_ && registry_->namedRootFor(currentPath_, &nr) && nr.path == currentPath_) return currentPath_;
    if (const PlaceItem *nm = networkMountFor(currentPath_); nm && nm->path == currentPath_) return currentPath_;
    fs::path p(currentPath_);
    return p.parent_path().string();
}

bool FsModel::load(const std::string &targetPath, bool showHidden) {
    ++counts_->gen;  // the last folder's counting stops; a local folder starts its own below
    if (registry_) {
        if (auto *p = registry_->findForPath(targetPath)) {
            if (p->load(targetPath, showHidden)) {
                currentPath_ = targetPath;
                showHidden_ = showHidden;
                items_ = p->items();
                auto pCrumbs = p->crumbs(targetPath);
                if (!pCrumbs.empty()) {
                    crumbs_ = std::move(pCrumbs);
                } else {
                    rebuildCrumbs();
                }
                applySort();
                return true;
            }
        }
    }

    if (ArchiveWasmHost::isUri(targetPath)) {
        if (!archiveWasm_ || !archiveWasm_->hasSnapshot(targetPath)) {
            return false;
        }
        ++counts_->gen;
        knownCounts_.clear();
        currentPath_ = targetPath;
        showHidden_ = showHidden;
        rebuildCrumbs();
        items_ = archiveWasm_->snapshotItems(targetPath);
        applySort();
        return true;
    }

    if (targetPath == "recent" || targetPath == "recent:///" || targetPath == "recent:") {
        currentPath_ = "recent:///";
        showHidden_ = showHidden;
        rebuildCrumbs();
        loadRecent();
        return true;
    }

    if (StackStore::isStackUri(targetPath)) {
        if (!stacks_ || !stacks_->forUri(targetPath)) {
            lastError_ = "There’s no stack at " + targetPath + ".";
            return false;
        }
        ++counts_->gen;
        knownCounts_.clear();
        currentPath_ = targetPath;
        showHidden_ = showHidden;
        rebuildCrumbs();
        loadStack();
        return true;
    }

    const std::string realPath = expandHome(targetPath);
    // Listed on a thread and waited on for a bounded time (fsguard): a folder on a mount that
    // stopped answering costs one wait, then fails at once until the mount comes back, instead
    // of freezing the window. Everything the thread needs is copied in; it touches nothing here.
    const bool sniff = !fsguard::slowReads(realPath);  // never read file contents on a slow mount
    auto listing = fsguard::call<std::shared_ptr<Listing>>(realPath, nullptr,
        [realPath, showHidden, known = knownCounts_, sniff] {
            return std::make_shared<Listing>(listDir(realPath, showHidden, known, sniff));
        }, 5000);
    if (!listing) {
        lastError_ = "“" + fs::path(realPath).filename().string() + "” isn’t responding. Its drive may be busy or disconnected.";
        return false;
    }
    if (!listing->ok) {
        lastError_ = listing->error;
        return false;
    }
    // Counts already read for this folder stay shown while a reload reads them again
    if (listing->path != currentPath_) knownCounts_.clear();
    currentPath_ = listing->path;
    showHidden_ = showHidden;
    rebuildCrumbs();
    items_ = std::move(listing->items);
    applySort();
    // Item counts open every subfolder: not on a slow mount (a round trip each), nor a stuck one
    if (sniff && !fsguard::stuck(currentPath_)) startCounts();
    return true;
}

void FsModel::refineType(FileItem &item, bool sniff) {
    if (item.isDir || item.isLink) return;
    if (sniff && item.mime == "application/octet-stream") {
        if (std::string m = mime::byContent(item.path); !m.empty()) item.mime = m;
    }
    // The extension table's catch-alls: the database's description and icon say more
    if ((item.kind == "Document" || item.kind == "Executable") && item.mime != "application/octet-stream") {
        if (std::string c = mime::comment(item.mime); !c.empty()) item.kind = c;
        item.icon = mime::genericIcon(item.mime);
    }
}

FsModel::Listing FsModel::listDir(const std::string &realPath, bool showHidden,
                                  const std::unordered_map<std::string, int> &knownCounts, bool sniff) {
    Listing out;
    std::error_code ec;
    fs::path p = fs::weakly_canonical(realPath, ec);
    if (ec || !fs::is_directory(p, ec)) {
        if (!fs::is_directory(realPath, ec)) {
            out.error = "Couldn’t open “" + fs::path(realPath).filename().string() + "”: " +
                        (ec ? ec.message() : std::string("it isn’t a folder"));
            return out;
        }
        p = realPath;
    }
    fs::directory_options opts = fs::directory_options::skip_permission_denied;
    auto iter = fs::directory_iterator(p, opts, ec);
    if (ec) {
        out.error = "Couldn’t open “" + p.filename().string() + "”: " + ec.message();
        return out;
    }
    out.path = p.string();
    int sniffed = 0;
    // increment(ec), not ++: an I/O error mid-listing (a FUSE mount, a disk going away) would
    // throw out of here and end the app
    for (; !ec && iter != fs::directory_iterator(); iter.increment(ec)) {
        const auto &entry = *iter;
        const std::string name = entry.path().filename().string();
        if (name.empty()) continue;
        const bool hidden = (name[0] == '.');
        if (!showHidden && hidden) continue;

        FileItem item;
        item.name = name;
        item.path = entry.path().string();
        item.isHidden = hidden;

        std::error_code statusEc;
        auto st = entry.status(statusEc);
        item.isDir = fs::is_directory(st);
        item.isLink = entry.is_symlink();
        const bool isExec = (st.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;

        if (item.isDir) {
            // The item count comes from startCounts() (a thread)
            auto known = knownCounts.find(item.path);
            item.size = formatSize(0, true, known != knownCounts.end() ? known->second : -1);
        }

        // Exact POSIX mtime and file size for thumbnail validation
        struct stat stBuf;
        if (::lstat(item.path.c_str(), &stBuf) == 0) {
            item.mtimeSec = stBuf.st_mtime;
            if (!item.isDir) {
                item.sizeBytes = stBuf.st_size;
                item.size = formatSize(item.sizeBytes, false);
            }
            item.modified = formatModified(item.mtimeSec);
        } else {
            item.modified = "Unknown";
        }

        auto [kind, icon] = detectKindAndIcon(name, item.isDir, item.isLink, isExec);
        item.kind = kind;
        item.mime = detectMime(name, item.isDir);
        item.icon = icon;
        item.permissions = formatPermissions(st.permissions());
        // Content decides only for a file whose name says nothing (a few hundred at most)
        refineType(item, sniff && fs::is_regular_file(st) && sniffed++ < 400);
        // A trusted .desktop launcher shows as the desktop shows it: its Name= and Icon=
        struct stat lst{};
        if (!item.isDir && name.size() > 8 && name.compare(name.size() - 8, 8, ".desktop") == 0 &&
            ::stat(item.path.c_str(), &lst) == 0) {
            if (auto l = stillwater::launcher::resolve(item.path, lst)) {
                item.displayName = l->name;
                if (!l->icon.empty()) item.icon = l->icon;
                item.kind = l->kind == "link" ? "Link" : "Application";
            }
        }
        // A folder dressed on its page: its colour and symbol ride in the icon name
        if (item.isDir) item.icon = folder_style::iconFor(item.icon, folder_style::read(item.path));
        out.items.push_back(std::move(item));
    }
    out.ok = true;
    return out;
}

void FsModel::startCounts() {
    std::vector<std::string> dirs;
    for (const auto &it : items_) if (it.isDir) dirs.push_back(it.path);
    const uint64_t gen = ++counts_->gen;
    { std::lock_guard lk(counts_->mu); counts_->results.clear(); }
    if (dirs.empty()) return;
    // Only the shared job and a copy of wake: nothing of this model, which may be gone first
    std::thread([job = counts_, wake = wake_, dirs = std::move(dirs), gen] {
        auto lastWake = std::chrono::steady_clock::now();
        for (size_t i = 0; i < dirs.size(); ++i) {
            if (job->gen.load() != gen) return;  // another folder was loaded
            int count = 0;
            std::error_code ec;
            fs::directory_iterator it(dirs[i], fs::directory_options::skip_permission_denied, ec);
            for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
                if (++count > 999) break;
            }
            {
                std::lock_guard lk(job->mu);
                if (job->gen.load() != gen) return;
                job->results.emplace_back(dirs[i], count);
            }
            const auto now = std::chrono::steady_clock::now();
            if (wake && (i + 1 == dirs.size() || now - lastWake > std::chrono::milliseconds(100))) {
                lastWake = now;
                wake();
            }
        }
    }).detach();
}

bool FsModel::adoptCounts() {
    std::vector<std::pair<std::string, int>> got;
    { std::lock_guard lk(counts_->mu); got.swap(counts_->results); }
    if (got.empty()) return false;
    std::unordered_map<std::string, size_t> index;
    index.reserve(items_.size());
    for (size_t i = 0; i < items_.size(); ++i) if (items_[i].isDir) index.emplace(items_[i].path, i);
    for (const auto &[path, n] : got) {
        knownCounts_[path] = n;
        if (auto it = index.find(path); it != index.end()) items_[it->second].size = formatSize(0, true, n);
    }
    return true;
}

bool FsModel::refresh() {
    // Places (statvfs on every mount, the plugins' state) are refreshed by the app when the
    // mount table changes and on its 2 s tick: not on every reload, which a folder being
    // written to asks for many times a second.
    if (isRecent()) {
        loadRecent();
        return true;
    }
    if (isStack()) {
        rebuildCrumbs();
        return loadStack();
    }
    return load(currentPath_, showHidden_);
}

bool FsModel::followStack(const std::string &id) {
    const StackStore::Stack *st = stacks_ ? stacks_->find(id) : nullptr;
    if (!st) return false;
    currentPath_ = st->uri();
    rebuildCrumbs();
    loadStack();
    return true;
}

// The stack's files as a folder's items, sorted as a folder's are. They're looked at one mount at
// a time, each with a bound (fsguard: one thread per mount, not per file): those on a mount that
// stopped answering are shown by their names alone, and one that isn't there is shown missing (it
// stays in the stack: a Drive offline, an archive closed). Folders get their item counts.
bool FsModel::loadStack() {
    items_.clear();
    const StackStore::Stack *st = stacks_ ? stacks_->forUri(currentPath_) : nullptr;
    if (!st) return false;
    struct Look {
        int kind = -1;  // -1 its mount isn't answering, 0 not there, 1 there
        FileItem item;
    };
    // What a path's name alone says (not there, or not answering)
    const auto byName = [](const std::string &path, bool dir, bool missing) {
        FileItem it;
        it.path = path;
        it.name = path.substr(path.rfind('/') + 1);
        it.isDir = dir;
        auto [kind, icon] = detectKindAndIcon(it.name, dir, false, false);
        it.kind = missing ? "Not found" : kind;
        it.icon = icon;
        it.mime = detectMime(it.name, dir);
        it.size = missing ? "—" : formatSize(0, dir);
        it.modified = missing ? "Not found" : "Not responding";
        it.missing = missing;
        return it;
    };
    const auto lookAt = [](const std::string &path, bool sniff) {
        Look l;
        struct stat lst{}, sst{};
        if (::lstat(path.c_str(), &lst) != 0) { l.kind = 0; return l; }
        const bool link = S_ISLNK(lst.st_mode);
        const struct stat &stv = ::stat(path.c_str(), &sst) == 0 ? sst : lst;
        FileItem &it = l.item;
        it.path = path;
        it.name = path.substr(path.rfind('/') + 1);
        it.isDir = S_ISDIR(stv.st_mode);
        it.isLink = link;
        it.isHidden = !it.name.empty() && it.name[0] == '.';
        it.mtimeSec = lst.st_mtime;
        it.modified = formatModified(it.mtimeSec);
        if (!it.isDir) it.sizeBytes = stv.st_size;
        it.size = formatSize(it.sizeBytes, it.isDir);
        const bool exec = (stv.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0;
        auto [kind, icon] = detectKindAndIcon(it.name, it.isDir, link, exec);
        it.kind = kind;
        it.icon = icon;
        it.mime = detectMime(it.name, it.isDir);
        it.permissions = formatPermissions(fs::perms(stv.st_mode & 07777));
        refineType(it, sniff && S_ISREG(stv.st_mode));
        if (it.isDir) it.icon = folder_style::iconFor(it.icon, folder_style::read(path));
        l.kind = 1;
        return l;
    };

    // Where each item is: an app's stack lists paths in the app's storage, which this process
    // opens for it (appstorage); while that is locked its files are shown as not found
    std::vector<std::string> where(st->items.size());
    const appstorage::Space *space = st->fromApp() ? appstorage::open(st->pkg) : nullptr;
    for (size_t i = 0; i < st->items.size(); ++i)
        where[i] = !st->fromApp() ? st->items[i].path : st->items[i].path[0] == '/' ? st->items[i].path : space ? space->path + "/" + st->items[i].path : std::string();

    // The items by the mount they're on, in the stack's order within each
    std::vector<std::string> mounts;
    std::unordered_map<std::string, std::vector<size_t>> byMount;
    for (size_t i = 0; i < st->items.size(); ++i) {
        if (where[i].empty()) continue;
        const std::string m = fsguard::mountOf(where[i]);
        auto [at, fresh] = byMount.try_emplace(m);
        if (fresh) mounts.push_back(m);
        at->second.push_back(i);
    }
    std::vector<Look> looks(st->items.size());
    for (const auto &m : mounts) {
        const auto &idx = byMount[m];
        std::vector<std::string> paths;
        for (size_t i : idx) paths.push_back(where[i]);
        const bool sniff = !fsguard::slowReads(paths.front());
        auto got = fsguard::call<std::shared_ptr<std::vector<Look>>>(paths.front(), nullptr, [paths, sniff, lookAt] {
            auto out = std::make_shared<std::vector<Look>>();
            for (const auto &p : paths) out->push_back(lookAt(p, sniff));
            return out;
        }, 1500);
        if (got)
            for (size_t k = 0; k < idx.size(); ++k) looks[idx[k]] = std::move((*got)[k]);
    }
    for (size_t i = 0; i < st->items.size(); ++i) {
        const auto &si = st->items[i];
        if (st->fromApp()) {
            // Shown by the name the app gives it, with the file's own extension
            FileItem it = looks[i].kind == 1 ? std::move(looks[i].item)
                                             : byName(where[i].empty() ? si.path : where[i], false, true);
            if (!si.name.empty()) {
                const std::string own = si.path.substr(si.path.rfind('/') + 1);
                const size_t dot = own.rfind('.');
                it.name = si.name + (dot != std::string::npos && dot > 0 ? own.substr(dot) : std::string());
            }
            it.source = st->appName;
            if (!space && si.path[0] != '/') it.kind = it.modified = "Locked";
            if (si.editable) it.stackKey = si.key;
            if (si.editing) it.editing = true, it.source = "Being edited";
            items_.push_back(std::move(it));
            continue;
        }
        FileItem it = looks[i].kind == 1 ? std::move(looks[i].item) : byName(si.path, si.dir, looks[i].kind == 0);
        const std::string folder = fs::path(si.path).parent_path().string();
        it.source = collapseHome(Archives::displayPath(folder.empty() ? "/" : folder));
        items_.push_back(std::move(it));
    }
    applySort();
    // Item counts open every folder: not when one is on a slow mount (a round trip each) or a stuck one
    const bool countable = std::none_of(items_.begin(), items_.end(), [](const FileItem &f) {
        return f.isDir && (f.missing || fsguard::slowReads(f.path) || fsguard::stuck(f.path));
    });
    if (countable) startCounts();
    return true;
}

void FsModel::loadRecent() {
    items_.clear();
    const std::string home = getHomeDir();
    const int64_t nowSec = int64_t(std::time(nullptr));
    const int64_t cutoffSec = nowSec - 30 * 86400; // 30 days

    std::unordered_map<std::string, FileItem> byPath;

    // 1. Sweep standard user directories up to 2 levels deep
    struct SearchRoot {
        std::string path;
        std::string sourceName;
    };
    const SearchRoot roots[] = {
        {xdgDir("DOWNLOAD"), "Downloads"},
        {xdgDir("DESKTOP"), "Desktop"},
        {xdgDir("DOCUMENTS"), "Documents"},
        {xdgDir("PICTURES"), "Pictures"},
        {xdgDir("VIDEOS"), "Videos"},
        {xdgDir("MUSIC"), "Music"},
    };

    fs::directory_options opts = fs::directory_options::skip_permission_denied;
    for (const auto &root : roots) {
        std::error_code ec;
        if (root.path == home || !fs::is_directory(root.path, ec)) continue;

        std::vector<std::pair<std::string, int>> stack = {{root.path, 0}};
        while (!stack.empty()) {
            auto [dir, depth] = stack.back();
            stack.pop_back();

            auto iter = fs::directory_iterator(dir, opts, ec);
            if (ec) continue;

            // increment(ec), not ++: an I/O error mid-listing (a FUSE mount) would throw
            for (; !ec && iter != fs::directory_iterator(); iter.increment(ec)) {
                const auto &entry = *iter;
                const std::string fname = entry.path().filename().string();
                if (fname.empty() || fname[0] == '.') continue; // skip hidden

                std::error_code stEc;
                auto st = entry.status(stEc);
                if (stEc) continue;

                if (fs::is_directory(st)) {
                    if (depth < 2 && !entry.is_symlink()) {
                        if (!fs::exists(entry.path() / ".git", stEc)) {
                            stack.push_back({entry.path().string(), depth + 1});
                        }
                    }
                    continue;
                }

                struct stat stBuf;
                if (::lstat(entry.path().c_str(), &stBuf) != 0) continue;
                if (stBuf.st_mtime < cutoffSec) continue;

                const std::string fullPath = entry.path().string();
                if (byPath.count(fullPath)) continue;

                FileItem it;
                it.name = fname;
                it.path = fullPath;
                it.isDir = false;
                it.isLink = entry.is_symlink();
                it.isHidden = false;
                it.sizeBytes = stBuf.st_size;
                it.size = formatSize(it.sizeBytes, false);
                it.mtimeSec = stBuf.st_mtime;
                it.modified = formatModified(it.mtimeSec);
                it.source = root.sourceName;

                const bool isExec = (st.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;
                auto [kind, icon] = detectKindAndIcon(it.name, false, it.isLink, isExec);
                it.kind = kind;
                it.icon = icon;
                it.mime = detectMime(it.name, false);
                refineType(it, true);  // Recent's folders are the user's own, on local disks
                it.permissions = formatPermissions(st.permissions());

                byPath.emplace(fullPath, std::move(it));
            }
        }
    }

    // 2. Read GTK/freedesktop ~/.local/share/recently-used.xbel
    const char *dataHome = std::getenv("XDG_DATA_HOME");
    std::string xbelPath = dataHome ? std::string(dataHome) + "/recently-used.xbel" : home + "/.local/share/recently-used.xbel";
    std::ifstream xbelFile(xbelPath);
    if (xbelFile.is_open()) {
        std::string line;
        while (std::getline(xbelFile, line)) {
            size_t bPos = line.find("<bookmark ");
            if (bPos == std::string::npos) continue;

            // Extract href
            size_t hPos = line.find("href=\"", bPos);
            if (hPos == std::string::npos) continue;
            hPos += 6;
            size_t hEnd = line.find('"', hPos);
            if (hEnd == std::string::npos) continue;
            std::string href = line.substr(hPos, hEnd - hPos);
            if (href.rfind("file://", 0) != 0) continue;

            std::string filePath = urlDecode(href.substr(7));
            if (filePath.empty()) continue;

            // Extract timestamps
            int64_t maxWhen = 0;
            for (const char *attr : {"modified=\"", "visited=\"", "added=\""}) {
                size_t tPos = line.find(attr, bPos);
                if (tPos != std::string::npos) {
                    tPos += std::strlen(attr);
                    size_t tEnd = line.find('"', tPos);
                    if (tEnd != std::string::npos) {
                        std::string ts = line.substr(tPos, tEnd - tPos);
                        int y = 0, m = 0, d = 0, hh = 0, mm = 0, ss = 0;
                        if (std::sscanf(ts.c_str(), "%d-%d-%dT%d:%d:%d", &y, &m, &d, &hh, &mm, &ss) == 6) {
                            std::tm tStruct{};
                            tStruct.tm_year = y - 1900;
                            tStruct.tm_mon = m - 1;
                            tStruct.tm_mday = d;
                            tStruct.tm_hour = hh;
                            tStruct.tm_min = mm;
                            tStruct.tm_sec = ss;
                            time_t unixSec = timegm(&tStruct);
                            if (unixSec > maxWhen) maxWhen = int64_t(unixSec);
                        }
                    }
                }
            }

            if (maxWhen < cutoffSec) continue;

            struct stat stBuf;
            if (!fsguard::statPath(filePath, &stBuf, true, 300) || S_ISDIR(stBuf.st_mode)) continue;

            // Find application name inside the bookmark block
            std::string appName;
            std::string subLine;
            while (std::getline(xbelFile, subLine)) {
                size_t appPos = subLine.find("<bookmark:application name=\"");
                if (appPos != std::string::npos) {
                    appPos += 28;
                    size_t appEnd = subLine.find('"', appPos);
                    if (appEnd != std::string::npos) {
                        appName = subLine.substr(appPos, appEnd - appPos);
                    }
                }
                if (subLine.find("</bookmark>") != std::string::npos) break;
            }

            auto it = byPath.find(filePath);
            if (it != byPath.end()) {
                if (maxWhen > it->second.mtimeSec) {
                    it->second.mtimeSec = maxWhen;
                    it->second.modified = formatModified(maxWhen);
                    if (!appName.empty()) it->second.source = appName;
                }
                continue;
            }

            fs::path fp(filePath);
            std::string fname = fp.filename().string();
            if (fname.empty() || fname[0] == '.') continue;

            FileItem fi;
            fi.name = fname;
            fi.path = filePath;
            fi.isDir = false;
            fi.isLink = S_ISLNK(stBuf.st_mode);
            fi.isHidden = false;
            fi.sizeBytes = stBuf.st_size;
            fi.size = formatSize(fi.sizeBytes, false);
            fi.mtimeSec = maxWhen > 0 ? maxWhen : stBuf.st_mtime;
            fi.modified = formatModified(fi.mtimeSec);

            if (!appName.empty()) {
                fi.source = appName;
            } else {
                std::string parentName = fp.parent_path().filename().string();
                fi.source = parentName.empty() ? "Folder" : parentName;
            }

            std::error_code stEc;
            auto st = fs::status(fp, stEc);
            const bool isExec = (st.permissions() & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) != fs::perms::none;
            auto [kind, icon] = detectKindAndIcon(fi.name, false, fi.isLink, isExec);
            fi.kind = kind;
            fi.icon = icon;
            fi.mime = detectMime(fi.name, false);
            fi.permissions = formatPermissions(st.permissions());

            byPath.emplace(filePath, std::move(fi));
        }
    }

    items_.reserve(byPath.size());
    for (auto &pair : byPath) {
        items_.push_back(std::move(pair.second));
    }

    std::sort(items_.begin(), items_.end(), [](const FileItem &a, const FileItem &b) {
        return a.mtimeSec > b.mtimeSec;
    });

    if (items_.size() > 400) {
        items_.resize(400);
    }

    // Where each came from (FolderModel's SourceRole): the app that downloaded or saved it, when
    // the file tracker saw it, wearing that app's icon; else the folder (or the app that last
    // opened it, from recently-used.xbel).
    for (FileItem &it : items_) {
        const auto &w = TrackerIndex::instance().writerFor(it.path);
        if (w.name.empty()) continue;
        it.source = w.name;
        it.sourceIcon = w.icon;
    }
}

void FsModel::setSort(SortKey key, bool descending) {
    sortKey_ = key;
    descending_ = descending;
    applySort();
}

void FsModel::toggleSortOrder() {
    descending_ = !descending_;
    applySort();
}

void FsModel::applySort() {
    auto cmp = [this](const FileItem &a, const FileItem &b) {
        // Folders always precede files
        if (a.isDir != b.isDir) return a.isDir > b.isDir;

        bool result = false;
        switch (sortKey_) {
        case SortKey::Name:
            result = compareNames(a.name, b.name);
            break;
        case SortKey::Modified:
            if (a.mtimeSec != b.mtimeSec) result = a.mtimeSec > b.mtimeSec;
            else result = compareNames(a.name, b.name);
            break;
        case SortKey::Size:
            if (a.sizeBytes != b.sizeBytes) result = a.sizeBytes > b.sizeBytes;
            else result = compareNames(a.name, b.name);
            break;
        case SortKey::Kind:
            if (a.kind != b.kind) result = a.kind < b.kind;
            else result = compareNames(a.name, b.name);
            break;
        }
        return descending_ ? !result : result;
    };

    std::sort(items_.begin(), items_.end(), cmp);
}

std::string FsModel::formatSize(int64_t bytes, bool isDir, int childCount) {
    if (isDir) {
        if (childCount < 0) return "Folder";
        if (childCount == 1) return "1 item";
        return std::to_string(childCount) + " items";
    }
    if (bytes < 1024) return std::to_string(bytes) + " B";

    const char *units[] = {"KB", "MB", "GB", "TB"};
    double val = double(bytes) / 1024.0;
    int u = 0;
    while (val >= 1024.0 && u < 3) {
        val /= 1024.0;
        u++;
    }

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(1) << val << " " << units[u];
    return ss.str();
}

std::string FsModel::formatModified(int64_t mtimeSec) {
    if (mtimeSec <= 0) return "Unknown";
    const time_t t = static_cast<time_t>(mtimeSec);
    struct tm tmNow{}, tmFile{};
    const time_t now = std::time(nullptr);
    localtime_r(&now, &tmNow);
    localtime_r(&t, &tmFile);

    char buf[64];
    if (tmNow.tm_year == tmFile.tm_year && tmNow.tm_yday == tmFile.tm_yday) {
        std::snprintf(buf, sizeof(buf), "Today, %02d:%02d", tmFile.tm_hour, tmFile.tm_min);
    } else if (tmNow.tm_year == tmFile.tm_year && tmNow.tm_yday == tmFile.tm_yday + 1) {
        std::snprintf(buf, sizeof(buf), "Yesterday, %02d:%02d", tmFile.tm_hour, tmFile.tm_min);
    } else if (tmNow.tm_year == tmFile.tm_year) {
        static const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        std::snprintf(buf, sizeof(buf), "%s %d, %02d:%02d", kMonths[tmFile.tm_mon], tmFile.tm_mday, tmFile.tm_hour, tmFile.tm_min);
    } else {
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tmFile.tm_year + 1900, tmFile.tm_mon + 1, tmFile.tm_mday);
    }
    return std::string(buf);
}

std::string FsModel::formatPermissions(fs::perms perms) {
    const bool r = (perms & fs::perms::owner_read) != fs::perms::none;
    const bool w = (perms & fs::perms::owner_write) != fs::perms::none;
    if (r && w) return "Read and write";
    if (r) return "Read only";
    return "Custom";
}

std::pair<std::string, std::string> FsModel::detectKindAndIcon(const std::string &name, bool isDir, bool isLink, bool isExec) {
    if (isDir) return {"Folder", stillwater::icons::folderIconFor(name)};
    if (isLink) {
        return {"Symbolic Link", "text-x-generic"};
    }

    const size_t dot = name.find_last_of('.');
    const std::string ext = (dot != std::string::npos) ? toLower(name.substr(dot + 1)) : "";

    // Image
    if (ext == "png") return {"PNG Image", "image-x-generic"};
    if (ext == "jpg" || ext == "jpeg") return {"JPEG Image", "image-x-generic"};
    if (ext == "svg") return {"SVG Vector Image", "image-x-generic"};
    if (ext == "gif") return {"GIF Image", "image-x-generic"};
    if (ext == "webp") return {"WebP Image", "image-x-generic"};
    if (ext == "ico" || ext == "bmp") return {"Bitmap Image", "image-x-generic"};

    // Video
    if (ext == "mp4" || ext == "mkv" || ext == "webm" || ext == "avi" || ext == "mov" || ext == "m4v") {
        return {"Video File", "video-x-generic"};
    }

    // Audio
    if (ext == "mp3" || ext == "wav" || ext == "flac" || ext == "ogg" || ext == "m4a" || ext == "aac" || ext == "opus" || ext == "wma" || ext == "aiff" || ext == "aif" || ext == "ape") {
        return {"Audio File", "audio-x-generic"};
    }

    // Code & Markup
    if (ext == "cpp" || ext == "cc" || ext == "cxx") return {"C++ Source", "text-x-c++"};
    if (ext == "c") return {"C Source", "text-x-c"};
    if (ext == "h" || ext == "hpp" || ext == "hxx") return {"C/C++ Header", "text-x-c++hdr"};
    if (ext == "rs") return {"Rust Source", "text-x-rust"};
    if (ext == "py") return {"Python Script", "text-x-python"};
    if (ext == "js") return {"JavaScript Source", "text-x-javascript"};
    if (ext == "ts") return {"TypeScript Source", "text-x-typescript"};
    if (ext == "json") return {"JSON Document", "application-json"};
    if (ext == "geojson") return {"GeoJSON Document", "application-geo+json"};
    if (ext == "gpx") return {"GPX GPS Track", "application-geo+xml"};
    if (ext == "kml" || ext == "kmz") return {"Keyhole Markup", "application-vnd.google-earth.kml+xml"};
    if (ext == "sql") return {"SQL Database Script", "text-x-sql"};
    if (ext == "xml") return {"XML Document", "text-xml"};
    if (ext == "html" || ext == "htm") return {"HTML Document", "text-html"};
    if (ext == "css" || ext == "scss") return {"CSS Stylesheet", "text-css"};
    if (ext == "sh" || ext == "bash" || ext == "zsh") return {"Shell Script", "text-x-script"};
    if (ext == "yaml" || ext == "yml" || ext == "toml") return {"Config Document", "text-x-generic"};
    if (ext == "cmake" || name == "CMakeLists.txt") return {"CMake File", "text-x-cmake"};
    if (name == "Makefile" || name == "makefile") return {"Makefile", "text-x-generic"};

    // Documents
    if (ext == "pdf") return {"PDF Document", "application-pdf"};
    if (ext == "md" || ext == "markdown") return {"Markdown Document", "text-x-markdown"};
    if (ext == "txt" || ext == "text" || ext == "log") return {"Plain Text", "text-plain"};
    if (ext == "csv" || ext == "tsv") return {"CSV Table", "x-office-spreadsheet"};
    if (ext == "doc" || ext == "docx" || ext == "odt") return {"Document", "x-office-document"};
    if (ext == "xls" || ext == "xlsx" || ext == "ods") return {"Spreadsheet", "x-office-spreadsheet"};
    if (ext == "ppt" || ext == "pptx" || ext == "odp") return {"Presentation", "x-office-presentation"};

    // Archives
    if (ext == "zip") return {"Zip Archive", "application-zip"};
    if (ext == "tar" || ext == "gz" || ext == "xz" || ext == "bz2" || ext == "tgz" || ext == "7z") {
        return {"Archive", "package-x-generic"};
    }

    // Software packages (packages.hpp installs them)
    if (ext == "rpm") return {"RPM Package", "package-x-generic"};
    if (ext == "deb") return {"Debian Package", "package-x-generic"};

    // Fonts
    if (ext == "ttf" || ext == "otf" || ext == "woff" || ext == "woff2") {
        return {"Font", "font-x-generic"};
    }

    if (isExec) return {"Executable", "application-x-executable"};
    return {"Document", "text-x-generic"};
}

bool FsModel::openWithDefault(const std::string &path) {
    return spawnDetached({"xdg-open", path});
}

namespace {
// Path= in a .trashinfo is URI-escaped (the trash spec): everything but unreserved and '/'
std::string trashEscape(const std::string &path) {
    std::string out;
    for (unsigned char ch : path) {
        if (std::isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') out.push_back(char(ch));
        else { char b[4]; std::snprintf(b, sizeof(b), "%%%02X", ch); out += b; }
    }
    return out;
}

// A trash directory we may use: a real directory (not a symlink), ours, and only ours
bool usableTrashDir(const std::string &dir) {
    struct stat st{};
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) return false;
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) return false;
    return (::mkdir((dir + "/files").c_str(), 0700) == 0 || errno == EEXIST) &&
           (::mkdir((dir + "/info").c_str(), 0700) == 0 || errno == EEXIST);
}
}  // namespace

bool FsModel::moveToTrash(const std::string &path, std::string *error, std::string *trashedAt) {
    const fs::path p = fs::path(path).lexically_normal();
    const std::string name = p.filename().string();
    auto fail = [&](const std::string &why) {
        if (error) *error = "Couldn’t move “" + (name.empty() ? path : name) + "” to the trash: " + why;
        return false;
    };
    struct stat st{};
    if (name.empty() || ::lstat(p.c_str(), &st) != 0) return fail(std::strerror(errno ? errno : ENOENT));  // lstat: a broken link can go too

    // The home trash when the item is on the same drive, else the drive's own trash
    const std::string home = getHomeDir();
    const char *xdh = std::getenv("XDG_DATA_HOME");
    const std::string homeTrash = ((xdh && *xdh == '/') ? std::string(xdh) : home + "/.local/share") + "/Trash";
    std::error_code ec;
    fs::create_directories(homeTrash, ec);
    std::string trashDir, infoPath;
    struct stat hs{};
    if (usableTrashDir(homeTrash) && ::stat(homeTrash.c_str(), &hs) == 0 && hs.st_dev == st.st_dev) {
        trashDir = homeTrash;
        infoPath = p.string();
    } else {
        // $topdir: the mount point the item is under (walk up while the device stays the same)
        fs::path top = p.parent_path();
        while (top.has_relative_path()) {
            struct stat ps{};
            if (::stat(top.parent_path().c_str(), &ps) != 0 || ps.st_dev != st.st_dev) break;
            top = top.parent_path();
        }
        const std::string topdir = top.string();
        const std::string uid = std::to_string(::getuid());
        // $topdir/.Trash/$uid when the admin made .Trash (a sticky directory, not a link)
        struct stat ts{};
        const std::string admin = (topdir == "/" ? "" : topdir) + "/.Trash";
        if (::lstat(admin.c_str(), &ts) == 0 && S_ISDIR(ts.st_mode) && (ts.st_mode & S_ISVTX) &&
            usableTrashDir(admin + "/" + uid)) {
            trashDir = admin + "/" + uid;
        } else if (usableTrashDir((topdir == "/" ? "" : topdir) + "/.Trash-" + uid)) {
            trashDir = (topdir == "/" ? "" : topdir) + "/.Trash-" + uid;
        } else {
            return fail("this drive has no trash. Delete it permanently instead.");
        }
        // Relative to $topdir, as the spec has it for a drive's trash
        infoPath = p.lexically_relative(top).string();
    }

    // Reserve a free name: the .trashinfo is made with O_EXCL first, so two trashings never
    // take the same one
    const std::string stem = p.stem().string(), ext = p.extension().string();
    std::string candidate;
    int fd = -1;
    for (int n = 1; n < 10000 && fd < 0; ++n) {
        candidate = n == 1 ? name : stem + "_" + std::to_string(n - 1) + ext;
        struct stat cs{};
        if (::lstat((trashDir + "/files/" + candidate).c_str(), &cs) == 0) continue;
        fd = ::open((trashDir + "/info/" + candidate + ".trashinfo").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) return fail(std::strerror(errno));
    }
    if (fd < 0) return fail("no free name in the trash");
    const std::string infoFile = trashDir + "/info/" + candidate + ".trashinfo";

    const time_t now = std::time(nullptr);
    struct tm tmLocal{};
    localtime_r(&now, &tmLocal);  // the spec: the user's local time
    char date[32];
    std::strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tmLocal);
    const std::string info = "[Trash Info]\nPath=" + trashEscape(infoPath) + "\nDeletionDate=" + date + "\n";
    const bool wrote = ::write(fd, info.data(), info.size()) == ssize_t(info.size());
    ::close(fd);
    if (!wrote) { ::unlink(infoFile.c_str()); return fail("couldn’t write the trash record"); }

    if (::rename(p.c_str(), (trashDir + "/files/" + candidate).c_str()) != 0) {
        const int er = errno;
        ::unlink(infoFile.c_str());  // no record left behind for an item that didn't go
        return fail(std::strerror(er));
    }
    if (trashedAt) *trashedAt = trashDir + "/files/" + candidate;
    return true;
}

bool FsModel::createFolder(const std::string &parentDir, const std::string &baseName) {
    std::error_code ec;
    fs::path target = fs::path(parentDir) / baseName;
    int counter = 2;
    while (fs::exists(target, ec)) {
        target = fs::path(parentDir) / (baseName + " " + std::to_string(counter++));
    }
    return fs::create_directory(target, ec);
}

bool FsModel::renameItem(const std::string &oldPath, const std::string &newName) {
    if (newName.empty() || newName.find('/') != std::string::npos) return false;
    std::error_code ec;
    fs::path p(oldPath);
    fs::path dest = p.parent_path() / newName;
    if (fs::exists(dest, ec)) return false;
    fs::rename(p, dest, ec);
    return !ec;
}

namespace {
constexpr char kCommentAttr[] = "user.xdg.comment";
}

std::string FsModel::readComment(const std::string &path) {
    if (path.empty() || path.rfind("recent:", 0) == 0 || path.rfind("recent:///", 0) == 0) return {};
    const ssize_t size = getxattr(path.c_str(), kCommentAttr, nullptr, 0);
    if (size <= 0) return {};
    std::string val(size, '\0');
    const ssize_t got = getxattr(path.c_str(), kCommentAttr, val.data(), val.size());
    if (got <= 0) return {};
    val.resize(got);
    return val;
}

bool FsModel::writeComment(const std::string &path, const std::string &text) {
    if (path.empty() || path.rfind("recent:", 0) == 0 || path.rfind("recent:///", 0) == 0) return false;
    size_t first = text.find_first_not_of(" \t\n\r");
    if (first == std::string::npos) {
        return removexattr(path.c_str(), kCommentAttr) == 0 || errno == ENODATA;
    }
    size_t last = text.find_last_not_of(" \t\n\r");
    std::string trimmed = text.substr(first, last - first + 1);
    return setxattr(path.c_str(), kCommentAttr, trimmed.data(), trimmed.size(), 0) == 0;
}

bool FsModel::canComment(const std::string &path) {
    if (path.empty()) return false;
    if (path.rfind("recent:", 0) == 0 || path.rfind("recent:///", 0) == 0) return false;
    if (path.find("/.local/share/Trash") != std::string::npos) return false;
    std::error_code ec;
    if (!fs::exists(path, ec)) return false;
    return ::access(path.c_str(), W_OK) == 0;
}

std::string FsModel::formatCreated(const std::string &path) {
    if (path.empty()) return {};
    struct statx stx;
    if (statx(AT_FDCWD, path.c_str(), AT_STATX_SYNC_AS_STAT, STATX_BTIME, &stx) == 0) {
        if (stx.stx_mask & STATX_BTIME) {
            return formatModified(stx.stx_btime.tv_sec);
        }
    }
    return {};
}

std::string FsModel::originUrl(const std::string &path) {
    if (path.empty()) return {};
    char buf[2048];
    ssize_t len = getxattr(path.c_str(), "user.xdg.origin.url", buf, sizeof(buf) - 1);
    if (len <= 0) len = getxattr(path.c_str(), "xdg.origin.url", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        return std::string(buf, len);
    }
    return {};
}

int FsModel::childCount(const std::string &path) {
    std::error_code ec;
    if (!fs::is_directory(path, ec)) return 0;
    int count = 0;
    fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) count++;
    return count;
}

std::string FsModel::xdgDir(const std::string &key) {
    static const std::unordered_map<std::string, std::string> kDefault = {
        {"DESKTOP", "Desktop"}, {"DOCUMENTS", "Documents"}, {"DOWNLOAD", "Downloads"},
        {"PICTURES", "Pictures"}, {"MUSIC", "Music"}, {"VIDEOS", "Videos"},
    };
    const std::string home = getHomeDir();
    // Read once a few seconds at most: places and Recent ask for these on every refresh
    static std::mutex mu;
    static std::unordered_map<std::string, std::string> cache;
    static auto readAt = std::chrono::steady_clock::time_point{};
    std::lock_guard lk(mu);
    const auto now = std::chrono::steady_clock::now();
    if (readAt == std::chrono::steady_clock::time_point{} || now - readAt > std::chrono::seconds(5)) {
        readAt = now;
        cache.clear();
        const char *xch = std::getenv("XDG_CONFIG_HOME");
        const std::string conf = (xch && *xch == '/') ? std::string(xch) : home + "/.config";
        std::ifstream f(conf + "/user-dirs.dirs");
        std::string line;
        while (std::getline(f, line)) {
            // XDG_DOWNLOAD_DIR="$HOME/Downloads"
            if (line.rfind("XDG_", 0) != 0) continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos || eq < 9 || line.compare(eq - 4, 4, "_DIR") != 0) continue;
            const std::string k = line.substr(4, eq - 8);
            std::string v = line.substr(eq + 1);
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            std::string val;
            for (size_t i = 0; i < v.size(); ++i) {  // the shell escapes it may hold
                if (v[i] == '\\' && i + 1 < v.size()) { val.push_back(v[++i]); continue; }
                val.push_back(v[i]);
            }
            if (val.rfind("$HOME", 0) == 0) val = home + val.substr(5);
            else if (val.empty() || val[0] != '/') continue;  // only absolute or $HOME-relative are valid
            while (val.size() > 1 && val.back() == '/') val.pop_back();
            cache[k] = val;
        }
    }
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    auto d = kDefault.find(key);
    return home + "/" + (d != kDefault.end() ? d->second : key);
}

}  // namespace files
