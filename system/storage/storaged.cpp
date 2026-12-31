// stillwater-storaged: the apps' encrypted storage (docs/storage.md). Root, socket-activated
// (stillwater-storaged.socket: /run/stillwater-storaged.sock, any local user may connect; who asks
// is SO_PEERCRED's uid).
//
// Each app of each person has one image: <state>/<uid>/<app id>.img, a sparse file (8 GiB at most,
// only what is written takes disk; ext4 trims what is freed) holding LUKS2 (aes-xts-plain64, a
// 512-bit key derived from the person's storage key: keystore.hpp). It opens on a direct-I/O loop
// device with dm-crypt's work queues bypassed (the cheapest dm-crypt there is: the kernel's AES-NI,
// one copy of each page) and mounts at <run>/<uid>/<app id>, inside a root-only folder: no path
// reaches it. The app's process gets the mounted folder as an open descriptor (SCM_RIGHTS) and
// works beneath it; the files inside belong to the person.
//
// The storage key is unwrapped by the person's password: at sign-in (the PAM module,
// pam_stillwater_storage.so, sends it when the session opens), or later with UNLOCK. It stays in
// this process's locked memory until the person's last session closes (or LOCK): then every image
// is trimmed, unmounted and closed, and the key wiped. The first sign-in with a password makes it.
//
// Requests: one per connection; the text up to the client's shutdown(SHUT_WR); the first line is
// the verb, secrets on the lines after. One reply line, "OK ..." or "ERR why".
//   SESSION-OPEN <uid>\n<password>   root (the PAM module): a session opens; unlock (make the key on
//                                    the first one). No password (autologin, a fingerprint): counted only.
//   SESSION-CLOSE <uid>              root: one closes; the last one locks
//   UNLOCK\n<password>               the asker's storage (root: UNLOCK <uid>)
//   REKEY\n<old>\n<new>              the password changed (root: REKEY <uid>; the PAM module's chauthtok)
//   LOCK                             closes every image of the asker's, forgets the key
//   STATUS                           OK unset|locked|unlocked <images open>
//   PASS app|files|interface|settings|agent   a pass for the asking process (below)
//   CHECK-PASS <uid> <pid>\n<pass>   root and the network broker (system/net): OK and the role, if it is that process's
//   OPEN <app id>\n<pass>\n<key>     the app's folder (made the first time), as a descriptor with "OK"
//   KV-KEY <app id>\n<pass>\n<key>\n<confined|connected>   OK <64 hex chars> (256-bit KV key)
//   CLOSE <app id>\n<pass>           unmounts it
//   LIST\n<pass>                     OK <app id> ... (every image the asker has)
//   FORGET-PUBLISHER <uid> <app id>  root: the next signed package of that id may have the space
//   RESET-CLASS <uid> <app id>       root: wipes the app's image and clears its class pin so a new class may use the id
//   SET-READ <name>\n<pass>          a sealed setting (settings.hpp): OK\n<text>, or NONE
//   SET-WRITE|SET-ADD <name>\n<pass>\n<text>   in its place; or one more line
//   SET-DROP <name>\n<pass>
//   SET-LIST <prefix>\n<pass>        OK <name>=<size> ...
//   EXE <pid>                        the asker's own process, one that can't be looked into (mode 711): OK <path>, only of Settings and the
//                                    web agent. As good as the link in /proc is for the others, no better
//
// OPEN, CLOSE and LIST are for the system's own two programs, stillwater-app and Files. A process is
// one of them when it has a pass: PASS is answered only to a connection made with the
// stillwater-storage group, which only the setgid stillwater-storage-pass has (storage_pass.cpp); it
// then becomes the program. The pass is an HMAC of the process (uid, pid, start time) and its role
// under a secret of this boot, so it is worth nothing to any other process, and outlives a restart
// of this daemon. Looking at /proc/<pid>/exe instead proves little: a program can connect, hand the
// connection on and then become stillwater-app, or have the loader bring its code in (LD_AUDIT).
//
// <key>: who signed the package that asks, as stillwater-app verified it ("" unsigned). The first key
// an app's space is opened with stays its own (<state>/<uid>/<app id>.publisher): a package of the
// same id signed by someone else, or by nobody, gets nothing. Files may open any.
#include "../common/serve.hpp"
#include "keystore.hpp"
#include "settings.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <grp.h>
#include <map>
#include <poll.h>
#include <pwd.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <linux/fs.h>  // after sys/mount.h: glibc before 2.36 clashes with it the other way round
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace st = stillwater::storage;

namespace {

struct Config {
    std::string state = "/var/lib/stillwater-storage";
    std::string run = "/run/stillwater-storage";
    std::string socket = "/run/stillwater-storaged.sock";
    uint64_t imageBytes = 8ull << 30;
    uint64_t keepFree = 2ull << 30;  // an image isn't made when the disk has less than this free
    bool anyClient = false;          // tests: OPEN and LIST from any program
    std::string passGroup = "stillwater-storage";
} cfg;

void logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fputs("stillwater-storaged: ", stderr);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    va_end(ap);
}

