#include "folders.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/palette.hpp"
#include "plugins/storage_client.hpp"
#include "util/json.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include <linux/openat2.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <utility>

namespace swapp {

namespace plugins = stillwater::plugins;
namespace kit = stillwater::ui::kit;

namespace {

constexpr size_t kMaxIo = 4u << 20, kMaxEntries = 10000;

swr_str S(const std::string &s) { return {s.data(), s.size()}; }
std::string str(swr_str s) { return s.ptr ? std::string(s.ptr, s.len) : std::string(); }

int64_t fileStamp(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

struct Fd {
    int fd = -1;
    explicit Fd(int f = -1) : fd(f) {}
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    explicit operator bool() const { return fd >= 0; }
};

// `rel` opened beneath `root`: never above it, through no magic link, an absolute symlink resolved
// against the folder (RESOLVE_BENEATH refuses it).
int beneath(int root, const std::string &rel, int flags, mode_t mode = 0) {
    open_how how{};
    how.flags = uint64_t(flags | O_CLOEXEC);
    how.mode = (flags & O_CREAT) ? mode : 0;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS;
    const std::string p = rel.empty() ? "." : rel;
    return int(::syscall(SYS_openat2, root, p.c_str(), &how, sizeof how));
}

// A path the plugin gave: relative, no NUL. "" is the folder itself.
bool validRel(const std::string &p) { return p.size() <= 4096 && (p.empty() || p[0] != '/') && p.find('\0') == std::string::npos; }

// A path through a hidden name (".ssh", ".config", ".local/share/stillwater/plugin-data/...", "..").
// A granted folder never reaches those: a person's grant of their home folder is their files, not
// their keys, their settings or another plugin's storage (a confined plugin's back channel: docs/plugins.md
// "Connected and confined packages"). The app's own storage ("app") may hold any name.
bool hiddenRel(const std::string &p) {
    size_t at = 0;
    while (at < p.size()) {
        const size_t end = std::min(p.find('/', at), p.size());
        if (end > at && p[at] == '.') return true;
        at = end + 1;
    }
    return false;
}

// "a/b/c" -> "a/b", "c"; "c" -> ".", "c". False when the last part isn't a name.
bool splitLast(std::string p, std::string &parent, std::string &name) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    const auto slash = p.rfind('/');
    parent = slash == std::string::npos ? "." : p.substr(0, slash);
    name = slash == std::string::npos ? p : p.substr(slash + 1);
    return !name.empty() && name != "." && name != "..";
}

std::string errText(int e) {
    switch (e) {
    case ENOENT: return "no such file or folder";
    case EXDEV: return "outside the folder";
    case ELOOP: return "a link that leads outside the folder";
    case EACCES:
    case EPERM: return "permission denied";
    case EISDIR: return "a folder, not a file";
    case ENOTDIR: return "not a folder";
    case EEXIST: return "already exists";
    case ENOTEMPTY: return "the folder isn't empty";
    case ENOSPC: return "no space left";
    case ENOSYS: return "not supported by this kernel (openat2)";
    default: return std::strerror(e);
    }
}

swr_file_entry entryOf(const std::string &name, const struct stat &st) {
    swr_file_entry e{};
    e.name = S(name);
    e.is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
    e.size = S_ISREG(st.st_mode) ? uint64_t(st.st_size) : 0;
    e.modified = int64_t(st.st_mtim.tv_sec);
    return e;
}

std::string tilde(const std::string &path) {
    const char *h = std::getenv("HOME");
    const std::string home = h ? h : "";
    if (!home.empty() && (path == home || path.rfind(home + "/", 0) == 0)) return "~" + path.substr(home.size());
    return path;
}

}  // namespace

std::string xdgUserDir(const std::string &name) {
    const char *h = std::getenv("HOME");
    const std::string home = h && *h ? h : "/";
    if (name.empty()) return home;
    const char *cfg = std::getenv("XDG_CONFIG_HOME");
    std::ifstream in((cfg && *cfg ? std::string(cfg) : home + "/.config") + "/user-dirs.dirs");
    const std::string key = "XDG_" + name + "_DIR=";
    for (std::string line; std::getline(in, line);) {
        if (line.rfind(key, 0) != 0) continue;
        std::string v = line.substr(key.size());
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = home + v.substr(5);
        struct stat st;
        if (!v.empty() && v[0] == '/' && ::stat(v.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return v;
    }
    return home;
}

// ---- Folders ----

Folders::~Folders() {
    if (appFd_ >= 0) ::close(appFd_);
    for (const Opened &o : opened_) ::close(o.dir);
}

int Folders::appRoot(std::string &why) {
    if (appFd_ < 0) {
        timespec ts{};
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        const uint64_t now = uint64_t(ts.tv_sec) * 1000 + uint64_t(ts.tv_nsec / 1000000);
        if (now < appRetryAt_) {
            why = appWhy_;
            return -1;
        }
        appFd_ = stillwater::storage::openApp(m_.id, appWhy_);
        if (appFd_ < 0) {
            appRetryAt_ = now + 10000;
            why = appWhy_;
            return -1;
        }
        // Other programs of this person can't borrow the folder through /proc/<pid>/fd: a process
        // that isn't dumpable is root's to inspect (STILLWATER_APP_DUMPABLE=1 keeps it for gdb).
        const char *keep = std::getenv("STILLWATER_APP_DUMPABLE");
        if (!keep || std::strcmp(keep, "1") != 0) ::prctl(PR_SET_DUMPABLE, 0);
    }
    const int fd = ::fcntl(appFd_, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) why = errText(errno);
    return fd;
}

const plugins::FolderGrant *Folders::grantOf(const std::string &folder) {
    if (const int64_t st = fileStamp(plugins::enabledPath()); st != stamp_) {
        stamp_ = st;
        list_.load();
    }
    return list_.folder(m_.id, folder);
}

std::vector<std::pair<std::string, bool>> Folders::refresh() {
    const bool first = stamp_ == -2;
    if (const int64_t st = fileStamp(plugins::enabledPath()); st != stamp_) {
        stamp_ = st;
        list_.load();
    } else if (!first) {
        return {};
    }
    std::vector<std::pair<std::string, bool>> changed;
    for (const auto &d : m_.folders) {
        const plugins::FolderGrant *g = list_.folder(m_.id, d.id);
        const std::string now = g ? g->path : "";
        auto it = seen_.find(d.id);
        const std::string was = it == seen_.end() ? "" : it->second;
        if (!first && now != was) changed.emplace_back(d.id, !now.empty());
        seen_[d.id] = now;
    }
    return changed;
}

std::string Folders::grant(const std::string &folder, const std::string &path) {
    const plugins::FolderDecl *d = m_.folder(folder);
    if (!d) return "no folder '" + folder + "' in the manifest";
    char *real = ::realpath(path.c_str(), nullptr);
    if (!real) return errText(errno);
    const std::string canon = real;
    std::free(real);
    struct stat st;
    if (::stat(canon.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return "not a folder";
    if (canon == "/") return "not the whole disk";
    if (hiddenRel(canon.substr(1))) return "not a hidden folder";
    list_.load();  // fresh: Settings may have changed it
    if (!list_.enabled(m_.id)) return "the plugin isn't enabled";
    list_.setFolder(m_.id, folder, {canon, d->write});
    if (!list_.save()) return "could not write " + plugins::enabledPath();
    stamp_ = fileStamp(plugins::enabledPath());
    seen_[folder] = canon;
    return {};
}

int Folders::openRoot(const std::string &folder, bool write, std::string &why) {
    if (folder == kAppFolder) return appRoot(why);
    const plugins::FolderDecl *d = m_.folder(folder);
    const plugins::FolderGrant *g = d ? grantOf(folder) : nullptr;
    if (!g) {
        why = d ? "not granted" : "no folder '" + folder + "' in the manifest";
        return -1;
    }
    if (write && !(d->write && g->write)) {
        why = "a read-only folder";
        return -1;
    }
    const int fd = ::open(g->path.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) why = errno == ENOENT ? "the folder is gone (" + tilde(g->path) + ")" : errText(errno);
    return fd;
}

// ---- files handed over ----

namespace {

constexpr size_t kMaxOpened = 1000;

// A plain name in one folder: no '/', not "." or "..".
bool plainName(const std::string &n) {
    return !n.empty() && n.size() <= 255 && n != "." && n != ".." && n.find('/') == std::string::npos && n.find('\0') == std::string::npos;
}

// Up to `len` bytes of `fd` from `offset` into `out`; "" or why not.
std::string readRange(int fd, uint64_t offset, uint32_t len, swr_out *out) {
    struct stat st;
    if (::fstat(fd, &st) != 0) return errText(errno);
    if (!S_ISREG(st.st_mode)) return S_ISDIR(st.st_mode) ? errText(EISDIR) : "not a regular file";
    std::string buf(std::min<size_t>(len, kMaxIo), '\0');
    size_t got = 0;
    while (got < buf.size()) {
        const ssize_t r = ::pread(fd, buf.data() + got, buf.size() - got, off_t(offset + got));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return errText(errno);
        if (r == 0) break;
        got += size_t(r);
    }
    swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(buf.data()), got});
    return {};
}

std::string writeRange(int fd, const swr_files_call &c) {
    if (c.truncate && ::ftruncate(fd, off_t(c.offset)) != 0) return errText(errno);
    size_t put = 0;
    while (put < c.data.len) {
        const ssize_t r = ::pwrite(fd, c.data.ptr + put, c.data.len - put, off_t(c.offset + put));
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return errText(errno);
        put += size_t(r);
    }
    return {};
}

}  // namespace

std::string Folders::addOpened(const std::string &path, std::string &why) {
    char *real = path.empty() || path[0] != '/' ? nullptr : ::realpath(path.c_str(), nullptr);
    if (!real) {
        why = path.empty() || path[0] != '/' ? "not an absolute path" : errText(errno);
        return {};
    }
    const std::string canon = real;
    std::free(real);
    struct stat st;
    if (::stat(canon.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        why = "not a regular file";
        return {};
    }
    const auto slash = canon.rfind('/');
    const std::string dir = slash == 0 ? "/" : canon.substr(0, slash), name = canon.substr(slash + 1);
    const int fd = ::open(dir.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        why = errText(errno);
        return {};
    }
    struct stat ds;
    ::fstat(fd, &ds);
    for (size_t i = 0; i < opened_.size(); ++i) {  // the same file again: the same id
        struct stat os;
        if (opened_[i].name == name && ::fstat(opened_[i].dir, &os) == 0 && os.st_dev == ds.st_dev && os.st_ino == ds.st_ino) {
            ::close(fd);
            opened_[i].readOnly = false;
            return "opened:" + std::to_string(i);
        }
    }
    if (opened_.size() >= kMaxOpened) {
        ::close(fd);
        why = "too many files handed over";
        return {};
    }
    opened_.push_back({fd, name, {}, canon, false});
    return "opened:" + std::to_string(opened_.size() - 1);
}

std::string Folders::openedPath(const std::string &id) {
    const Opened *o = openedOf(id);
    return o ? o->path : std::string();
}

int32_t Folders::openedCall(Opened &o, const swr_files_call &c, swr_out *out, swr_out *err) {
    const std::string path = str(c.path), path2 = str(c.path2);
    auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    switch (c.op) {
    case SWR_FILES_GRANTED: return 1;
    case SWR_FILES_NAME: swr_out_str(out, S(o.name)); return 0;
    case SWR_FILES_REQUEST: return fail("a file handed over needs no request");
    case SWR_FILES_LIST: {  // the file and what the app made beside it
        if (!path.empty()) return fail(errText(ENOTDIR));
        std::vector<std::string> names{o.name};
        names.insert(names.end(), o.created.begin(), o.created.end());
        for (const std::string &n : names) {
            struct stat st;
            if (::fstatat(o.dir, n.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            const swr_file_entry e = entryOf(n, st);
            swr_out_entry(out, &e);
        }
        return 0;
    }
    case SWR_FILES_MKDIR: return fail("no folders beside a file handed over");
    default: break;
    }
    if (path.empty()) {  // the file itself: read-only
        if (c.op != SWR_FILES_STAT && c.op != SWR_FILES_READ) return fail("the file handed over is read-only: make a new one beside it");
        Fd fd(::openat(o.dir, o.name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        if (!fd) return fail(errText(errno));
        if (c.op == SWR_FILES_READ) {
            const std::string why = readRange(fd.fd, c.offset, c.len, out);
            return why.empty() ? 0 : fail(why);
        }
        struct stat st;
        if (::fstat(fd.fd, &st) != 0) return fail(errText(errno));
        const swr_file_entry e = entryOf(o.name, st);
        swr_out_entry(out, &e);
        return 0;
    }
    if (o.readOnly) return fail("a file opened again is read-only, and nothing can be made beside it");
    if (!plainName(path)) return fail("only a name beside the file handed over");
    const bool mine = o.created.count(path) > 0;
    if (!mine && c.op != SWR_FILES_WRITE) return fail(errText(ENOENT));  // others' files there aren't seen
    switch (c.op) {
    case SWR_FILES_STAT: {
        struct stat st;
        if (::fstatat(o.dir, path.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return fail(errText(errno));
        const swr_file_entry e = entryOf(path, st);
        swr_out_entry(out, &e);
        return 0;
    }
    case SWR_FILES_READ: {
        Fd fd(::openat(o.dir, path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        if (!fd) return fail(errText(errno));
        const std::string why = readRange(fd.fd, c.offset, c.len, out);
        return why.empty() ? 0 : fail(why);
    }
    case SWR_FILES_WRITE: {
        if (c.data.len > kMaxIo) return fail("more than 4 MiB in one write");
        // A new name: created only if nothing is there (O_EXCL), so nothing is ever overwritten.
        Fd fd(::openat(o.dir, path.c_str(), O_WRONLY | O_NOFOLLOW | O_CLOEXEC | (mine ? 0 : O_CREAT | O_EXCL), 0644));
        if (!fd) return fail(errText(errno));
        if (!mine) o.created.insert(path);
        const std::string why = writeRange(fd.fd, c);
        return why.empty() ? 0 : fail(why);
    }
    case SWR_FILES_REMOVE:
        if (::unlinkat(o.dir, path.c_str(), 0) != 0) return fail(errText(errno));
        o.created.erase(path);
        return 0;
    case SWR_FILES_RENAME:
        if (!plainName(path2)) return fail("only a name beside the file handed over");
        if (::renameat2(o.dir, path.c_str(), o.dir, path2.c_str(), RENAME_NOREPLACE) != 0) return fail(errText(errno));
        o.created.erase(path);
        o.created.insert(path2);
        return 0;
    default: return fail("unknown files call");
    }
}

int32_t Folders::call(const swr_files_call &c, swr_out *out, swr_out *err, std::string &request) {
    const std::string id = str(c.id), path = str(c.path), path2 = str(c.path2);
    auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    if (c.op == SWR_FILES_KEEP || c.op == SWR_FILES_RECALL || c.op == SWR_FILES_FORGET) return keepCall(c, out, err);
    if (id.rfind("opened:", 0) == 0) {
        Opened *o = openedOf(id);
        return o ? openedCall(*o, c, out, err) : fail("no such file handed over");
    }
    const plugins::FolderDecl *decl = m_.folder(id);
    if (id == kAppFolder) {
        switch (c.op) {
        case SWR_FILES_GRANTED: {
            std::string why;
            const int fd = appRoot(why);
            if (fd < 0) return 0;
            ::close(fd);
            return 2;
        }
        case SWR_FILES_NAME: swr_out_str(out, S(std::string("App storage"))); return 0;
        case SWR_FILES_REQUEST: return fail("the app's own storage needs no request");
        default: break;
        }
    } else switch (c.op) {
    case SWR_FILES_GRANTED: {
        const plugins::FolderGrant *g = decl ? grantOf(id) : nullptr;
        return !g ? 0 : (decl->write && g->write) ? 2 : 1;
    }
    case SWR_FILES_NAME: {
        const plugins::FolderGrant *g = decl ? grantOf(id) : nullptr;
        if (!g) return fail("not granted");
        const std::string name = g->path.substr(g->path.rfind('/') + 1);
        swr_out_str(out, S(name.empty() ? g->path : name));
        return 0;
    }
    case SWR_FILES_REQUEST:
        if (!decl) return fail("no folder '" + id + "' in the manifest");
        request = id;
        return 0;
    default: break;
    }
    if (!validRel(path) || !validRel(path2)) return fail("not a path inside the folder");
    const bool granted = id != kAppFolder && id.rfind("opened:", 0) != 0;
    if (granted && (hiddenRel(path) || hiddenRel(path2))) {
        auto up = [](const std::string &p) { return p == ".." || p.rfind("../", 0) == 0 || p.find("/../") != std::string::npos || (p.size() >= 3 && p.compare(p.size() - 3, 3, "/..") == 0); };
        return fail(up(path) || up(path2) ? "outside the folder" : "hidden files and folders are not shared");
    }
    const bool writes = c.op == SWR_FILES_WRITE || c.op == SWR_FILES_REMOVE || c.op == SWR_FILES_MKDIR || c.op == SWR_FILES_RENAME;
    std::string why;
    Fd root(openRoot(id, writes, why));
    if (!root) return fail(why);

    switch (c.op) {
    case SWR_FILES_LIST: {
        const int fd = beneath(root.fd, path, O_RDONLY | O_DIRECTORY);
        if (fd < 0) return fail(errText(errno));
        DIR *dir = ::fdopendir(fd);
        if (!dir) {
            const int e = errno;
            ::close(fd);
            return fail(errText(e));
        }
        size_t n = 0;
        while (dirent *de = ::readdir(dir)) {
            const std::string name = de->d_name;
            if (name == "." || name == "..") continue;
            if (granted && name[0] == '.') continue;  // hiddenRel: not listed either
            struct stat st;
            if (::fstatat(::dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            const swr_file_entry e = entryOf(name, st);
            swr_out_entry(out, &e);
            if (++n >= kMaxEntries) break;
        }
        ::closedir(dir);
        return 0;
    }
    case SWR_FILES_STAT: {
        Fd fd(beneath(root.fd, path, O_PATH));
        if (!fd) return fail(errText(errno));
        struct stat st;
        if (::fstat(fd.fd, &st) != 0) return fail(errText(errno));
        std::string parent, name;
        if (!splitLast(path, parent, name)) name = "";
        const swr_file_entry e = entryOf(name, st);
        swr_out_entry(out, &e);
        return 0;
    }
    case SWR_FILES_READ: {
        Fd fd(beneath(root.fd, path, O_RDONLY));
        if (!fd) return fail(errText(errno));
        struct stat st;
        if (::fstat(fd.fd, &st) != 0) return fail(errText(errno));
        if (!S_ISREG(st.st_mode)) return fail(S_ISDIR(st.st_mode) ? errText(EISDIR) : "not a regular file");
        std::string buf(std::min<size_t>(c.len, kMaxIo), '\0');
        size_t got = 0;
        while (got < buf.size()) {
            const ssize_t r = ::pread(fd.fd, buf.data() + got, buf.size() - got, off_t(c.offset + got));
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return fail(errText(errno));
            if (r == 0) break;
            got += size_t(r);
        }
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(buf.data()), got});
        return 0;
    }
    case SWR_FILES_WRITE: {
        if (c.data.len > kMaxIo) return fail("more than 4 MiB in one write");
        if (path.empty()) return fail(errText(EISDIR));
        Fd fd(beneath(root.fd, path, O_WRONLY | O_CREAT, 0644));
        if (!fd) return fail(errText(errno));
        if (c.truncate && ::ftruncate(fd.fd, off_t(c.offset)) != 0) return fail(errText(errno));
        size_t put = 0;
        while (put < c.data.len) {
            const ssize_t r = ::pwrite(fd.fd, c.data.ptr + put, c.data.len - put, off_t(c.offset + put));
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return fail(errText(errno));
            put += size_t(r);
        }
        return 0;
    }
    case SWR_FILES_REMOVE:
    case SWR_FILES_MKDIR: {
        std::string parent, name;
        if (!splitLast(path, parent, name)) return fail("not a name inside the folder");
        Fd dir(beneath(root.fd, parent, O_PATH | O_DIRECTORY));
        if (!dir) return fail(errText(errno));
        int r;
        if (c.op == SWR_FILES_MKDIR) {
            r = ::mkdirat(dir.fd, name.c_str(), 0755);
        } else {
            r = ::unlinkat(dir.fd, name.c_str(), 0);
            if (r != 0 && (errno == EISDIR || errno == EPERM)) r = ::unlinkat(dir.fd, name.c_str(), AT_REMOVEDIR);
        }
        return r == 0 ? 0 : fail(errText(errno));
    }
    case SWR_FILES_RENAME: {
        std::string p1, n1, p2, n2;
        if (!splitLast(path, p1, n1) || !splitLast(path2, p2, n2)) return fail("not a name inside the folder");
        Fd d1(beneath(root.fd, p1, O_PATH | O_DIRECTORY)), d2(beneath(root.fd, p2, O_PATH | O_DIRECTORY));
        if (!d1 || !d2) return fail(errText(errno));
        return ::renameat(d1.fd, n1.c_str(), d2.fd, n2.c_str()) == 0 ? 0 : fail(errText(errno));
    }
    default: return fail("unknown files call");
    }
}

Folders::Opened *Folders::openedOf(const std::string &id) {
    if (id.rfind("opened:", 0) != 0 || id.size() == 7) return nullptr;
    char *end = nullptr;
    const unsigned long n = std::strtoul(id.c_str() + 7, &end, 10);
    return *end || n >= opened_.size() ? nullptr : &opened_[n];
}

int32_t Folders::keepCall(const swr_files_call &c, swr_out *out, swr_out *err) {
    constexpr size_t kMaxKept = 5000;
    auto fail = [&](const std::string &why) {
        swr_out_str(err, S(why));
        return -1;
    };
    if (!keptRead_) {
        keptRead_ = true;
        std::ifstream in(plugins::dataDir(m_.id) + "/kept-files.json");
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        for (const auto &[name, v] : stillwater::json::parse(text).o)
            if (v.kind == stillwater::json::Value::String && !v.s.empty() && v.s[0] == '/' && kept_.size() < kMaxKept) kept_[name] = v.s;
    }
    if (c.op == SWR_FILES_KEEP) {
        const Opened *o = openedOf(str(c.id));
        if (!o) return fail("no such file handed over");
        for (const auto &[name, path] : kept_)
            if (path == o->path) return swr_out_str(out, S(name)), 0;
        if (kept_.size() >= kMaxKept) return fail("too many files kept");
        unsigned char r[12];
        if (::getrandom(r, sizeof r, 0) != ssize_t(sizeof r)) return fail("no random numbers");
        std::string name;
        for (const unsigned char b : r) name += "0123456789abcdef"[b >> 4], name += "0123456789abcdef"[b & 15];
        kept_[name] = o->path;
        if (!saveKept()) {
            kept_.erase(name);
            return fail("could not write it down");
        }
        swr_out_str(out, S(name));
        return 0;
    }
    const auto it = kept_.find(str(c.path));
    if (c.op == SWR_FILES_FORGET) {
        if (it != kept_.end()) kept_.erase(it), saveKept();
        return 0;
    }
    if (it == kept_.end()) return fail("no such file kept");
    // Still the file itself: a link put in its place could lead anywhere.
    char *real = ::realpath(it->second.c_str(), nullptr);
    if (!real) return fail(errText(errno));
    const bool same = it->second == real;
    std::free(real);
    if (!same) return fail("it is a link to another file now");
    const size_t before = opened_.size();
    std::vector<bool> was;
    for (const Opened &o : opened_) was.push_back(o.readOnly);
    std::string why;
    const std::string id = addOpened(it->second, why);
    if (id.empty()) return fail(why);
    if (opened_.size() > before) opened_.back().readOnly = true;
    else if (Opened *o = openedOf(id)) o->readOnly = was[size_t(o - opened_.data())];
    swr_out_str(out, S(id));
    return 0;
}

bool Folders::saveKept() const {
    stillwater::json::Value v;
    v.kind = stillwater::json::Value::Object;
    for (const auto &[name, path] : kept_) {
        stillwater::json::Value p;
        p.kind = stillwater::json::Value::String;
        p.s = path;
        v.o.emplace_back(name, std::move(p));
    }
    const std::string file = plugins::dataDir(m_.id) + "/kept-files.json", part = file + ".new", text = stillwater::json::dump(v);
    {
        Fd fd(::open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (!fd || ::write(fd.fd, text.data(), text.size()) != ssize_t(text.size())) return false;
    }
    return ::rename(part.c_str(), file.c_str()) == 0;
}

int Folders::openAny(const std::string &folder, const std::string &path, const std::string &packageDir, std::string &why) {
    if (folder.rfind("opened:", 0) == 0) {
        Opened *o = openedOf(folder);
        const bool mine = o && !path.empty() && o->created.count(path);
        if (!o || (!path.empty() && !mine)) {
            why = o ? errText(ENOENT) : "no such file handed over";
            return -1;
        }
        Fd fd(::openat(o->dir, (mine ? path : o->name).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        struct stat st;
        if (!fd || ::fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            why = fd ? "not a regular file" : errText(errno);
            return -1;
        }
        return std::exchange(fd.fd, -1);
    }
    if (folder == "package") {
        if (!validRel(path) || path.empty()) return why = "not a path inside the package", -1;
        Fd root(::open((packageDir + "/assets").c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
        Fd fd(root ? beneath(root.fd, path, O_RDONLY | O_NONBLOCK) : -1);
        struct stat st;
        if (!fd || ::fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            why = fd ? "not a regular file" : errText(errno);
            return -1;
        }
        return std::exchange(fd.fd, -1);
    }
    if (folder != kAppFolder && hiddenRel(path)) return why = "hidden files and folders are not shared", -1;
    return openFile(folder, path, why);
}

int Folders::createFile(const std::string &folder, const std::string &path, std::string &why) {
    int fd = -1;
    if (folder.rfind("opened:", 0) == 0) {
        Opened *o = openedOf(folder);
        if (!o || o->readOnly || !plainName(path)) return why = "only a new name beside a file handed over", -1;
        fd = ::openat(o->dir, path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0) o->created.insert(path);
    } else {
        std::string parent, name;
        if (!validRel(path) || !splitLast(path, parent, name) || (folder != kAppFolder && hiddenRel(path))) return why = "not a name inside the folder", -1;
        Fd root(openRoot(folder, true, why));
        if (!root) return -1;
        fd = beneath(root.fd, path, O_RDWR | O_CREAT | O_EXCL, 0644);
    }
    if (fd < 0) why = errText(errno);
    return fd;
}

void Folders::removeCreated(const std::string &folder, const std::string &path) {
    if (Opened *o = openedOf(folder)) {
        if (o->created.erase(path)) ::unlinkat(o->dir, path.c_str(), 0);
        return;
    }
    std::string parent, name, why;
    if (!splitLast(path, parent, name)) return;
    Fd root(openRoot(folder, true, why));
    Fd dir(root ? beneath(root.fd, parent, O_PATH | O_DIRECTORY) : -1);
    if (dir) ::unlinkat(dir.fd, name.c_str(), 0);
}

int Folders::openFile(const std::string &folder, const std::string &path, std::string &why) {
    if (!validRel(path) || path.empty()) {
        why = "not a path inside the folder";
        return -1;
    }
    Fd root(openRoot(folder, false, why));
    if (!root) return -1;
    const int fd = beneath(root.fd, path, O_RDONLY);
    if (fd < 0) {
        why = errText(errno);
        return -1;
    }
    struct stat st;
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        why = S_ISDIR(st.st_mode) ? errText(EISDIR) : "not a regular file";
        ::close(fd);
        return -1;
    }
    return fd;
}

int Folders::openFolder(const std::string &folder, std::string &why) {
    Fd root(openRoot(folder, false, why));
    if (!root) return -1;
    const int fd = beneath(root.fd, "", O_RDONLY | O_DIRECTORY);
    if (fd < 0) why = errText(errno);
    return fd;
}

int openBeneath(int root, const std::string &rel, int flags) { return beneath(root, rel, flags); }
std::string folderError(int e) { return errText(e); }

// ---- FolderPicker ----

namespace {
constexpr float kW = 460, kH = 540, kPad = 20, kRowH = 44, kListTop = 150, kFooterH = 68;
WindowSpec pickerWindow(const char *appId, std::string title, int height, int minHeight) {
    WindowSpec spec;
    spec.appId = appId;  // a dialog: it floats (the core's rule)
    spec.title = std::move(title);
    spec.width = int(kW), spec.height = height, spec.minWidth = 360, spec.minHeight = minHeight;
    return spec;
}
}

FolderPicker::FolderPicker(Display &d, const stillwater::ui::Theme &theme, const std::string &folderId, const std::string &appName,
                           const std::string &purpose, bool write, const std::string &start)
    : HostWindow(d, theme, pickerWindow("myshell-dialog:stillwater-folder-picker", "Choose a folder for " + appName, int(kH), 360)), id_(folderId),
      appName_(appName), purpose_(purpose), write_(write) {
    enter(start);
}

FolderPicker::FolderPicker(Display &d, const stillwater::ui::Theme &theme, const std::string &appName, FileMode mode,
                           const std::string &start)
    : HostWindow(d, theme, pickerWindow("myshell-dialog:stillwater-file-picker",
                                        (mode.title.empty() ? std::string(mode.multiple ? "Open files" : "Open a file") : mode.title) + " — " + appName,
                                        int(kH) + 40, 400)),
      appName_(appName), files_(true), mode_(std::move(mode)) {
    enter(start);
}

bool typeMatches(const std::string &name, const std::vector<std::string> &types) { return plugins::fileTypeMatches(name, types); }

void FolderPicker::enter(const std::string &dir) {
    char *real = ::realpath(dir.c_str(), nullptr);
    dir_ = real ? real : "/";
    std::free(real);
    subdirs_.clear();
    fileNames_.clear();
    picked_.clear();
    error_.clear();
    if (DIR *d = ::opendir(dir_.c_str())) {
        while (dirent *de = ::readdir(d)) {
            const std::string name = de->d_name;
            if (name.empty() || name[0] == '.') continue;  // ".", "..", hidden
            struct stat st;
            if (::fstatat(::dirfd(d), de->d_name, &st, 0) != 0) continue;
            if (S_ISDIR(st.st_mode)) subdirs_.push_back(name);
            else if (files_ && S_ISREG(st.st_mode) && typeMatches(name, mode_.types)) fileNames_.push_back(name);
            if (subdirs_.size() + fileNames_.size() >= kMaxEntries) break;
        }
        ::closedir(d);
        auto byName = [](const std::string &a, const std::string &b) { return ::strcasecmp(a.c_str(), b.c_str()) < 0; };
        std::sort(subdirs_.begin(), subdirs_.end(), byName);
        std::sort(fileNames_.begin(), fileNames_.end(), byName);
    } else {
        error_ = errText(errno);
    }
    scroll_ = 0;
    dirty_ = true;
}

void FolderPicker::finishFiles() {
    std::string paths;
    for (size_t i : picked_) {
        if (!paths.empty()) paths += '\n';
        paths += (dir_ == "/" ? "/" : dir_ + "/") + fileNames_[i];
    }
    if (!paths.empty()) finish(paths);
}

void FolderPicker::paint() {
    dirty_ = false;
    SkCanvas *c = wl_->record();
    const float W = float(wl_->width), H = float(wl_->height);
    ui_.begin(c, d_.gpu(), theme_, 0, 12, W, H);
    const kit::Palette &P = ui_.pal();
    kit::fill(ui_, {0, 0, W, H}, 0, P.windowBody);

    // What is asked, by whom.
    if (files_) {
        kit::label(ui_, mode_.title.empty() ? (mode_.multiple ? "Open files" : "Open a file") : mode_.title, {kPad, 16, W - 2 * kPad, 30},
                   kit::type::titleLarge, P.colorOnSurface);
        kit::label(ui_, "For " + appName_, {kPad, 50, W - 2 * kPad, 20}, kit::type::bodyMedium, P.colorOnSurface);
        kit::label(ui_, "It can read the files you open and make new ones beside them, nothing else there.",
                   {kPad, 72, W - 2 * kPad, 18}, kit::type::bodySmall, P.colorOnSurfaceVariant);
    } else {
        kit::label(ui_, "Choose a folder", {kPad, 16, W - 2 * kPad, 30}, kit::type::titleLarge, P.colorOnSurface);
        kit::label(ui_, appName_ + " asks for: " + purpose_, {kPad, 50, W - 2 * kPad, 20}, kit::type::bodyMedium, P.colorOnSurface);
        kit::label(ui_, write_ ? "It can read and change the files in the folder you choose, and nothing else."
                               : "It can read the files in the folder you choose, and nothing else.",
                   {kPad, 72, W - 2 * kPad, 18}, kit::type::bodySmall, P.colorOnSurfaceVariant);
    }

    // Where we are, and up.
    kit::iconButton(ui_, "pick/up", kPad - 4, 100, {.icon = "arrow_upward", .size = 40, .enabled = dir_ != "/"});
    ui_.call("pick/up", "The folder above");
    kit::label(ui_, tilde(dir_), {kPad + 44, 100, W - 2 * kPad - 44, 40}, kit::type::titleSmall, P.colorOnSurface);

    // Its subfolders.
    const float listH = std::max(40.f, H - kListTop - kFooterH);
    kit::fill(ui_, {kPad - 8, kListTop - 4, W - 2 * kPad + 16, listH + 8}, 12, P.surfaceContainer);
    const size_t rows = subdirs_.size() + fileNames_.size();
    maxScroll_ = std::max(0.f, float(rows) * kRowH - listH);
    scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
    ui_.hit("pick/list", {kPad - 8, kListTop - 4, W - 2 * kPad + 16, listH + 8}, 12, kit::kWheel);
    {
        kit::Ui::Scope scope(ui_, {kPad - 8, kListTop, W - 2 * kPad + 16, listH}, 0, -kit::pixelOffset(ui_, scroll_));
        if (!error_.empty() || rows == 0) {
            kit::label(ui_, !error_.empty() ? "Can't open it: " + error_ : files_ ? "Nothing to open here" : "No folders inside",
                       {kPad, kListTop + 12, W - 2 * kPad, 24}, kit::type::bodyMedium, P.colorOnSurfaceVariant, kit::Align::Center);
        }
        const int first = int(scroll_ / kRowH);
        for (int i = std::max(0, first); i < int(rows) && float(i) * kRowH < scroll_ + listH + kRowH; ++i) {
            const kit::Box row{kPad - 4, kListTop + float(i) * kRowH + 2, W - 2 * kPad + 8, kRowH - 4};
            if (size_t(i) < subdirs_.size()) {
                kit::listRow(ui_, "pick/dir/" + std::to_string(i), row, {.icon = "folder", .text = subdirs_[size_t(i)], .trailingIcon = "chevron_right"});
            } else {
                const size_t f = size_t(i) - subdirs_.size();
                const bool on = picked_.count(f) > 0;
                kit::listRow(ui_, "pick/file/" + std::to_string(f), row,
                             {.icon = "image", .text = fileNames_[f], .trailingIcon = on ? "check_circle" : "", .selected = on, .followsSelection = true});
            }
        }
    }

    // Cancel, Choose.
    const std::string openText = picked_.size() > 1 ? "Open " + std::to_string(picked_.size()) + " files" : "Open";
    const kit::PillSpec choose{.text = files_ ? openText : "Choose this folder", .variant = kit::PillVariant::Filled, .compact = false,
                               .enabled = files_ ? !picked_.empty() : dir_ != "/"};
    const kit::PillSpec cancel{.text = "Cancel", .variant = kit::PillVariant::Text, .compact = false};
    const float cw = kit::pillWidth(ui_, choose), xw = kit::pillWidth(ui_, cancel);
    const float by = H - kFooterH + (kFooterH - 40) / 2;
    kit::pillButton(ui_, "pick/choose", W - kPad - cw, by, choose);
    kit::pillButton(ui_, "pick/cancel", W - kPad - cw - 8 - xw, by, cancel);

    ui_.end();
    wl_->touch(ui_.touchAreas());
    wl_->present();
    if (ui_.moving()) dirty_ = true;
}

void FolderPicker::act(const kit::Event &e) {
    std::string rest;
    if (e.kind != kit::Event::Click) return;
    if (e.is("pick/up")) {
        if (dir_ != "/") enter(dir_.substr(0, std::max<size_t>(1, dir_.rfind('/'))));
    } else if (e.under("pick/dir/", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < subdirs_.size()) enter(dir_ == "/" ? "/" + subdirs_[i] : dir_ + "/" + subdirs_[i]);
    } else if (e.under("pick/file/", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i >= fileNames_.size()) return;
        if (picked_.count(i)) picked_.erase(i);
        else {
            if (!mode_.multiple) picked_.clear();
            picked_.insert(i);
        }
        dirty_ = true;
    } else if (e.is("pick/choose")) {
        if (files_) finishFiles();
        else if (dir_ != "/") finish(dir_);
    } else if (e.is("pick/cancel")) {
        finish("");
    }
}

void FolderPicker::scroll(double dy) {
    scroll_ = std::clamp(scroll_ + float(dy), 0.f, maxScroll_);
    dirty_ = true;
}

void FolderPicker::key(uint32_t sym, uint32_t, const std::string &) {
    if (sym == XKB_KEY_Escape) finish("");
    else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (files_) finishFiles();
        else if (dir_ != "/") finish(dir_);
    } else if (sym == XKB_KEY_BackSpace) {
        if (dir_ != "/") enter(dir_.substr(0, std::max<size_t>(1, dir_.rfind('/'))));
    }
}

}  // namespace swapp