// ---- running the tools (cryptsetup, losetup, mkfs.ext4) ----

struct Ran {
    int status = -1;
    std::string out;
};

// argv[0] from /usr/sbin or /usr/bin; `input` on its stdin (the key: never on the command line).
Ran run(const std::vector<std::string> &argv, const std::string &input = {}) {
    Ran r;
    int in[2], out[2];
    if (::pipe2(in, O_CLOEXEC) != 0) return r;
    if (::pipe2(out, O_CLOEXEC) != 0) {
        ::close(in[0]), ::close(in[1]);
        return r;
    }
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::dup2(in[0], 0);
        ::dup2(out[1], 1);
        ::dup2(out[1], 2);
        std::vector<char *> args;
        for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
        args.push_back(nullptr);
        ::setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
        ::setenv("LC_ALL", "C", 1);
        ::execvp(args[0], args.data());
        ::_exit(127);
    }
    ::close(in[0]);
    ::close(out[1]);
    if (pid < 0) {
        ::close(in[1]), ::close(out[0]);
        return r;
    }
    size_t off = 0;
    while (off < input.size()) {
        const ssize_t n = ::write(in[1], input.data() + off, input.size() - off);
        if (n <= 0) break;
        off += size_t(n);
    }
    ::close(in[1]);
    char buf[1024];
    for (ssize_t n; (n = ::read(out[0], buf, sizeof buf)) > 0;)
        if (r.out.size() < 16384) r.out.append(buf, size_t(n));
    ::close(out[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return r;
}

std::string firstLine(const std::string &s) {
    const size_t e = s.find('\n');
    return e == std::string::npos ? s : s.substr(0, e);
}

// ---- files ----

bool readAll(const std::string &path, std::string &out, size_t max = 4096) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return out.size() <= max;
}

// Written whole or not at all (a temporary beside it, fsynced, renamed).
bool writeAtomic(const std::string &path, const std::string &data) {
    const std::string tmp = path + ".new";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = ::write(fd, data.data(), data.size()) == ssize_t(data.size()) && ::fsync(fd) == 0;
    ok = ::close(fd) == 0 && ok;
    if (ok) ok = ::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) ::unlink(tmp.c_str());
    return ok;
}

// A root-only folder; on btrfs, files made in it later skip copy-on-write (the images rewrite
// their blocks in place: no fragmentation, and direct I/O stays direct).
bool rootDir(const std::string &path, bool nocow) {
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return false;
    struct stat st;
    if (::lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != 0) return false;
    ::chmod(path.c_str(), 0700);
    if (nocow) {
        const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd >= 0) {
            int flags = 0;
            if (::ioctl(fd, FS_IOC_GETFLAGS, &flags) == 0 && !(flags & FS_NOCOW_FL)) {
                flags |= FS_NOCOW_FL;
                ::ioctl(fd, FS_IOC_SETFLAGS, &flags);  // not btrfs: nothing to do
            }
            ::close(fd);
        }
    }
    return true;
}

bool validAppId(const std::string &id) {
    if (id.empty() || id.size() > 100 || id[0] == '.' || id[0] == '-' || id.find("..") != std::string::npos) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    });
}

// ---- the people ----

struct Image {
    std::string dm, mount;
};

struct Person {
    uint32_t uid = 0;
    int sessions = 0;
    bool unlocked = false;
    st::Master *key = nullptr;  // in locked memory while unlocked
    std::map<std::string, Image> open;
};

std::map<uint32_t, Person> people;

std::string userDir(uint32_t uid) { return cfg.state + "/" + std::to_string(uid); }
std::string keyPath(uint32_t uid) { return userDir(uid) + "/key"; }
std::string imagePath(uint32_t uid, const std::string &id) { return userDir(uid) + "/" + id + ".img"; }
std::string runDir(uint32_t uid) { return cfg.run + "/" + std::to_string(uid); }
std::string dmName(uint32_t uid, const std::string &id) { return "swstore-" + std::to_string(uid) + "-" + id; }

st::Master *lockedKey() {
    void *p = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    ::mlock(p, 4096);
    ::madvise(p, 4096, MADV_DONTDUMP);
    return new (p) st::Master{};
}
void dropKey(st::Master *&k) {
    if (!k) return;
    st::wipe(k->data(), k->size());
    ::munlock(k, 4096);
    ::munmap(k, 4096);
    k = nullptr;
}

void closeImage(Person &p, const std::string &id) {
    auto it = p.open.find(id);
    if (it == p.open.end()) return;
    const Image img = it->second;
    p.open.erase(it);
    const int fd = ::open(img.mount.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {  // what was freed goes back to the disk (punched out of the sparse file)
        fstrim_range r{0, UINT64_MAX, 0};
        ::ioctl(fd, FITRIM, &r);
        ::close(fd);
    }
    if (::umount2(img.mount.c_str(), 0) != 0) ::umount2(img.mount.c_str(), MNT_DETACH);  // busy: as soon as it isn't
    const Ran r = run({"cryptsetup", "close", "--deferred", img.dm});
    if (r.status != 0) logf("close %s: %s", img.dm.c_str(), firstLine(r.out).c_str());
    ::rmdir(img.mount.c_str());
    logf("uid %u: %s closed", p.uid, id.c_str());
}

void lock(Person &p) {
    std::vector<std::string> ids;
    for (const auto &[id, img] : p.open) ids.push_back(id);
    for (const auto &id : ids) closeImage(p, id);
    dropKey(p.key);
    if (p.unlocked) logf("uid %u: locked", p.uid);
    p.unlocked = false;
}

std::string unlock(Person &p, const std::string &password, bool mayCreate) {
    if (p.unlocked) return {};
    if (password.empty()) return "no password";
    if (!rootDir(cfg.state, false) || !rootDir(userDir(p.uid), true)) return "can't make " + userDir(p.uid);
    std::string file, why;
    st::Master *k = lockedKey();
    if (!k) return "out of memory";
    if (readAll(keyPath(p.uid), file, 4096)) {
        if (!st::unwrap(file, p.uid, password, *k, why)) {
            dropKey(k);
            return why;
        }
    } else {
        if (!mayCreate) {
            dropKey(k);
            return "not set up yet: sign in with your password once";
        }
        if (!st::randomMaster(*k)) {
            dropKey(k);
            return "no random bytes";
        }
        const std::string wrapped = st::wrap(*k, p.uid, password, why);
        if (wrapped.empty() || !writeAtomic(keyPath(p.uid), wrapped)) {
            dropKey(k);
            return wrapped.empty() ? why : "can't write " + keyPath(p.uid);
        }
        logf("uid %u: storage key made", p.uid);
    }
    p.key = k;
    p.unlocked = true;
    logf("uid %u: unlocked", p.uid);
    return {};
}

std::string rekey(Person &p, const std::string &oldPw, const std::string &newPw) {
    std::string file, why;
    if (!readAll(keyPath(p.uid), file, 4096)) return "not set up yet";
    if (newPw.empty()) return "no new password";
    st::Master k{};
    if (!st::unwrap(file, p.uid, oldPw, k, why)) return why;
    const std::string wrapped = st::wrap(k, p.uid, newPw, why);
    st::wipe(k.data(), k.size());
    if (wrapped.empty()) return why;
    if (!writeAtomic(keyPath(p.uid), wrapped)) return "can't write the key";
    logf("uid %u: storage key re-wrapped for a new password", p.uid);
    return {};
}

// The app's mounted folder (opened, made the first time); -1 and why.
int openImage(Person &p, const std::string &id, std::string &why) {
    if (!p.unlocked || !p.key) {
        why = "locked: sign in with your password, or unlock";
        return -1;
    }
    auto have = p.open.find(id);
    if (have != p.open.end()) {
        const int fd = ::open(have->second.mount.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd >= 0) return fd;
        closeImage(p, id);  // gone underneath: open it again
    }
    const struct passwd *pw = ::getpwuid(p.uid);
    if (!pw) {
        why = "no such user";
        return -1;
    }
    if (!rootDir(cfg.run, false) || !rootDir(runDir(p.uid), false)) {
        why = "can't make " + runDir(p.uid);
        return -1;
    }
    const std::string img = imagePath(p.uid, id), dm = dmName(p.uid, id), mnt = runDir(p.uid) + "/" + id;
    std::string key = st::imageKeyHex(*p.key, id);
    struct Wiped { std::string &s; ~Wiped() { st::wipe(s); } } wiped{key};
    bool made = false;
    struct stat sb;
    if (::stat(img.c_str(), &sb) != 0) {
        struct statvfs vfs;
        if (::statvfs(userDir(p.uid).c_str(), &vfs) == 0 && uint64_t(vfs.f_bavail) * vfs.f_frsize < cfg.keepFree) {
            why = "not enough free disk space";
            return -1;
        }
        const int fd = ::open(img.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 || ::ftruncate(fd, off_t(cfg.imageBytes)) != 0) {
            why = std::string("can't make the image: ") + std::strerror(errno);
            if (fd >= 0) ::close(fd), ::unlink(img.c_str());
            return -1;
        }
        ::close(fd);
        const Ran f = run({"cryptsetup", "luksFormat", "--batch-mode", "--type", "luks2", "--cipher", "aes-xts-plain64",
                           "--key-size", "512", "--pbkdf", "pbkdf2", "--pbkdf-force-iterations", "1000",
                           "--luks2-metadata-size", "16k", "--luks2-keyslots-size", "1m", "--label", "stillwater:" + id,
                           "--key-file", "-", img},
                          key);
        if (f.status != 0) {
            why = "luksFormat: " + firstLine(f.out);
            ::unlink(img.c_str());
            return -1;
        }
        made = true;
    }
    // A direct-I/O loop device (no second copy of each page in the cache); losetup -d once
    // dm-crypt holds it makes it go away with the mapping.
    Ran l = run({"losetup", "--direct-io=on", "--show", "-f", img});
    if (l.status != 0) l = run({"losetup", "--show", "-f", img});
    const std::string loop = firstLine(l.out);
    if (l.status != 0 || loop.rfind("/dev/loop", 0) != 0) {
        why = "losetup: " + firstLine(l.out);
        return -1;
    }
    const Ran o = run({"cryptsetup", "open", "--type", "luks2", "--key-file", "-", "--allow-discards",
                       "--perf-no_read_workqueue", "--perf-no_write_workqueue", loop, dm},
                      key);
    run({"losetup", "-d", loop});
    if (o.status != 0) {
        why = "cryptsetup open: " + firstLine(o.out);
        return -1;
    }
    const std::string dev = "/dev/mapper/" + dm;
    auto undo = [&] { run({"cryptsetup", "close", dm}); };
    if (made) {
        const std::string owner = "root_owner=" + std::to_string(p.uid) + ":" + std::to_string(pw->pw_gid);
        const Ran m = run({"mkfs.ext4", "-q", "-F", "-m", "0", "-L", "swstore",
                           "-E", owner + ",lazy_itable_init=1,lazy_journal_init=1,nodiscard", dev});
        if (m.status != 0) {
            why = "mkfs.ext4: " + firstLine(m.out);
            undo();
            ::unlink(img.c_str());
            return -1;
        }
    }
    ::mkdir(mnt.c_str(), 0700);
    if (::mount(dev.c_str(), mnt.c_str(), "ext4", MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_NOATIME, "") != 0) {
        why = std::string("mount: ") + std::strerror(errno);
        undo();
        ::rmdir(mnt.c_str());
        return -1;
    }
    p.open[id] = {dm, mnt};
    logf("uid %u: %s %s", p.uid, id.c_str(), made ? "made and opened" : "opened");
    const int fd = ::open(mnt.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) why = std::strerror(errno);
    return fd;
}

std::vector<std::string> imagesOf(uint32_t uid) {
    std::vector<std::string> out;
    const std::string dir = userDir(uid);
    if (DIR *d = ::opendir(dir.c_str())) {
        while (dirent *e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n.size() > 4 && n.compare(n.size() - 4, 4, ".img") == 0 && validAppId(n.substr(0, n.size() - 4)))
                out.push_back(n.substr(0, n.size() - 4));
        }
        ::closedir(d);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---- who asks ----

struct Peer {
    uint32_t uid = UINT32_MAX, gid = UINT32_MAX;
    pid_t pid = 0;
};

enum class Role { None, App, Files, Interface, Settings, Agent };  // Interface: keys for saved values, its settings. The last two: settings only
constexpr const char *kRoles[] = {"", "app", "files", "interface", "settings", "agent"};  // as Role
const char *nameOf(Role r) { return kRoles[int(r)]; }
Role roleNamed(const std::string &n) {
    for (int i = 1; i < int(std::size(kRoles)); ++i)
        if (n == kRoles[i]) return Role(i);
    return Role::None;
}

// The process's start time (clock ticks since boot, /proc/<pid>/stat field 22): with its pid, the
// process itself. "" if it is gone. An exec keeps both.
std::string startOf(pid_t pid) {
    std::string st;
    if (!readAll("/proc/" + std::to_string(pid) + "/stat", st)) return {};
    const size_t e = st.rfind(')');  // the name before it may hold anything
    if (e == std::string::npos) return {};
    std::istringstream ss(st.substr(e + 1));
    std::string f;
    for (int i = 3; i <= 22; ++i)
        if (!(ss >> f)) return {};
    return f;
}

// This boot's secret, kept in the run folder (root only) so passes outlive a restart of the daemon.
bool passSecret(st::Master &out) {
    static st::Master secret{};
    static bool have = false;
    if (!have) {
        if (!rootDir(cfg.run, false)) return false;
        const std::string path = cfg.run + "/pass-key";
        std::string f;
        if (readAll(path, f) && f.size() == secret.size()) {
            std::memcpy(secret.data(), f.data(), secret.size());
        } else if (!st::randomMaster(secret) || !writeAtomic(path, std::string(reinterpret_cast<const char *>(secret.data()), secret.size()))) {
            return false;
        }
        st::wipe(f);
        have = true;
    }
    out = secret;
    return true;
}

std::string passFor(const Peer &peer, const std::string &role) {
    st::Master secret;
    const std::string start = startOf(peer.pid);
    if (start.empty() || !passSecret(secret)) return {};
    const std::string mac = st::imageKeyHex(secret, "/pass/" + role + "/" + std::to_string(peer.uid) + "/" + std::to_string(peer.pid) + "/" + start);
    st::wipe(secret.data(), secret.size());
    return mac.empty() ? "" : role + ":" + mac;
}

bool mayAskPass(const Peer &peer) {
    const struct group *g = ::getgrnam(cfg.passGroup.c_str());
    return g && g->gr_gid != 0 && peer.gid == g->gr_gid;
}

Role roleOf(const Peer &peer, const std::string &pass) {
    if (cfg.anyClient) return roleNamed(pass) == Role::None ? Role::Files : roleNamed(pass);  // tests: the role by name
    for (int i = 1; i < int(std::size(kRoles)); ++i) {
        const std::string want = passFor(peer, kRoles[i]);
        if (want.empty() || want.size() != pass.size()) continue;
        unsigned char diff = 0;
        for (size_t i = 0; i < want.size(); ++i) diff |= (unsigned char)(want[i] ^ pass[i]);
        if (!diff) return Role(i);
    }
    return Role::None;
}

// ---- whose package a space belongs to ----

constexpr const char *kFilesId = "dev.stillwater.files";  // Files' own space: no package's

std::string publisherPath(uint32_t uid, const std::string &id) { return userDir(uid) + "/" + id + ".publisher"; }
std::string classPath(uint32_t uid, const std::string &id) { return userDir(uid) + "/" + id + ".class"; }

bool validKey(const std::string &k) {
    return k == "system" || (k.size() == 64 && std::all_of(k.begin(), k.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
}

// "" when an app of class `cls` ("confined" or "connected") may access this space.
std::string classRefuses(uint32_t uid, const std::string &id, const std::string &cls) {
    if (id == kFilesId) return {};
    if (cls != "confined" && cls != "connected") return "bad plugin class";
    const std::string path = classPath(uid, id);
    std::string have;
    struct stat sb;
    if (::stat(path.c_str(), &sb) != 0) return errno == ENOENT ? "" : "can't read " + path;
    if (readAll(path, have) && have == cls) return {};
    return "this app changed class (" + have + " -> " + cls + "): continuing wipes its storage (sudo stillwater-storage reset-class " + id + ")";
}

// "" when an app signed with `key` ("" unsigned) may have the space.
std::string publisherRefuses(uint32_t uid, const std::string &id, const std::string &key) {
    if (id == kFilesId) return "that space is Files' own";
    if (!key.empty() && !validKey(key)) return "bad publisher key";
    const std::string path = publisherPath(uid, id);
    std::string have;
    struct stat sb;
    if (::stat(path.c_str(), &sb) != 0) return errno == ENOENT ? "" : "can't read " + path;
    if (readAll(path, have) && !key.empty() && have == key) return {};
    return key.empty() ? "this space belongs to the signed app of that name; this one isn't signed (sudo stillwater-storage forget-publisher " + id + ")"
                       : "this space belongs to another publisher's app of that name (sudo stillwater-storage forget-publisher " + id + ")";
}

bool sendReply(int fd, const std::string &line, int passFd = -1) {
    const std::string msg = line + "\n";
    iovec iov{const_cast<char *>(msg.data()), msg.size()};
    msghdr mh{};
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))];
    if (passFd >= 0) {
        mh.msg_control = ctrl;
        mh.msg_controllen = sizeof ctrl;
        cmsghdr *c = CMSG_FIRSTHDR(&mh);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &passFd, sizeof(int));
    }
    return ::sendmsg(fd, &mh, MSG_NOSIGNAL) == ssize_t(msg.size());
}

constexpr size_t kMaxRequest = 8192, kMaxSetting = st::settings::kMostText + 1024;

// Settings and the web agent, by the kernel's word: programs of the person's that nobody but root can look into.
std::string exeFor(uint32_t uid, const std::string &arg) {
    if (arg.empty() || arg.size() > 9 || arg.find_first_not_of("0123456789") != std::string::npos) return {};
    std::string status;
    if (!readAll("/proc/" + arg + "/status", status)) return {};
    const size_t at = status.find("\nUid:\t");
    if (at == std::string::npos || std::strtoul(status.c_str() + at + 6, nullptr, 10) != uid) return {};
    char exe[PATH_MAX];
    const ssize_t n = ::readlink(("/proc/" + arg + "/exe").c_str(), exe, sizeof exe);
    const std::string is(exe, n > 0 ? size_t(n) : 0);
    return is == STILLWATER_BINDIR "/stillwater-settings" || is == STILLWATER_BINDIR "/stillwater-web-agent" ? is : std::string();
}

// SET-...: what `role` may do with `name`.
void settingRequest(int fd, Person &p, Role role, const std::string &verb, const std::string &name, const std::string &text) {
    namespace ss = st::settings;
    const bool all = verb == "SET-LIST";
    const std::string one = all && !name.empty() && name.back() == '/' ? name + "x" : name;
    const unsigned may = ss::isName(one) ? ss::may(nameOf(role), one) : 0;
    const unsigned needs = verb == "SET-READ" ? ss::Read : verb == "SET-WRITE" ? ss::Write | ss::First : verb == "SET-ADD" ? ss::Add : verb == "SET-DROP" ? ss::Drop : ~0u;
    if (!(may & needs)) return sendReply(fd, "ERR not for this program"), void();
    if (!p.unlocked || !p.key) return sendReply(fd, "ERR locked: sign in with your password, or: stillwater-storage unlock"), void();
    const std::string dir = userDir(p.uid) + "/settings";
    if (!rootDir(dir, false)) return sendReply(fd, "ERR can't make " + dir), void();
    const ss::Store store(dir, p.uid, *p.key);
    std::string why;
    if (verb == "SET-READ") {
        if (!store.has(name)) return sendReply(fd, "NONE"), void();
        std::string out;
        if (why = store.read(name, out); why.empty()) {
            std::string said = "OK\n" + out;
            for (size_t off = 0; off < said.size();) {
                const ssize_t n = ::send(fd, said.data() + off, said.size() - off, MSG_NOSIGNAL);
                if (n <= 0) break;
                off += size_t(n);
            }
            st::wipe(said), st::wipe(out);
            return;
        }
    } else if (verb == "SET-LIST") {
        std::string out = "OK";
        for (const auto &[n, size] : store.list(name)) out += " " + n + "=" + std::to_string(size);
        return sendReply(fd, out), void();
    } else if (verb == "SET-WRITE") {
        why = !(may & ss::Write) && store.has(name) ? "it is there already" : store.write(name, text);
    } else if (verb == "SET-ADD") {
        why = store.add(name, text);
    } else {
        why = store.drop(name) ? "" : "there is none";
    }
    sendReply(fd, why.empty() ? "OK" : "ERR " + why);
}

void handleRequest(int fd, std::string &req) {
    Peer peer;
    ucred cred{};
    socklen_t len = sizeof cred;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) return;
    peer.uid = cred.uid, peer.gid = cred.gid, peer.pid = cred.pid;
    const bool setting = req.compare(0, 4, "SET-") == 0;
    if (req.size() > (setting ? kMaxSetting : kMaxRequest)) return sendReply(fd, "ERR too long"), void();
    std::vector<std::string> lines;
    for (size_t at = 0;;) {
        const size_t e = req.find('\n', at);
        lines.push_back(req.substr(at, e == std::string::npos ? std::string::npos : e - at));
        if (e == std::string::npos) break;
        at = e + 1;
        if (setting && lines.size() == 2) {  // the rest is its text, as it is
            lines.push_back(req.substr(at));
            break;
        }
    }
    st::wipe(req);
    struct WipeLines { std::vector<std::string> &l; ~WipeLines() { for (auto &s : l) st::wipe(s); } } wipeLines{lines};
    std::string verb = lines[0], arg;
    if (const size_t sp = verb.find(' '); sp != std::string::npos) arg = verb.substr(sp + 1), verb.resize(sp);
    const bool root = peer.uid == 0;
    auto line = [&](size_t i) -> const std::string & {
        static const std::string none;
        return i < lines.size() ? lines[i] : none;
    };
    // Root names the person; anyone else is the person.
    uint32_t uid = peer.uid;
    if (root && !arg.empty() && (verb == "SESSION-OPEN" || verb == "SESSION-CLOSE" || verb == "UNLOCK" || verb == "REKEY" || verb == "LOCK")) {
        char *end = nullptr;
        const unsigned long v = std::strtoul(arg.c_str(), &end, 10);
        if (!end || *end || v >= UINT32_MAX) return sendReply(fd, "ERR bad uid"), void();
        uid = uint32_t(v);
    }
    Person &p = people[uid];
    p.uid = uid;

    if (verb == "SESSION-OPEN" || verb == "SESSION-CLOSE") {
        if (!root) return sendReply(fd, "ERR not allowed"), void();
        if (verb == "SESSION-CLOSE") {
            p.sessions = std::max(0, p.sessions - 1);
            if (p.sessions == 0) lock(p);
            return sendReply(fd, "OK"), void();
        }
        ++p.sessions;
        if (line(1).empty()) return sendReply(fd, "OK counted"), void();
        // Reached only after the person authenticated (PAM opens a session after auth): a first
        // one makes the key.
        const std::string why = unlock(p, line(1), true);
        return sendReply(fd, why.empty() ? "OK" : "ERR " + why), void();
    }
    if (verb == "UNLOCK") {
        const std::string why = unlock(p, line(1), false);
        return sendReply(fd, why.empty() ? "OK" : "ERR " + why), void();
    }
    if (verb == "REKEY") {
        const std::string why = rekey(p, line(1), line(2));
        return sendReply(fd, why.empty() ? "OK" : "ERR " + why), void();
    }
    if (verb == "LOCK") {
        lock(p);
        return sendReply(fd, "OK"), void();
    }
    if (verb == "STATUS") {
        std::string file;
        const char *s = p.unlocked ? "unlocked" : readAll(keyPath(uid), file, 4096) ? "locked" : "unset";
        return sendReply(fd, std::string("OK ") + s + " " + std::to_string(p.open.size())), void();
    }
    if (verb == "PASS") {
        if (!mayAskPass(peer)) return sendReply(fd, "ERR not allowed"), void();
        if (roleNamed(arg) == Role::None) return sendReply(fd, "ERR bad role"), void();
        const std::string pass = passFor(peer, arg);
        return sendReply(fd, pass.empty() ? "ERR can't make a pass" : "OK " + pass), void();
    }
    if (verb == "CHECK-PASS") {
        const struct passwd *broker = ::getpwnam("stillwater-net");
        if (!root && !cfg.anyClient && !(broker && broker->pw_uid == peer.uid)) return sendReply(fd, "ERR not allowed"), void();
        unsigned long who = 0, pid = 0;
        if (std::sscanf(arg.c_str(), "%lu %lu", &who, &pid) != 2 || who >= UINT32_MAX || !pid || pid > INT_MAX) return sendReply(fd, "ERR bad request"), void();
        Peer asked;
        asked.uid = uint32_t(who), asked.pid = pid_t(pid);
        const Role role = roleOf(asked, line(1));
        return sendReply(fd, role == Role::None ? "ERR no" : std::string("OK ") + nameOf(role)), void();
    }
    if (verb == "FORGET-PUBLISHER" || verb == "RESET-CLASS") {
        if (!root) return sendReply(fd, "ERR not allowed"), void();
        const size_t sp = arg.find(' ');
        const std::string id = sp == std::string::npos ? "" : arg.substr(sp + 1);
        char *end = nullptr;
        const unsigned long who = std::strtoul(arg.c_str(), &end, 10);
        if (!validAppId(id) || end != arg.c_str() + sp || who >= UINT32_MAX) return sendReply(fd, "ERR bad uid or app id"), void();
        if (verb == "RESET-CLASS") {
            Person &target = people[uint32_t(who)];
            target.uid = uint32_t(who);
            closeImage(target, id);
            const bool imgGone = ::unlink(imagePath(uint32_t(who), id).c_str()) == 0 || errno == ENOENT;
            const bool clsGone = ::unlink(classPath(uint32_t(who), id).c_str()) == 0 || errno == ENOENT;
            if (!imgGone || !clsGone) return sendReply(fd, "ERR can't wipe storage or class pin"), void();
            logf("uid %lu: %s: image wiped and class pin reset", who, id.c_str());
            return sendReply(fd, "OK"), void();
        }
        const bool gone = ::unlink(publisherPath(uint32_t(who), id).c_str()) == 0;
        if (gone) logf("uid %lu: %s: publisher forgotten", who, id.c_str());
        return sendReply(fd, gone ? "OK" : "ERR no publisher is kept for it"), void();
    }
    if (verb == "EXE") {
        const std::string exe = exeFor(uid, arg);
        return sendReply(fd, exe.empty() ? "ERR no" : "OK " + exe), void();
    }
    if (verb == "SET-READ" || verb == "SET-WRITE" || verb == "SET-ADD" || verb == "SET-DROP" || verb == "SET-LIST")
        return settingRequest(fd, p, roleOf(peer, line(1)), verb, arg, line(2));
    if (verb == "OPEN" || verb == "LIST" || verb == "CLOSE" || verb == "KV-KEY") {
        const Role role = roleOf(peer, line(1));
        if (role == Role::None) return sendReply(fd, "ERR only the system's own apps may open app storage (if this is one, start it again)"), void();
        if (role == Role::Settings || role == Role::Agent) return sendReply(fd, "ERR it has settings only"), void();
        // The interface runs plugins' shell parts, which save values but have no files.
        if (role == Role::Interface && verb != "KV-KEY") return sendReply(fd, "ERR the interface has no app's files"), void();
        const bool plugin = role == Role::App || role == Role::Interface;  // asks for a package: whose it is counts
        if (verb == "LIST") {
            std::string out = "OK";
            for (const auto &id : imagesOf(uid)) out += " " + id;
            return sendReply(fd, out), void();
        }
        if (!validAppId(arg)) return sendReply(fd, "ERR bad app id"), void();
        const std::string &key = line(2);
        if (plugin)
            if (const std::string no = publisherRefuses(uid, arg, key); !no.empty()) return sendReply(fd, "ERR " + no), void();
        if (verb == "KV-KEY") {
            const std::string &cls = line(3);
            if (cls != "confined" && cls != "connected") return sendReply(fd, "ERR bad plugin class"), void();
            if (plugin)
                if (const std::string no = classRefuses(uid, arg, cls); !no.empty()) return sendReply(fd, "ERR " + no), void();
            if (!p.unlocked || !p.key) return sendReply(fd, "ERR locked: sign in with your password, or unlock"), void();
            st::Master kv{};
            if (!st::kvKey(*p.key, cls, arg, kv)) return sendReply(fd, "ERR can't derive KV key"), void();
            // From the first key on, as from the first OPEN, the id is this publisher's and of this class.
            if (plugin && !key.empty() && !writeAtomic(publisherPath(uid, arg), key)) {
                st::wipe(kv.data(), kv.size());
                return sendReply(fd, "ERR can't keep its publisher"), void();
            }
            if (plugin && ::access(classPath(uid, arg).c_str(), F_OK) != 0 && !writeAtomic(classPath(uid, arg), cls)) {
                st::wipe(kv.data(), kv.size());
                return sendReply(fd, "ERR can't keep its class"), void();
            }
            static const char *hex = "0123456789abcdef";
            std::string out = "OK ";
            out.reserve(3 + 64);
            for (uint8_t b : kv) out.push_back(hex[b >> 4]), out.push_back(hex[b & 15]);
            st::wipe(kv.data(), kv.size());
            const bool sent = sendReply(fd, out);
            st::wipe(out);
            (void)sent;
            return;
        }
        if (verb == "CLOSE") {
            closeImage(p, arg);
            return sendReply(fd, "OK"), void();
        }
        if (role == Role::App)
            if (const std::string no = classRefuses(uid, arg, "connected"); !no.empty()) return sendReply(fd, "ERR " + no), void();
        std::string why;
        const int dir = openImage(p, arg, why);
        if (dir < 0) return sendReply(fd, "ERR " + why), void();
        if (role == Role::App && !key.empty() && !writeAtomic(publisherPath(uid, arg), key)) {
            ::close(dir);
            return sendReply(fd, "ERR can't keep its publisher"), void();
        }
        if (role == Role::App && ::access(classPath(uid, arg).c_str(), F_OK) != 0 && !writeAtomic(classPath(uid, arg), "connected")) {
            ::close(dir);
            return sendReply(fd, "ERR can't keep its class"), void();
        }
        sendReply(fd, "OK", dir);
        ::close(dir);
        return;
    }
    sendReply(fd, "ERR unknown request");
}

// Left from a crash or a restart (the keys are gone with the old process): unmount and close.
void cleanLeftovers() {
    std::ifstream mi("/proc/self/mountinfo");
    std::vector<std::string> mounts;
    for (std::string l; std::getline(mi, l);) {
        std::istringstream ss(l);
        std::string a, b, c, d, mp;
        ss >> a >> b >> c >> d >> mp;
        if (mp.rfind(cfg.run + "/", 0) == 0) mounts.push_back(mp);
    }
    for (auto it = mounts.rbegin(); it != mounts.rend(); ++it) ::umount2(it->c_str(), MNT_DETACH);
    if (DIR *d = ::opendir("/dev/mapper")) {
        while (dirent *e = ::readdir(d))
            if (std::strncmp(e->d_name, "swstore-", 8) == 0) run({"cryptsetup", "close", "--deferred", e->d_name});
        ::closedir(d);
    }
}

volatile sig_atomic_t stopping = 0;
void onSignal(int) { stopping = 1; }

int listenSocket() {
    const char *pidStr = std::getenv("LISTEN_PID"), *fdsStr = std::getenv("LISTEN_FDS");
    if (pidStr && fdsStr && std::atoi(pidStr) == ::getpid() && std::atoi(fdsStr) >= 1) return 3;  // systemd's
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (fd < 0 || cfg.socket.size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, cfg.socket.c_str(), cfg.socket.size() + 1);
    ::unlink(cfg.socket.c_str());
    if (::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || ::listen(fd, 16) != 0) return -1;
    ::chmod(cfg.socket.c_str(), 0666);
    return fd;
}

void readConfig(const std::string &path) {
    std::ifstream f(path);
    for (std::string l; std::getline(f, l);) {
        std::istringstream ss(l);
        std::string k, v;
        ss >> k >> v;
        if (k == "image-gib" && !v.empty()) cfg.imageBytes = std::max(1ul, std::strtoul(v.c_str(), nullptr, 10)) << 30;
    }
}

}  // namespace

int main(int argc, char **argv) {
    readConfig("/etc/stillwater/storage.conf");
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--state") cfg.state = next();
        else if (a == "--run") cfg.run = next();
        else if (a == "--socket") cfg.socket = next();
        else if (a == "--image-mib") cfg.imageBytes = std::strtoull(next().c_str(), nullptr, 10) << 20;
        else if (a == "--pass-group") cfg.passGroup = next();
        else if (a == "--any-client") cfg.anyClient = true;
        else {
            std::fprintf(stderr, "usage: stillwater-storaged [--state DIR] [--run DIR] [--socket PATH] [--image-mib N] [--pass-group NAME] [--any-client]\n");
            return 2;
        }
    }
    if (::geteuid() != 0) {
        logf("must run as root");
        return 1;
    }
    ::umask(077);
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    ::sigaction(SIGTERM, &sa, nullptr);
    ::sigaction(SIGINT, &sa, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    cleanLeftovers();
    const int lfd = listenSocket();
    if (lfd < 0) {
        logf("can't listen on %s", cfg.socket.c_str());
        return 1;
    }
    logf("ready");
    serve::Limits limits;
    limits.maxBytes = kMaxSetting;
    limits.untilEof = true;
    serve::loop(lfd, stopping, limits, [](uid_t) { return true; }, handleRequest, [] {});
    for (auto &[uid, p] : people) lock(p);  // shutdown: everything trimmed, unmounted, closed
    logf("stopped");
    return 0;
}
