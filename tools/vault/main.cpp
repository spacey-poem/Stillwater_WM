// myshell-vault: an encrypted vault in a folder (in Google Drive, on a network drive, or any
// folder), unlocked as a folder of its own. A Qt-free port of the MyShell repo's
// files/vault/main.cpp: the same format (format.hpp), the same command line, the same answers, so
// a vault the Qt version made opens here and the other way round.
//
//   echo password | myshell-vault --source <folder> --mountpoint <dir>
//       [--create] [--thumbnails] [--idle-lock <minutes>] [--state-dir <dir>] [--name <shown name>]
//   echo password | myshell-vault --check --source <folder>      (reads only: is it all there and readable?)
//   myshell-vault --info --source <folder>                        (the header's cost, no password)
//
// This serves the vault's decrypted view as a FUSE filesystem at --mountpoint, so Files, its
// viewer, copy/paste, drag and drop, the file picker and every other app see an ordinary folder.
// Files are decrypted as they're read (AES-CTR, so from any offset: a video seeks without fetching
// what it skips) and encrypted as they're written; the source only ever gets ciphertext.
//
// Prints one line once the vault is unlocked and mounted, "ok", or "error <code>: <message>" (codes:
// password, missing, exists, old, damaged, mount, io), and then runs on in the background, so the
// vault outlives the Files window that opened it. Locking is unmounting (fusermount3 -u); it also
// locks itself after --idle-lock minutes without use.
//
// A network drive is what it's made for: the index lives on this computer (--state-dir) and is
// saved there first; the source's copy is a replica brought up to date afterwards, and again
// whenever that failed (an unreachable server only delays it). The files' encrypted copies go out
// as they're written; what is still on its way is followed until it's there:
//   - in Google Drive (myshell-drive), by the file's user.myshell.drive.pending attribute (bytes
//     still to send);
//   - elsewhere, by an fsync of each new file (on NFS, SMB, sshfs, a USB disk: the bytes are on
//     the server or the disk once that returns).
// While anything is on its way, a tray icon says so (a ring filling up; its menu: Open, Lock),
// $XDG_RUNTIME_DIR/myshell/suspend-hold-vault-* keeps the machine from suspending, and
// <state-dir>/status.json has the numbers (Files' progress bars). Locked with uploads still going,
// it stays (no mount, the files' key gone) until they're done.
//
// Thumbnails are made here, as files are written in (--thumbnails), by myshell-thumbnailer reading
// the new file's bytes from us. Files reads them as
//   <mountpoint>/.myshell-thumbnails/<path>    the poster (WebP)
//   <mountpoint>/.myshell-storyboards/<path>   the storyboard sprite (WebP)
// and, as extended attributes of the file itself:
//   user.myshell.thumb.hash    the ThumbHash bytes
//   user.myshell.thumb.story   the storyboard's layout (Story::layoutString)
//   user.myshell.thumb.src     "kind,width,height,durationMs,pages"
//   user.myshell.thumb         all of the above as one record (CBOR, no image bytes) plus
//                              "poster"/"story": true when those can be read
//
// Control, as extended attributes (setfattr -n ... -v ...):
//   user.myshell.vault.thumbnails = make   on a file or folder: make the missing thumbnails under it
//   user.myshell.vault.settings = thumbnails=0|1;idle=<minutes>   on /
//   user.myshell.vault.check = 1            on /: check the files against the source now
//   user.myshell.vault.password = <old>\0<new>   on /: a new password

#define FUSE_USE_VERSION 312
#include <fuse3/fuse.h>

#include "crypto.hpp"
#include "format.hpp"
#include "fusetrace.hpp"
#include "thumbnailer.hpp"
#include "tray.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <condition_variable>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

extern char **environ;

using namespace vault;
using namespace vault::format;

namespace {

const std::string kThumbDir = "/.myshell-thumbnails";
const std::string kStoryDir = "/.myshell-storyboards";
constexpr int64_t kSaveDelayMs = 1500;
constexpr int64_t kRemotePollMs = 30 * 1000;
constexpr int kThumbWorkers = 2;
constexpr int64_t kPosterPackCap = 4 << 20;
constexpr int64_t kStoryPackCap = 8 << 20;
// A batch of new thumbnails becomes a pack once it's this big, or once no new one has come for this long.
constexpr int64_t kBatchQuietMs = 8000;
constexpr int64_t kGarbageAgeMs = 30LL * 24 * 3600 * 1000;
// Uploads waiting, and not a byte of any of them gone for this long: said to be failing.
constexpr int64_t kUploadStuckMs = 5LL * 60 * 1000;
constexpr int64_t kGcEveryMs = 6LL * 3600 * 1000;
// Locked with uploads still going: how long it waits for them, at most.
constexpr int64_t kLingerMaxMs = 12LL * 3600 * 1000;
const char kPendingAttr[] = "user.myshell.drive.pending";

int64_t now() { return nowMs(); }

void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void logf(const char *fmt, ...) {
    char when[32];
    const time_t t = time(nullptr);
    tm tmv{};
    localtime_r(&t, &tmv);
    strftime(when, sizeof when, "%H:%M:%S", &tmv);
    std::fprintf(stderr, "%s myshell-vault: ", when);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

// What the source folder sits on: how uploads are followed, and what messages call it.
enum class Place { Local, Network, Drive };

struct Options {
    std::string source, mountpoint, stateDir, name = "Vault";
    bool create = false, thumbnails = false, check = false, info = false;
    int idleLock = 0;
};

enum class Kind { File, Poster, Story };

struct Handle {
    int fd = -1;
    std::string physicalName;  // the file's (or, for a thumbnail, its owner's)
    Kind kind = Kind::File;
    std::string data;  // a thumbnail's bytes, decrypted at open
    bool wrote = false;
};

// A thumbnail made, waiting for its batch to become a pack.
struct Made {
    std::string physicalName;
    thumb::Record record;
};

using Meta = std::pair<int64_t, int64_t>;  // (mtime ms, size); (-1, -1): not there

// Something written to the source, not yet known to be there (on the server, uploaded).
struct Outgoing {
    int64_t size = 0;
    int64_t pending = 0;  // bytes still to go, as last seen
    int64_t since = 0;
    int fails = 0;
};

// Everything the filesystem callbacks share. `lock` guards the index and the bookkeeping beside
// it; I/O on the source happens outside it (a read may be a network round trip).
struct Vault {
    Options opt;
    Place place = Place::Local;
    Keys keys;
    std::string header;          // vault.enc's header, as saved
    bool headerChanged = false;  // a new password here, not at the source yet
    std::mutex lock;
    Index index;
    Master master;  // as last saved or merged: page names, generation
    std::map<std::string, PackInfo> packs;                      // every pack known
    std::unordered_map<std::string, std::string> pageByHash;    // a page's plain SHA-256 -> its name
    std::set<std::string> unpushedPages;                        // written here, not yet to the source
    bool dirty = false;
    int64_t changedAt = 0;
    // The index lives on this computer (stateDir) and is saved there first; the source's copy is a
    // replica, brought up to date afterwards and again whenever that failed.
    bool pushPending = false;
    int64_t nextPush = 0;
    int pushFails = 0;
    Meta lastMeta{-1, -1};  // vault.enc's (mtime, size) as last read or written
    std::unordered_map<std::string, int> writers;      // physical name -> handles open for writing
    std::unordered_map<std::string, int64_t> lastWrite;  // physical name -> ms
    std::unordered_map<std::string, std::shared_ptr<std::mutex>> fileLocks;
    std::unordered_set<std::string> buckets;  // f/<ab> folders known to exist
    std::atomic<int64_t> activity{0};
    std::atomic<int64_t> lastWriteAny{0};
    std::atomic<int> openHandles{0};
    std::atomic<bool> stopping{false};
    std::atomic<bool> mounted{false};
    std::atomic<bool> thumbnails{false};
    std::atomic<int> idleLock{0};

    std::mutex checkMutex;
    std::condition_variable checkWake;
    bool checkNow = false;

    std::mutex wakeMutex;
    std::condition_variable wake;

    std::mutex thumbMutex;
    std::condition_variable thumbWake;
    std::deque<std::string> thumbQueue;
    std::unordered_set<std::string> thumbQueued;
    std::unordered_set<std::string> thumbRetry;
    int thumbBusy = 0;
    std::vector<Made> batch;
    int64_t batchBytes = 0;
    int64_t lastMade = 0;

    // Uploads on their way (object path -> what's left), and this round's totals.
    std::mutex upMutex;
    std::map<std::string, Outgoing> outgoing;
    int64_t roundTotal = 0, roundDone = 0;
    bool syncFailing = false;
    int64_t uploadMovedAt = 0;  // when any upload last got further

    std::string object(const std::string &name) const { return opt.source + '/' + objectPath(name); }
    std::string masterPath() const { return opt.source + '/' + kMasterName; }
    std::string localMaster() const { return opt.stateDir + "/vault.enc"; }
    std::string localPage(const std::string &name) const { return opt.stateDir + "/pages/" + name; }
};

Vault *g = nullptr;

void touchActivity() { g->activity = now(); }

// Called with lock held after any change to the index.
void markDirty() {
    g->dirty = true;
    g->changedAt = now();
    g->wake.notify_all();
}

// ── Files ──

Meta statOf(const std::string &path) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return {-1, -1};
    return {int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000, int64_t(st.st_size)};
}

bool exists(const std::string &path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

bool isDirectory(const std::string &path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string readAll(const std::string &path, bool *ok = nullptr) {
    if (ok) *ok = false;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string out;
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            const int e = errno;
            ::close(fd);
            errno = e;
            return {};
        }
        if (n == 0) break;
        out.append(buf, size_t(n));
    }
    ::close(fd);
    if (ok) *ok = true;
    return out;
}

bool writeFileAt(int fd, const char *data, size_t length, off_t offset) {
    while (length > 0) {
        const ssize_t n = ::pwrite(fd, data, length, offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        data += n;
        length -= size_t(n);
        offset += n;
    }
    return true;
}

int64_t readFileAt(int fd, char *data, int64_t length, int64_t offset) {
    int64_t done = 0;
    while (done < length) {
        const ssize_t n = ::pread(fd, data + done, size_t(length - done), off_t(offset + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) break;
        done += n;
    }
    return done;
}

bool writeWhole(const std::string &path, const std::string &bytes) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = writeFileAt(fd, bytes.data(), bytes.size(), 0);
    const int e = errno;
    ok = (::close(fd) == 0) && ok;
    if (!ok) errno = e ? e : EIO;
    return ok;
}

bool mkpath(const std::string &path) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    while (i <= path.size()) {
        const size_t slash = path.find('/', i);
        cur = path.substr(0, slash == std::string::npos ? path.size() : slash);
        if (!cur.empty() && ::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return isDirectory(path);
}

std::string dirOf(const std::string &path) {
    const size_t s = path.rfind('/');
    return s == std::string::npos ? "." : s == 0 ? "/" : path.substr(0, s);
}

// Written whole or not at all (a temporary renamed over), synced: this computer's copy is the save.
bool saveLocal(const std::string &path, const std::string &bytes) {
    mkpath(dirOf(path));
    const std::string tmp = path + ".saving";
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = writeFileAt(fd, bytes.data(), bytes.size(), 0) && ::fsync(fd) == 0;
    ok = (::close(fd) == 0) && ok;
    ok = ok && ::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) ::unlink(tmp.c_str());
    return ok;
}

struct DirItem {
    std::string name;
    int64_t size = 0, mtime = 0;
    bool dir = false;
};

std::vector<DirItem> listDir(const std::string &dir, const std::string &prefix = {}) {
    std::vector<DirItem> out;
    DIR *d = ::opendir(dir.c_str());
    if (!d) return out;
    while (dirent *de = ::readdir(d)) {
        const std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        if (!prefix.empty() && name.compare(0, prefix.size(), prefix) != 0) continue;
        struct stat st;
        if (::fstatat(::dirfd(d), de->d_name, &st, 0) != 0) continue;
        out.push_back({name, int64_t(st.st_size), int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000,
                       S_ISDIR(st.st_mode)});
    }
    ::closedir(d);
    return out;
}

std::string jsonStr(const std::string &s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        case '\r': out += "\\r"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                out += b;
            } else {
                out += char(c);
            }
        }
    }
    return out + '"';
}

// Runs a program and waits; its exit status (-1: it couldn't be run). Output goes nowhere.
int runWait(const std::vector<std::string> &argv) {
    std::vector<char *> args;
    for (const std::string &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    const int r = posix_spawnp(&pid, args[0], &fa, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (r != 0) return -1;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Starts a program and leaves it (reaped by a thread of its own).
void runDetached(const std::vector<std::string> &argv) {
    std::thread([argv] { runWait(argv); }).detach();
}

std::string selfDir() {
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return {};
    return dirOf(std::string(buf, size_t(n)));
}

std::string findProgram(const std::string &name) {
    const std::string beside = selfDir() + '/' + name;
    if (::access(beside.c_str(), X_OK) == 0) return beside;
    const char *path = std::getenv("PATH");
    std::string p = path ? path : "/usr/local/bin:/usr/bin";
    for (size_t i = 0; i <= p.size();) {
        const size_t c = p.find(':', i);
        const std::string dir = p.substr(i, c == std::string::npos ? std::string::npos : c - i);
        if (!dir.empty() && ::access((dir + '/' + name).c_str(), X_OK) == 0) return dir + '/' + name;
        if (c == std::string::npos) break;
        i = c + 1;
    }
    return {};
}

// mountinfo's "\040" escapes
std::string unescapeMount(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size()) {
            const std::string oct = s.substr(i + 1, 3);
            if (oct.size() == 3 && std::all_of(oct.begin(), oct.end(), [](char c) { return c >= '0' && c <= '7'; })) {
                out += char(std::stoi(oct, nullptr, 8));
                i += 3;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// The file system type the folder is on ("" if unknown): the longest mount point it's under.
std::string fsTypeOf(const std::string &path) {
    char real[PATH_MAX];
    std::string p = path;
    // A folder not made yet: its nearest existing parent.
    while (!p.empty() && !::realpath(p.c_str(), real)) p = p == "/" ? "" : dirOf(p);
    if (p.empty()) return {};
    const std::string r = real;
    const std::string info = readAll("/proc/self/mountinfo");
    std::string best, bestType;
    size_t at = 0;
    while (at < info.size()) {
        size_t end = info.find('\n', at);
        if (end == std::string::npos) end = info.size();
        const std::string line = info.substr(at, end - at);
        at = end + 1;
        // id parent major:minor root mountpoint options [optional...] - type source superopts
        std::vector<std::string> f;
        size_t s = 0;
        while (s < line.size()) {
            size_t e = line.find(' ', s);
            if (e == std::string::npos) e = line.size();
            f.push_back(line.substr(s, e - s));
            s = e + 1;
        }
        if (f.size() < 5) continue;
        const std::string mp = unescapeMount(f[4]);
        const auto dash = std::find(f.begin() + 5, f.end(), "-");
        if (dash == f.end() || dash + 1 == f.end()) continue;
        const bool under = r == mp || mp == "/" || (r.size() > mp.size() && r.compare(0, mp.size(), mp) == 0 && r[mp.size()] == '/');
        if (under && mp.size() >= best.size()) {
            best = mp;
            bestType = *(dash + 1);
        }
    }
    return bestType;
}

Place placeOf(const std::string &source) {
    // Tests: a folder taken for Google Drive (uploads followed by the attribute) or a network drive.
    if (const char *p = std::getenv("MYSHELL_VAULT_PLACE")) {
        if (!std::strcmp(p, "drive")) return Place::Drive;
        if (!std::strcmp(p, "network")) return Place::Network;
        if (!std::strcmp(p, "local")) return Place::Local;
    }
    const std::string t = fsTypeOf(source);
    if (t == "fuse.myshell-drive") return Place::Drive;
    static const char *network[] = {"nfs", "nfs4", "cifs", "smb3", "smbfs", "9p", "ceph", "glusterfs", "afs",
                                    "fuse.sshfs", "fuse.rclone", "fuse.gvfsd-fuse", "fuse.davfs", "davfs",
                                    "fuse.s3fs", "fuse.gcsfuse", "fuse.onedriver"};
    for (const char *n : network)
        if (t == n) return Place::Network;
    if (t.rfind("fuse.", 0) == 0 && t != "fuse.myshell-vault") return Place::Network;  // most FUSE mounts are remote
    return Place::Local;
}

// What messages call the source.
const char *where() {
    switch (g ? g->place : Place::Local) {
    case Place::Drive: return "Google Drive";
    case Place::Network: return "the network drive";
    default: return "the vault's folder";
    }
}

// Encrypted zeros over [from, to): what a gap in a CTR file must hold so it decrypts to zeros, not
// to whatever the keystream is.
bool fillZeros(int fd, const std::string &iv, int64_t from, int64_t to) {
    std::string chunk;
    for (int64_t at = from; at < to;) {
        const int64_t n = std::min<int64_t>(to - at, 1 << 20);
        chunk.assign(size_t(n), '\0');
        ctrXor(g->keys.files, iv, uint64_t(at), chunk.data(), size_t(n));
        if (!writeFileAt(fd, chunk.data(), size_t(n), at)) return false;
        at += n;
    }
    return true;
}

std::string sha256(const std::string &b) { return crypto::sha256(b); }

// ── Uploads: what's on its way to the source ──

void noteOutgoing(const std::string &objectAbsPath, int64_t size) {
    std::lock_guard l(g->upMutex);
    Outgoing &o = g->outgoing[objectAbsPath];
    // Written again before the last went out: the new size is what's to go.
    if (o.since) g->roundTotal -= o.size;
    o.size = std::max<int64_t>(size, 1);
    o.pending = o.size;
    o.since = now();
    o.fails = 0;
    g->roundTotal += o.size;
}

void forgetOutgoing(const std::string &objectAbsPath) {
    std::lock_guard l(g->upMutex);
    const auto it = g->outgoing.find(objectAbsPath);
    if (it == g->outgoing.end()) return;
    g->roundTotal -= it->second.size;
    g->outgoing.erase(it);
}

// Bytes still to send of one file in Google Drive; 0 once it's there (or when the drive doesn't say).
int64_t drivePending(const std::string &path, bool *gone) {
    char buf[32];
    const ssize_t n = ::getxattr(path.c_str(), kPendingAttr, buf, sizeof buf - 1);
    if (n < 0) {
        if (errno == ENOENT) *gone = true;
        return 0;
    }
    buf[n] = 0;
    return std::max<long long>(0, std::atoll(buf));
}

// One pass over what's on its way: Drive is asked, anything else is synced (one file at a time:
// an fsync on a network share is the upload).
void followUploads() {
    std::vector<std::pair<std::string, Outgoing>> items;
    {
        std::lock_guard l(g->upMutex);
        items.assign(g->outgoing.begin(), g->outgoing.end());
    }
    if (items.empty()) return;
    bool failing = false, moved = false;
    for (auto &[path, o] : items) {
        int64_t pending = 0;
        bool done = false;
        if (g->place == Place::Drive) {
            bool gone = false;
            pending = drivePending(path, &gone);
            done = pending == 0;
        } else {
            const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) {
                done = errno == ENOENT;  // removed meanwhile
                failing = !done;
                pending = o.size;
            } else {
                done = ::fsync(fd) == 0 || errno == EINVAL || errno == EROFS;
                if (!done) failing = true;
                ::close(fd);
                pending = done ? 0 : o.size;
            }
        }
        std::lock_guard l(g->upMutex);
        const auto it = g->outgoing.find(path);
        if (it == g->outgoing.end() || it->second.since != o.since) continue;  // written again meanwhile
        if (done || pending < it->second.pending) moved = true;
        if (done) {
            g->roundDone += it->second.size;
            g->outgoing.erase(it);
        } else {
            it->second.pending = std::min(pending, it->second.size);
            if (g->place != Place::Drive) ++it->second.fails;
        }
    }
    std::lock_guard l(g->upMutex);
    // The drive uploads on its own and says only what's left: one that has stopped getting anywhere
    // looks just like one at work, so time tells them apart.
    if (g->place == Place::Drive) {
        int64_t newest = 0;
        for (const auto &[path, o] : g->outgoing) newest = std::max(newest, o.since);
        if (moved) g->uploadMovedAt = now();
        failing = !g->outgoing.empty() && now() - std::max(newest, g->uploadMovedAt) > kUploadStuckMs;
        if (failing && !g->syncFailing)
            logf("%zu uploads haven't moved for %d minutes (the first: %s)", g->outgoing.size(),
                 int(kUploadStuckMs / 60000), g->outgoing.begin()->first.c_str());
    }
    g->syncFailing = failing;
    if (g->outgoing.empty()) g->roundTotal = g->roundDone = 0;
}

// ── Pages: this computer's copies first, the source's otherwise ──

// The pages' plain bytes by name (all of them, or *missing says which couldn't be had). Several at
// once from the source; each one fetched is kept here (they never change). No lock held.
std::unordered_map<std::string, std::string> loadPages(const std::vector<std::string> &names,
                                                       std::vector<std::string> *missing) {
    std::unordered_map<std::string, std::string> out;
    std::mutex m;
    std::atomic<size_t> next{0};
    auto work = [&] {
        for (size_t i; (i = next++) < names.size();) {
            const std::string &name = names[i];
            bool ok = false;
            std::string sealed = g->opt.stateDir.empty() ? std::string() : readAll(g->localPage(name), &ok);
            std::string plain = ok ? openPage(name, sealed, g->keys) : std::string();
            if (plain.empty()) {
                sealed = readAll(g->object(name), &ok);
                plain = ok ? openPage(name, sealed, g->keys) : std::string();
                if (!plain.empty() && !g->opt.stateDir.empty()) saveLocal(g->localPage(name), sealed);
            }
            std::lock_guard l(m);
            if (plain.empty()) missing->push_back(name);
            else out[name] = std::move(plain);
        }
    };
    std::vector<std::thread> threads;
    for (size_t t = 0; t < std::min<size_t>(8, names.size()); ++t) threads.emplace_back(work);
    for (std::thread &t : threads) t.join();
    return out;
}

std::vector<std::string> pageNamesOf(const Master &m) {
    std::vector<std::string> names;
    for (const auto &[id, pages] : m.folders) names.insert(names.end(), pages.begin(), pages.end());
    return names;
}

// An index from a master and its pages; false (and *why) if a page is missing or damaged.
bool indexFrom(const Master &m, Index *index, std::unordered_map<std::string, std::string> *byHash, std::string *why) {
    std::vector<std::string> missing;
    const auto names = pageNamesOf(m);
    const auto plain = loadPages(names, &missing);
    if (!missing.empty()) {
        if (why)
            *why = std::to_string(missing.size()) + " of the index's " + std::to_string(names.size()) +
                   " pages can't be read (" + missing.front() + ")";
        return false;
    }
    std::unordered_map<std::string, std::vector<std::string>> byFolder;
    for (const auto &[folder, pages] : m.folders)
        for (const std::string &name : pages) {
            const std::string &p = plain.at(name);
            byFolder[folder].push_back(p);
            if (byHash) (*byHash)[sha256(p)] = name;
        }
    if (!index->fromPages(m.rootId, m.rootMtime, byFolder)) {
        if (why) *why = "its pages don't make a whole index";
        return false;
    }
    return true;
}

// ── Saving ──

// The source's vault.enc as it is now, and what it says, when it differs from `known`. No lock
// held: a stat and reads at the source.
struct Remote {
    Meta meta{-1, -1};
    bool read = false;  // there was something new to read
    bool ok = false;    // and it opened
    std::string bytes;
    Master master;
    Index index;
    std::unordered_map<std::string, std::string> byHash;
};

Remote fetchRemote(const Meta &known) {
    Remote r;
    r.meta = statOf(g->masterPath());
    if (r.meta == known || r.meta.first < 0) return r;
    r.bytes = readAll(g->masterPath(), &r.read);
    if (!r.read) return r;
    std::string why;
    r.ok = openMaster(r.bytes, g->keys, &r.master) && indexFrom(r.master, &r.index, &r.byHash, &why);
    if (!r.ok) logf("%s's vault.enc changed but can't be read%s%s", where(), why.empty() ? "" : ": ", why.c_str());
    return r;
}

// Whether the index, saved as it is, would be exactly m (same pages). Lock held.
bool matchesLocked(const Master &m) {
    const auto pages = g->index.toPages();
    if (pages.size() != m.folders.size()) return false;
    for (const auto &[folder, list] : pages) {
        const auto it = m.folders.find(folder);
        if (it == m.folders.end() || it->second.size() != list.size()) return false;
        for (size_t i = 0; i < list.size(); ++i) {
            const auto h = g->pageByHash.find(sha256(list[i]));
            if (h == g->pageByHash.end() || h->second != it->second[i]) return false;
        }
    }
    return true;
}

// Brings in what fetchRemote() read. Merging is safe whenever (in any order, any number of times);
// if the result isn't what the source has, it's saved again. Lock held.
void mergeRemoteLocked(Remote &r, const Meta &known) {
    if (!r.read) return;
    if (g->lastMeta == known) g->lastMeta = r.meta;
    if (!r.ok) return;  // keeping ours; the next save puts it back
    g->index.merge(r.index);
    for (const auto &[k, v] : r.master.packs) g->packs[k] = v;
    for (const auto &[k, v] : r.byHash) g->pageByHash[k] = v;
    g->master.generation = std::max(g->master.generation, r.master.generation);
    // A new password set elsewhere comes with it (unless one was set here meanwhile).
    if (!g->headerChanged) g->header = r.bytes.substr(0, kHeaderSize);
    if (!g->dirty && !matchesLocked(r.master)) markDirty();
}

// The master for the index as it is, with its new pages' sealed bytes. Lock held.
Master buildMasterLocked(std::map<std::string, std::string> *newPages) {
    Master m;
    m.generation = g->master.generation + 1;
    m.rootId = g->index.rootId();
    m.rootMtime = g->index.rootMtime();
    const auto pages = g->index.toPages();
    for (const auto &[folder, list] : pages) {
        std::vector<std::string> names;
        for (const std::string &plain : list) {
            const std::string h = sha256(plain);
            std::string name;
            if (const auto it = g->pageByHash.find(h); it != g->pageByHash.end()) name = it->second;
            if (name.empty()) {
                name = newPhysicalName("idx_");
                (*newPages)[name] = sealPage(name, plain, g->keys);
                g->pageByHash[h] = name;
            }
            names.push_back(name);
        }
        m.folders[folder] = names;
    }
    for (const auto &[path, e] : g->index.entries())
        for (const ThumbRef *r : {&e.poster, &e.story})
            if (r->valid())
                if (const auto p = g->packs.find(r->pack); p != g->packs.end()) m.packs[r->pack] = p->second;
    return m;
}

// Saves the index: on this computer first (that is the save), then to the source: new pages, then
// vault.enc renamed over the old one, so the source's vault.enc never names pages that aren't
// there yet. A source that can't be reached, or is slow, only leaves pushPending set: the
// housekeeper tries again, and so does the next unlock.
bool saveIndex() {
    Meta known;
    {
        std::lock_guard l(g->lock);
        if (!g->dirty && !g->pushPending) return true;
        known = g->lastMeta;
    }
    Remote remote = fetchRemote(known);

    std::unique_lock l(g->lock);
    mergeRemoteLocked(remote, known);
    if (!g->dirty && !g->pushPending) return true;
    std::string bytes;
    if (g->dirty) {
        std::map<std::string, std::string> newPages;
        const Master m = buildMasterLocked(&newPages);
        bytes = sealMaster(m, g->header, g->keys);
        bool ok = !bytes.empty();
        if (!g->opt.stateDir.empty()) {
            for (auto it = newPages.begin(); ok && it != newPages.end(); ++it)
                ok = !it->second.empty() && saveLocal(g->localPage(it->first), it->second);
            ok = ok && saveLocal(g->localMaster(), bytes);
        }
        if (!ok) {
            logf("couldn't write the vault's index here: %s", strerror(errno));
            for (auto it = g->pageByHash.begin(); it != g->pageByHash.end();)
                it = newPages.count(it->second) ? g->pageByHash.erase(it) : std::next(it);
            return false;
        }
        for (const auto &[name, sealed] : newPages) g->unpushedPages.insert(name);
        g->master = m;
        g->dirty = false;
        g->pushPending = true;
        g->headerChanged = false;
        // Without a copy here, the pages go straight from memory.
        if (g->opt.stateDir.empty())
            for (const auto &[name, sealed] : newPages) {
                mkpath(dirOf(g->object(name)));
                writeWhole(g->object(name), sealed);
                g->unpushedPages.erase(name);
            }
    } else {
        bytes = g->opt.stateDir.empty() ? std::string() : readAll(g->localMaster());
        if (bytes.empty()) bytes = sealMaster(g->master, g->header, g->keys);
    }
    const std::vector<std::string> pages(g->unpushedPages.begin(), g->unpushedPages.end());
    l.unlock();

    // Pages first (new names: nothing to overwrite), then the master.
    bool ok = true;
    std::vector<std::string> pushed;
    for (const std::string &name : pages) {
        const std::string sealed = readAll(g->localPage(name));
        const std::string dest = g->object(name);
        if (sealed.empty() || !(isDirectory(dirOf(dest)) || mkpath(dirOf(dest))) || !writeWhole(dest, sealed)) {
            ok = false;
            break;
        }
        noteOutgoing(dest, int64_t(sealed.size()));
        pushed.push_back(name);
    }
    const std::string tmp = g->opt.source + "/vault.enc.saving";
    ok = ok && writeWhole(tmp, bytes);
    ok = ok && ::rename(tmp.c_str(), g->masterPath().c_str()) == 0;
    const int why = errno;
    const Meta after = ok ? statOf(g->masterPath()) : Meta(-1, -1);
    if (ok) noteOutgoing(g->masterPath(), int64_t(bytes.size()));
    l.lock();
    for (const std::string &name : pushed) g->unpushedPages.erase(name);
    if (!ok) {
        if (g->pushFails++ == 0)
            logf("couldn't update the vault in %s (%s): keeping it here and trying again", where(), strerror(why));
        g->nextPush = now() + std::min<int64_t>(int64_t(5 * 1000) << std::min(g->pushFails, 5), 2 * 60 * 1000);
        return !g->opt.stateDir.empty();
    }
    if (g->pushFails) logf("the vault's index is in %s again", where());
    g->pushPending = false;
    g->pushFails = 0;
    g->lastMeta = after;
    return true;
}

// ── Packs: reading thumbnails ──

// Open packs, a few kept: each open at the source is a lookup. Shared, so one dropped here is
// closed once its last reader is done. Never one still on its way to the source: a drive may not
// upload a file that's held open (myshell-drive before Dec 2026 didn't), and vault.enc waits
// behind it.
struct PackFd {
    int fd;
    explicit PackFd(int f) : fd(f) {}
    PackFd(const PackFd &) = delete;
    PackFd &operator=(const PackFd &) = delete;
    ~PackFd() { ::close(fd); }
};

struct PackFds {
    std::mutex m;
    std::list<std::pair<std::string, std::shared_ptr<PackFd>>> lru;
    void clear() {
        std::lock_guard l(m);
        lru.clear();
    }
} packFds;

std::shared_ptr<PackFd> packFd(const std::string &name) {
    {
        std::lock_guard l(packFds.m);
        for (auto it = packFds.lru.begin(); it != packFds.lru.end(); ++it)
            if (it->first == name) {
                packFds.lru.splice(packFds.lru.begin(), packFds.lru, it);
                return it->second;
            }
    }
    const std::string path = g->object(name);
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return nullptr;
    auto opened = std::make_shared<PackFd>(fd);
    {
        std::lock_guard l(g->upMutex);
        if (g->outgoing.count(path)) return opened;
    }
    bool gone = false;
    if (g->place == Place::Drive && drivePending(path, &gone) > 0) return opened;
    std::lock_guard l(packFds.m);
    for (const auto &p : packFds.lru)
        if (p.first == name) return p.second;
    packFds.lru.emplace_front(name, opened);
    if (packFds.lru.size() > 24) packFds.lru.pop_back();
    return opened;
}

std::string readThumb(const ThumbRef &ref, const std::string &prefix) {
    const auto pack = packFd(ref.pack);
    if (!pack) return {};
    std::string sealed(ref.length, '\0');
    if (readFileAt(pack->fd, sealed.data(), ref.length, ref.offset) != int64_t(ref.length)) return {};
    return openPackItem(ref.pack, prefix, ref.offset, sealed, g->keys);
}

// ── Packs: writing new thumbnails ──

int64_t packedSize(const thumb::Record &r) {
    return int64_t(r.poster.size()) + kTagSize + (r.story.image.empty() ? 0 : int64_t(r.story.image.size()) + kTagSize);
}

// Turns the batch into packs (one set per folder) and points the entries at them: all of it, or
// (limit) about one pack's worth from its front.
void flushBatch(int64_t limit = -1) {
    std::vector<Made> batch;
    {
        std::lock_guard l(g->thumbMutex);
        if (limit < 0) {
            batch.swap(g->batch);
            g->batchBytes = 0;
        } else {
            int64_t taken = 0;
            size_t i = 0;
            for (; i < g->batch.size(); ++i) {
                const int64_t n = packedSize(g->batch[i].record);
                if (i > 0 && taken + n > limit) break;
                taken += n;
            }
            batch.assign(std::make_move_iterator(g->batch.begin()), std::make_move_iterator(g->batch.begin() + long(i)));
            g->batch.erase(g->batch.begin(), g->batch.begin() + long(i));
            g->batchBytes -= taken;
        }
    }
    if (batch.empty() || !g->keys.valid()) return;

    struct Item {
        std::string path;
        Made made;
    };
    std::map<std::string, std::vector<Item>> byFolder;
    {
        std::lock_guard l(g->lock);
        for (const Made &m : batch) {
            const Entry *e = g->index.findPhysical(m.physicalName);
            if (!e) continue;
            const Entry *dir = g->index.find(Index::parentOf(e->path));
            if (dir) byFolder[dir->folderId].push_back({e->path, m});
        }
    }
    struct Placed {
        std::string physicalName;
        thumb::Record record;
        ThumbRef poster, story;
    };
    std::vector<Placed> placed;
    std::map<std::string, PackInfo> newPacks;
    mkpath(g->opt.source + "/t");
    for (auto &[folderId, items] : byFolder) {
        std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return Utf16Less()(a.path, b.path); });
        std::unique_ptr<PackWriter> posters, stories;
        auto close = [&](std::unique_ptr<PackWriter> &w, bool story) {
            if (!w) return true;
            const std::string dest = g->object(w->name());
            const bool ok = writeWhole(dest, w->bytes());
            if (ok) {
                newPacks[w->name()] = PackInfo{folderId, int64_t(w->bytes().size()), w->prefix(), story};
                noteOutgoing(dest, int64_t(w->bytes().size()));
            } else {
                logf("couldn't write a thumbnail pack to %s: %s", where(), strerror(errno));
            }
            w.reset();
            return ok;
        };
        std::vector<Placed> folderPlaced;
        bool ok = true;
        for (const Item &item : items) {
            Placed p{item.made.physicalName, item.made.record, {}, {}};
            if (!item.made.record.poster.empty()) {
                if (posters && int64_t(posters->bytes().size() + item.made.record.poster.size()) > kPosterPackCap)
                    ok &= close(posters, false);
                if (!posters) posters = std::make_unique<PackWriter>(newPhysicalName("tpk_"), g->keys);
                const auto at = posters->add(item.made.record.poster);
                p.poster = ThumbRef{posters->name(), at.first, at.second};
            }
            if (!item.made.record.story.image.empty()) {
                if (stories && int64_t(stories->bytes().size() + item.made.record.story.image.size()) > kStoryPackCap)
                    ok &= close(stories, true);
                if (!stories) stories = std::make_unique<PackWriter>(newPhysicalName("tpk_"), g->keys);
                const auto at = stories->add(item.made.record.story.image);
                p.story = ThumbRef{stories->name(), at.first, at.second};
            }
            folderPlaced.push_back(std::move(p));
        }
        ok &= close(posters, false);
        ok &= close(stories, true);
        if (ok) placed.insert(placed.end(), folderPlaced.begin(), folderPlaced.end());
    }

    std::lock_guard l(g->lock);
    for (const auto &[k, v] : newPacks) g->packs[k] = v;
    bool changed = false;
    for (const Placed &p : placed) {
        Entry *e = g->index.findPhysical(p.physicalName);
        if (!e) continue;
        if (p.poster.pack.empty() || !newPacks.count(p.poster.pack)) continue;
        if (!p.story.pack.empty() && !newPacks.count(p.story.pack)) continue;
        e->thumb = p.record;
        e->thumb.poster.clear();
        e->thumb.story.image.clear();
        e->poster = p.poster;
        e->story = p.story;
        e->noThumb = false;
        g->index.touch(e->path, Index::Thumbnail);
        changed = true;
    }
    if (changed) markDirty();
}

void queueThumbnail(const std::string &physicalName) {
    std::lock_guard l(g->thumbMutex);
    if (g->thumbQueued.count(physicalName)) return;
    g->thumbQueued.insert(physicalName);
    g->thumbQueue.push_back(physicalName);
    g->thumbWake.notify_all();
}

void thumbnailWorker() {
    ThumbnailerClient helper;
    for (;;) {
        std::string physicalName;
        {
            std::unique_lock l(g->thumbMutex);
            g->thumbWake.wait(l, [] { return g->stopping || !g->thumbQueue.empty(); });
            if (g->stopping) return;
            physicalName = g->thumbQueue.front();
            g->thumbQueue.pop_front();
            ++g->thumbBusy;
        }
        auto done = [&physicalName] {
            std::lock_guard l(g->thumbMutex);
            g->thumbQueued.erase(physicalName);
            --g->thumbBusy;
        };

        std::string name, iv;
        int64_t size;
        {
            std::unique_lock l(g->lock);
            const Entry *e = g->index.findPhysical(physicalName);
            if (!e || e->size == 0) {
                l.unlock();
                done();
                continue;
            }
            const auto lw = g->lastWrite.find(physicalName);
            const int64_t since = now() - (lw == g->lastWrite.end() ? 0 : lw->second);
            const auto wr = g->writers.find(physicalName);
            if ((wr != g->writers.end() && wr->second > 0) || since < 1500) {
                l.unlock();
                {
                    std::lock_guard q(g->thumbMutex);
                    g->thumbQueue.push_back(physicalName);
                    --g->thumbBusy;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            name = Index::nameOf(e->path);
            size = e->size;
            iv = e->iv;
        }
        const int fd = ::open(g->object(physicalName).c_str(), O_RDONLY | O_CLOEXEC);
        thumb::Record record;
        std::string why;
        ThumbnailerClient::Failure failure = ThumbnailerClient::Failure::Helper;
        bool ok = false;
        if (fd >= 0) {
            ok = helper.make(
                name, size,
                [&](int64_t off, char *buf, int64_t len) {
                    const int64_t n = readFileAt(fd, buf, len, off);
                    if (n > 0) ctrXor(g->keys.files, iv, uint64_t(off), buf, size_t(n));
                    return n;
                },
                &record, &why, &failure);
            ::close(fd);
        }
        if (ok) {
            std::lock_guard l(g->thumbMutex);
            g->batchBytes += packedSize(record);
            g->batch.push_back({physicalName, record});
            g->lastMade = now();
        } else if (failure == ThumbnailerClient::Failure::File) {
            std::lock_guard l(g->lock);
            if (Entry *e = g->index.findPhysical(physicalName); e && !e->noThumb) {
                e->noThumb = true;
                g->index.touch(e->path, Index::Thumbnail);
                markDirty();
            }
        } else {
            static std::atomic<int> warned{0};
            if (warned++ < 3)
                logf("no thumbnail for %s for now: %s", name.c_str(), fd < 0 ? "its copy won't open" : why.c_str());
            std::lock_guard l(g->thumbMutex);
            g->thumbRetry.insert(physicalName);
        }
        done();
    }
}

// ── Compaction: a folder's many small packs into a few, in name order ──

bool pickCompactionLocked(std::string *folderId, bool *story, std::set<std::string> *packs) {
    std::unordered_map<std::string, int64_t> live;
    for (const auto &[path, e] : g->index.entries()) {
        if (e.poster.valid()) live[e.poster.pack] += e.poster.length;
        if (e.story.valid()) live[e.story.pack] += e.story.length;
    }
    std::map<std::pair<std::string, bool>, std::set<std::string>> wanting;
    std::map<std::pair<std::string, bool>, int64_t> deadBytes;
    for (const auto &[pack, bytes] : live) {
        const auto pi = g->packs.find(pack);
        if (pi == g->packs.end()) continue;
        const PackInfo &info = pi->second;
        if (info.folderId.empty() || info.size <= 0) continue;
        const int64_t cap = info.story ? kStoryPackCap : kPosterPackCap;
        const bool small = bytes < cap / 2;
        const bool dead = bytes * 10 < info.size * 7;
        if (small || dead) {
            wanting[{info.folderId, info.story}].insert(pack);
            deadBytes[{info.folderId, info.story}] += info.size - bytes;
        }
    }
    for (const auto &[key, set] : wanting) {
        if (set.size() >= 3 || (!set.empty() && deadBytes[key] > 1024 * 1024)) {
            *folderId = key.first;
            *story = key.second;
            *packs = set;
            return true;
        }
    }
    return false;
}

void compactOnce() {
    std::string folderId;
    bool story = false;
    std::set<std::string> merging;
    struct Live {
        std::string physicalName, path;
        ThumbRef ref;
        std::string prefix;
    };
    std::vector<Live> live;
    {
        std::lock_guard l(g->lock);
        if (!pickCompactionLocked(&folderId, &story, &merging)) return;
        for (const auto &[path, e] : g->index.entries()) {
            const ThumbRef &r = story ? e.story : e.poster;
            if (!r.valid() || !merging.count(r.pack)) continue;
            live.push_back({e.physicalName, e.path, r, g->packs[r.pack].prefix});
        }
    }
    std::sort(live.begin(), live.end(), [](const Live &a, const Live &b) { return Utf16Less()(a.path, b.path); });
    const int64_t cap = story ? kStoryPackCap : kPosterPackCap;
    std::vector<std::pair<Live, ThumbRef>> moved, pending;
    std::map<std::string, PackInfo> made;
    std::unique_ptr<PackWriter> w;
    auto close = [&] {
        if (!w) return true;
        const std::string dest = g->object(w->name());
        if (!writeWhole(dest, w->bytes())) return false;
        noteOutgoing(dest, int64_t(w->bytes().size()));
        made[w->name()] = PackInfo{folderId, int64_t(w->bytes().size()), w->prefix(), story};
        moved.insert(moved.end(), pending.begin(), pending.end());
        pending.clear();
        w.reset();
        return true;
    };
    for (const Live &item : live) {
        if (g->stopping) return;
        const std::string plain = readThumb(item.ref, item.prefix);
        if (plain.empty()) continue;
        if (w && int64_t(w->bytes().size() + plain.size()) > cap && !close()) return;
        if (!w) w = std::make_unique<PackWriter>(newPhysicalName("tpk_"), g->keys);
        const auto at = w->add(plain);
        pending.push_back({item, ThumbRef{w->name(), at.first, at.second}});
    }
    if (!close()) return;

    std::lock_guard l(g->lock);
    for (const auto &[k, v] : made) g->packs[k] = v;
    int n = 0;
    for (const auto &m : moved) {
        Entry *e = g->index.findPhysical(m.first.physicalName);
        if (!e) continue;
        ThumbRef &r = story ? e->story : e->poster;
        if (!(r == m.first.ref)) continue;
        r = m.second;
        g->index.touch(e->path, Index::Thumbnail);
        ++n;
    }
    if (n) markDirty();
    logf("repacked %d %s of folder %s from %d packs into %d", n, story ? "storyboards" : "posters", folderId.c_str(),
         int(merging.size()), int(made.size()));
}

void packer() {
    int64_t lastCompaction = 0;
    while (!g->stopping) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        bool flush, full, idle;
        {
            std::lock_guard l(g->thumbMutex);
            const bool copying = now() - g->lastWriteAny < 3000;
            full = g->batchBytes >= kPosterPackCap;
            flush = !g->batch.empty() &&
                    (full || now() - g->lastMade >= kBatchQuietMs ||
                     (!copying && g->thumbQueue.empty() && g->thumbBusy == 0 && now() - g->lastMade >= 1500));
            idle = g->batch.empty() && g->thumbQueue.empty() && g->thumbBusy == 0;
        }
        if (flush) flushBatch(full ? kPosterPackCap - 4 - kPackPrefixSize : -1);
        if (idle && now() - lastCompaction > 60 * 1000 && now() - g->activity > 10 * 1000) {
            lastCompaction = now();
            compactOnce();
        }
    }
}

// ── Garbage: pages, packs and files nothing points at any more ──
//
// Deleted only when a month old (another device may be reading an older vault.enc, or be part way
// through a save of its own; and a newer index that was lost can still be mended from its pages),
// only when the source's vault.enc is the one this computer last saved or read, and only once
// everything has really been uploaded: until then the source's own vault.enc is an older one that
// still names the pages this one replaced.

void collectGarbage() {
    std::unordered_set<std::string> referenced, busy;
    {
        std::lock_guard l(g->lock);
        if (g->dirty || g->pushPending || g->lastMeta.first < 0) return;
        for (const std::string &p : pageNamesOf(g->master)) referenced.insert(p);
        for (const auto &[path, e] : g->index.entries()) {
            if (e.isDir) continue;
            referenced.insert(e.physicalName);
            if (e.poster.valid()) referenced.insert(e.poster.pack);
            if (e.story.valid()) referenced.insert(e.story.pack);
        }
        for (const auto &[k, v] : g->writers) busy.insert(k);
    }
    {
        std::lock_guard l(g->thumbMutex);
        if (!g->batch.empty() || !g->thumbQueue.empty() || g->thumbBusy) return;
    }
    {
        std::lock_guard l(g->upMutex);
        if (!g->outgoing.empty()) return;
    }
    if (statOf(g->masterPath()) != g->lastMeta) return;
    // An upload an earlier run left to the drive isn't in outgoing.
    bool gone = false;
    if (g->place == Place::Drive && (drivePending(g->masterPath(), &gone) > 0 || gone)) return;

    const int64_t cutoff = now() - kGarbageAgeMs;
    int removed = 0;
    auto sweep = [&](const std::string &dir, const std::string &prefix) {
        for (const DirItem &fi : listDir(dir, prefix)) {
            if (g->stopping) return;
            if (fi.dir || referenced.count(fi.name) || busy.count(fi.name)) continue;
            if (fi.mtime > cutoff) continue;
            if (::unlink((dir + '/' + fi.name).c_str()) == 0) ++removed;
        }
    };
    sweep(g->opt.source + "/i", "idx_");
    sweep(g->opt.source + "/t", "tpk_");
    for (const DirItem &bucket : listDir(g->opt.source + "/f"))
        if (bucket.dir) sweep(g->opt.source + "/f/" + bucket.name, "file_");
    if (!g->opt.stateDir.empty())
        for (const DirItem &fi : listDir(g->opt.stateDir + "/pages"))
            if (!fi.dir && !referenced.count(fi.name)) ::unlink((g->opt.stateDir + "/pages/" + fi.name).c_str());
    if (removed) logf("removed %d objects nothing uses any more", removed);
}

// ── Housekeeping: saving, other writers, idle lock ──

void unmountSelf() {
    if (runWait({"fusermount3", "-u", g->opt.mountpoint}) != 0) logf("couldn't lock: the vault is in use");
}

void housekeeper() {
    int64_t lastPoll = now();
    int64_t nextGc = now() + 2 * 60 * 1000;
    int64_t nextRetry = now() + 5 * 60 * 1000;
    for (;;) {
        {
            std::unique_lock l(g->wakeMutex);
            g->wake.wait_for(l, std::chrono::milliseconds(1000));
        }
        if (g->stopping) return;
        const int64_t t = now();

        bool save;
        {
            std::lock_guard l(g->lock);
            save = g->dirty && t - g->changedAt >= kSaveDelayMs;
        }
        if (save) saveIndex();

        bool push;
        {
            std::lock_guard l(g->lock);
            push = g->pushPending && !g->dirty && t >= g->nextPush;
        }
        if (push) saveIndex();

        if (t - lastPoll >= kRemotePollMs) {
            lastPoll = t;
            Meta known;
            bool settled;
            {
                std::lock_guard l(g->lock);
                settled = !g->dirty && !g->pushPending;
                known = g->lastMeta;
            }
            if (settled) {
                Remote remote = fetchRemote(known);
                std::lock_guard l(g->lock);
                if (!g->dirty && !g->pushPending && g->lastMeta == known) {
                    // The source lost the index (an upload that never finished, a deleted file):
                    // ours is put back. Only when the folder is there: an unmounted network drive
                    // isn't a lost index.
                    if (known.first >= 0 && remote.meta.first < 0 && isDirectory(g->opt.source + "/i")) {
                        logf("vault.enc is gone from %s: putting it back", where());
                        g->pushPending = true;
                        g->nextPush = 0;
                    } else {
                        mergeRemoteLocked(remote, known);
                    }
                }
            }
        }

        if (t >= nextRetry) {
            nextRetry = t + 5 * 60 * 1000;
            std::unordered_set<std::string> retry;
            {
                std::lock_guard l(g->thumbMutex);
                retry.swap(g->thumbRetry);
            }
            for (const std::string &p : retry) queueThumbnail(p);
        }

        if (t >= nextGc) {
            nextGc = t + kGcEveryMs;
            collectGarbage();
        }

        const int idle = g->idleLock;
        bool thumbsPending;
        {
            std::lock_guard l(g->thumbMutex);
            thumbsPending = !g->thumbQueue.empty() || g->thumbBusy || !g->batch.empty();
        }
        if (idle > 0 && g->openHandles == 0 && !thumbsPending && t - g->activity > int64_t(idle) * 60 * 1000) {
            saveIndex();
            logf("locking after %d idle minutes", idle);
            unmountSelf();  // ends fuse_loop_mt in main(), which does the rest
            g->activity = now();
        }
    }
}

// ── The check: what the index names that the source hasn't got ──
//
// stateDir/check.json gets { "at", "missing": [paths], "short": [paths] }: no encrypted copy at
// all, or one shorter than the file (cut off). Files offers to drop those entries. Thumbnails in
// packs that have gone are made again.

void checkFiles() {
    if (g->opt.stateDir.empty()) return;
    std::unordered_set<std::string> bucketsUsed, packsUsed;
    {
        std::lock_guard l(g->lock);
        for (const auto &[path, e] : g->index.entries()) {
            if (e.isDir) continue;
            bucketsUsed.insert(e.physicalName.substr(5, 2));
            if (e.poster.valid()) packsUsed.insert(e.poster.pack);
            if (e.story.valid()) packsUsed.insert(e.story.pack);
        }
    }
    if (!isDirectory(g->opt.source)) return;  // not there: no verdict
    std::unordered_map<std::string, int64_t> have;
    for (const std::string &b : bucketsUsed)
        for (const DirItem &fi : listDir(g->opt.source + "/f/" + b))
            if (!fi.dir) have[fi.name] = fi.size;
    std::unordered_set<std::string> packsHave;
    if (!packsUsed.empty())
        for (const DirItem &fi : listDir(g->opt.source + "/t")) packsHave.insert(fi.name);

    std::vector<std::string> missing, shortOnes, rethumb;
    {
        std::lock_guard l(g->lock);
        const int64_t t = now();
        bool changed = false;
        std::vector<std::string> lost;
        for (const auto &[path, c] : g->index.entries()) {
            if (c.isDir || c.physicalName.empty()) continue;
            const auto lw = g->lastWrite.find(c.physicalName);
            if (g->writers.count(c.physicalName) || (lw != g->lastWrite.end() && t - lw->second < 60 * 1000)) continue;
            const auto it = have.find(c.physicalName);
            if (it == have.end()) missing.push_back(c.path);
            else if (it->second < c.size) shortOnes.push_back(c.path);
            const bool posterGone = c.poster.valid() && !packsHave.count(c.poster.pack);
            const bool storyGone = c.story.valid() && !packsHave.count(c.story.pack);
            if ((posterGone || storyGone) && it != have.end()) lost.push_back(c.path);
        }
        for (const std::string &p : lost) {
            Entry *e = g->index.find(p);
            e->poster = {};
            e->story = {};
            g->index.touch(p, Index::Thumbnail);
            rethumb.push_back(e->physicalName);
            changed = true;
        }
        if (changed) markDirty();
    }
    for (const std::string &p : rethumb) queueThumbnail(p);
    auto list = [](const std::vector<std::string> &v) {
        std::string s = "[";
        for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + jsonStr(v[i]);
        return s + "]";
    };
    saveLocal(g->opt.stateDir + "/check.json", "{\"at\":" + std::to_string(now()) + ",\"missing\":" + list(missing) +
                                                   ",\"short\":" + list(shortOnes) + "}");
    if (!missing.empty() || !shortOnes.empty())
        logf("%d files have no encrypted copy in %s, %d are cut short", int(missing.size()), where(),
             int(shortOnes.size()));
    if (!rethumb.empty()) logf("%d thumbnails were lost from %s: making them again", int(rethumb.size()), where());
}

void checker() {
    bool first = true;
    while (!g->stopping) {
        {
            std::unique_lock l(g->checkMutex);
            g->checkWake.wait_for(l, first ? std::chrono::seconds(10) : std::chrono::seconds(30 * 60),
                                  [] { return g->checkNow || g->stopping.load(); });
            g->checkNow = false;
        }
        first = false;
        if (g->stopping) return;
        checkFiles();
    }
}

// ── Reading a folder's thumbnails ahead ──

constexpr int64_t kPrefetchBudget = 8 << 20;

struct Prefetch {
    std::mutex m;
    std::condition_variable wake;
    std::deque<std::string> queue;
    std::unordered_set<std::string> seen;
    bool stopping = false;
};

std::shared_ptr<Prefetch> prefetch = std::make_shared<Prefetch>();

void prefetchWorker(std::shared_ptr<Prefetch> p) {
    std::string buf(1 << 20, '\0');
    for (;;) {
        std::string path;
        {
            std::unique_lock l(p->m);
            p->wake.wait(l, [&] { return p->stopping || !p->queue.empty(); });
            if (p->stopping) return;
            path = p->queue.front();
            p->queue.pop_front();
        }
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        while (::read(fd, buf.data(), buf.size()) > 0) {}
        ::close(fd);
    }
}

void prefetchPacks(const std::vector<std::string> &names) {
    std::lock_guard l(prefetch->m);
    for (auto it = names.rbegin(); it != names.rend(); ++it) {
        const std::string path = g->object(*it);
        if (prefetch->seen.count(path)) continue;
        prefetch->seen.insert(path);
        prefetch->queue.push_front(path);
    }
    prefetch->wake.notify_all();
}

// ── Status: the tray, status.json, the suspend hold ──

struct Status {
    TrayState tray;
    bool busy = false;
};

Status currentStatus() {
    Status s;
    s.tray.name = g->opt.name;
    s.tray.mounted = g->mounted;
    {
        std::lock_guard l(g->upMutex);
        s.tray.uploading = int(g->outgoing.size());
        s.tray.total = g->roundTotal;
        int64_t pending = 0;
        for (const auto &[path, o] : g->outgoing) pending += o.pending;
        s.tray.sent = std::max<int64_t>(0, g->roundTotal - pending);
        s.tray.failing = g->syncFailing;
    }
    {
        std::lock_guard l(g->lock);
        for (const auto &[name, n] : g->writers)
            if (n > 0) ++s.tray.adding;
        s.tray.indexPending = g->dirty || g->pushPending;
        if (g->pushFails >= 3) s.tray.failing = true;
    }
    s.busy = !s.tray.failing && (s.tray.uploading > 0 || s.tray.adding > 0 || s.tray.indexPending);
    return s;
}

std::string holdPath() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    uint32_t h = 2166136261u;
    for (unsigned char c : g->opt.source) h = (h ^ c) * 16777619u;
    char hex[16];
    std::snprintf(hex, sizeof hex, "%08x", h);
    return std::string(rt && *rt ? rt : "/tmp") + "/myshell/suspend-hold-vault-" + hex;
}

bool pidAlive(int pid) { return pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM); }

void setHold(bool on) {
    static bool held = false;
    if (on == held) return;
    const std::string path = holdPath();
    held = on;
    if (on) {
        mkpath(dirOf(path));
        writeWhole(path, std::to_string(::getpid()) + "\n" + g->opt.name + " uploads\n");
        return;
    }
    ::unlink(path.c_str());
    // An idle suspend that came while we held it (data/stillwater-autostart's SUSPEND_CMD left
    // suspend-deferred): ours was the last hold, so it's ours to carry out.
    const std::string dir = dirOf(path);
    for (const DirItem &fi : listDir(dir, "suspend-hold")) {
        const std::string first = readAll(dir + '/' + fi.name);
        if (pidAlive(std::atoi(first.c_str()))) return;
    }
    if (::unlink((dir + "/suspend-deferred").c_str()) == 0) {
        logf("uploads done; carrying out the idle suspend that waited for them");
        runDetached({"systemctl", "suspend"});
    }
}

void writeStatus(const Status &s, bool running) {
    if (g->opt.stateDir.empty()) return;
    const TrayState &t = s.tray;
    std::string j = "{\"running\":" + std::string(running ? "true" : "false") +
                    ",\"pid\":" + std::to_string(::getpid()) + ",\"mounted\":" + (t.mounted ? "true" : "false") +
                    ",\"mountpoint\":" + jsonStr(g->opt.mountpoint) + ",\"source\":" + jsonStr(g->opt.source) +
                    ",\"place\":" + jsonStr(g->place == Place::Drive ? "drive" : g->place == Place::Network ? "network" : "local") +
                    ",\"uploading\":" + std::to_string(t.uploading) + ",\"total\":" + std::to_string(t.total) +
                    ",\"sent\":" + std::to_string(t.sent) + ",\"adding\":" + std::to_string(t.adding) +
                    ",\"indexPending\":" + (t.indexPending ? "true" : "false") +
                    ",\"failing\":" + (t.failing ? "true" : "false") + ",\"at\":" + std::to_string(now()) + "}";
    const std::string path = g->opt.stateDir + "/status.json";
    const std::string tmp = path + ".w";
    if (writeWhole(tmp, j)) ::rename(tmp.c_str(), path.c_str());
}

std::unique_ptr<Tray> tray;

void openInFiles() {
    const std::string files = findProgram("stillwater-files-neo");
    if (!files.empty()) runDetached({files, g->opt.mountpoint});
    else runDetached({"xdg-open", g->opt.mountpoint});
}

// Every second, from the moment it's mounted until the process ends.
std::atomic<bool> reporterStop{false};
void reporter() {
    Status last;
    int64_t lastWritten = 0;
    bool trayUp = false;
    while (!reporterStop) {
        followUploads();
        const Status s = currentStatus();
        setHold(s.busy);
        if (tray) {
            if (!trayUp) trayUp = tray->start(s.tray);
            else tray->update(s.tray);
        }
        // Changes at once; the same numbers again every 10 s (a reader knows it's alive).
        if (!(s.tray == last.tray) || now() - lastWritten > 10 * 1000) {
            writeStatus(s, true);
            lastWritten = now();
            last = s;
        }
        for (int i = 0; i < 10 && !reporterStop; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// ── The filesystem ──

// "/.myshell-thumbnails/a/b.jpg" -> "/a/b.jpg" (kind Poster); "" when it isn't in either folder.
std::string thumbOwner(const std::string &path, Kind *kind = nullptr) {
    for (const auto &[dir, k] : {std::pair{kThumbDir, Kind::Poster}, std::pair{kStoryDir, Kind::Story}}) {
        if (path == dir || (path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/')) {
            if (kind) *kind = k;
            return path == dir ? std::string("/") : path.substr(dir.size());
        }
    }
    return {};
}

void fillStat(const Entry &e, struct stat *st) {
    std::memset(st, 0, sizeof(*st));
    st->st_uid = getuid();
    st->st_gid = getgid();
    st->st_mode = e.isDir ? S_IFDIR | 0700 : S_IFREG | 0600;
    st->st_nlink = e.isDir ? 2 : 1;
    st->st_size = e.isDir ? 0 : e.size;
    st->st_blksize = 128 * 1024;
    st->st_blocks = (st->st_size + 511) / 512;
    st->st_mtim.tv_sec = st->st_atim.tv_sec = st->st_ctim.tv_sec = time_t(e.mtime / 1000);
    st->st_mtim.tv_nsec = st->st_atim.tv_nsec = st->st_ctim.tv_nsec = long(e.mtime % 1000) * 1000000;
}

const ThumbRef &refOf(const Entry &e, Kind k) { return k == Kind::Story ? e.story : e.poster; }

int vGetattr(const char *rawPath, struct stat *st, fuse_file_info *) {
    FuseTrace trace("getattr", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    std::lock_guard l(g->lock);
    Kind kind = Kind::File;
    const std::string owner = thumbOwner(path, &kind);
    if (!owner.empty()) {
        const Entry *e = g->index.find(owner);
        if (!e || (!e->isDir && !refOf(*e, kind).valid())) return -ENOENT;
        fillStat(*e, st);
        if (!e->isDir) {
            st->st_size = refOf(*e, kind).plainSize();
            st->st_blocks = (st->st_size + 511) / 512;
        }
        st->st_mode = e->isDir ? S_IFDIR | 0500 : S_IFREG | 0400;
        return 0;
    }
    const Entry *e = g->index.find(path);
    if (!e) return -ENOENT;
    fillStat(*e, st);
    return 0;
}

int vReaddir(const char *rawPath, void *buf, fuse_fill_dir_t fill, off_t, fuse_file_info *, fuse_readdir_flags flags) {
    FuseTrace trace("readdir", rawPath);
    touchActivity();
    std::string path = Index::normalize(rawPath);
    std::unique_lock l(g->lock);
    Kind kind = Kind::File;
    const std::string owner = thumbOwner(path, &kind);
    const bool thumbs = !owner.empty();
    if (thumbs) path = owner;
    if (!g->index.isDir(path)) return -ENOTDIR;
    fill(buf, ".", nullptr, 0, fuse_fill_dir_flags(0));
    fill(buf, "..", nullptr, 0, fuse_fill_dir_flags(0));
    const std::string prefix = path == "/" ? path : path + '/';
    std::map<std::string, int64_t> packs;
    for (const std::string &name : g->index.children(path)) {
        const Entry *e = g->index.find(prefix + name);
        if (!e) continue;
        if (!e->isDir && e->poster.valid()) {
            const auto p = g->packs.find(e->poster.pack);
            packs[e->poster.pack] = p == g->packs.end() ? 0 : p->second.size;
        }
        if (thumbs && !e->isDir && !refOf(*e, kind).valid()) continue;
        struct stat st;
        fillStat(*e, &st);
        if (thumbs && !e->isDir) {
            st.st_size = refOf(*e, kind).plainSize();
            st.st_blocks = (st.st_size + 511) / 512;
        }
        const bool plus = flags & FUSE_READDIR_PLUS;
        fill(buf, name.c_str(), &st, 0, plus ? FUSE_FILL_DIR_PLUS : fuse_fill_dir_flags(0));
    }
    l.unlock();
    int64_t total = 0;
    std::vector<std::string> names;
    for (const auto &[k, s] : packs) {
        total += s;
        names.push_back(k);
    }
    if (!packs.empty() && total <= kPrefetchBudget) prefetchPacks(names);
    return 0;
}

std::shared_ptr<std::mutex> fileLockFor(const std::string &physicalName) {
    std::lock_guard l(g->lock);
    std::shared_ptr<std::mutex> &m = g->fileLocks[physicalName];
    if (!m) m = std::make_shared<std::mutex>();
    return m;
}

int openPhysical(const std::string &physicalName, int flags) {
    if (flags & O_CREAT) {
        const std::string bucket = physicalName.substr(5, 2);
        bool known;
        {
            std::lock_guard l(g->lock);
            known = g->buckets.count(bucket) > 0;
        }
        if (!known) {
            mkpath(g->opt.source + "/f/" + bucket);
            std::lock_guard l(g->lock);
            g->buckets.insert(bucket);
        }
    }
    return ::open(g->object(physicalName).c_str(), flags | O_CLOEXEC, 0600);
}

void dropWriter(const std::string &physicalName) {
    const auto it = g->writers.find(physicalName);
    if (it != g->writers.end() && --it->second <= 0) g->writers.erase(it);
}

int vOpen(const char *rawPath, fuse_file_info *fi) {
    FuseTrace trace("open", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    const bool write = (fi->flags & O_ACCMODE) != O_RDONLY;
    Kind kind = Kind::File;
    const std::string owner = thumbOwner(path, &kind);
    std::string physicalName, prefix;
    ThumbRef ref;
    {
        std::lock_guard l(g->lock);
        const Entry *e = g->index.find(owner.empty() ? path : owner);
        if (!e) return -ENOENT;
        if (e->isDir) return -EISDIR;
        if (kind != Kind::File) {
            if (write) return -EACCES;
            ref = refOf(*e, kind);
            if (!ref.valid()) return -ENOENT;
            prefix = g->packs[ref.pack].prefix;
        }
        physicalName = e->physicalName;
        if (write) g->writers[physicalName]++;
    }
    if (kind != Kind::File) {
        const std::string data = readThumb(ref, prefix);
        if (data.empty()) {
            logf("%s: its thumbnail (in %s) can't be read", path.c_str(), ref.pack.c_str());
            return -EIO;
        }
        auto *h = new Handle{-1, physicalName, kind, data, false};
        fi->fh = reinterpret_cast<uint64_t>(h);
        ++g->openHandles;
        return 0;
    }
    // Maybe a network round trip: never under the lock.
    const int fd = openPhysical(physicalName, write ? O_RDWR : O_RDONLY);
    if (fd < 0) {
        logf("%s: its encrypted copy (%s) won't open: %s", path.c_str(), physicalName.c_str(), strerror(errno));
        if (write) {
            std::lock_guard l(g->lock);
            dropWriter(physicalName);
        }
        return -EIO;
    }
    auto *h = new Handle{fd, physicalName, Kind::File, {}, false};
    fi->fh = reinterpret_cast<uint64_t>(h);
    ++g->openHandles;
    return 0;
}

int vCreate(const char *rawPath, mode_t, fuse_file_info *fi) {
    FuseTrace trace("create", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    if (!thumbOwner(path).empty()) return -EACCES;
    Entry e;
    {
        std::lock_guard l(g->lock);
        if (g->index.exists(path)) return -EEXIST;
        if (!g->index.isDir(Index::parentOf(path))) return -ENOENT;
        e.path = path;
        e.physicalName = newPhysicalName("file_");
        e.iv = crypto::randomBytes(kIvSize);
        e.mtime = now();
        g->index.insert(e);
        g->writers[e.physicalName]++;
        g->lastWrite[e.physicalName] = now();
    }
    const int fd = openPhysical(e.physicalName, O_RDWR | O_CREAT | O_TRUNC);
    std::lock_guard l(g->lock);
    if (fd < 0) {
        logf("%s: couldn't make its encrypted copy in %s: %s", path.c_str(), where(), strerror(errno));
        if (const Entry *claimed = g->index.findPhysical(e.physicalName)) g->index.drop(claimed->path);
        g->writers.erase(e.physicalName);
        g->lastWrite.erase(e.physicalName);
        return -EIO;
    }
    markDirty();
    auto *h = new Handle{fd, e.physicalName, Kind::File, {}, true};
    fi->fh = reinterpret_cast<uint64_t>(h);
    ++g->openHandles;
    return 0;
}

int vRead(const char *tracePath, char *buf, size_t size, off_t offset, fuse_file_info *fi) {
    FuseTrace trace("read", tracePath);
    touchActivity();
    auto *h = reinterpret_cast<Handle *>(fi->fh);
    if (h->kind != Kind::File) {
        if (offset >= off_t(h->data.size())) return 0;
        const size_t n = std::min<size_t>(size, h->data.size() - size_t(offset));
        std::memcpy(buf, h->data.data() + offset, n);
        return int(n);
    }
    std::string iv;
    int64_t length;
    {
        std::lock_guard l(g->lock);
        const Entry *e = g->index.findPhysical(h->physicalName);
        if (!e) return -ENOENT;
        iv = e->iv;
        length = e->size;
    }
    if (offset >= length) return 0;
    size = size_t(std::min<int64_t>(int64_t(size), length - offset));
    const int64_t done = readFileAt(h->fd, buf, int64_t(size), offset);
    if (done < 0) return -EIO;
    ctrXor(g->keys.files, iv, uint64_t(offset), buf, size_t(done));
    return int(done);
}

int vWrite(const char *tracePath, const char *buf, size_t size, off_t offset, fuse_file_info *fi) {
    FuseTrace trace("write", tracePath);
    touchActivity();
    auto *h = reinterpret_cast<Handle *>(fi->fh);
    if (h->kind != Kind::File) return -EACCES;
    const std::shared_ptr<std::mutex> fileLock = fileLockFor(h->physicalName);
    std::lock_guard fl(*fileLock);
    std::string iv;
    int64_t length;
    {
        std::lock_guard l(g->lock);
        const Entry *e = g->index.findPhysical(h->physicalName);
        if (!e) return -ENOENT;
        iv = e->iv;
        length = e->size;
    }
    if (offset > length && !fillZeros(h->fd, iv, length, offset)) return -EIO;
    std::string data(buf, size);
    ctrXor(g->keys.files, iv, uint64_t(offset), data.data(), size);
    if (!writeFileAt(h->fd, data.data(), size, offset)) return -EIO;
    std::lock_guard l(g->lock);
    Entry *e = g->index.findPhysical(h->physicalName);
    if (!e) return int(size);
    e->size = std::max<int64_t>(e->size, offset + int64_t(size));
    e->mtime = now();
    g->index.touch(e->path, Index::Content);
    g->lastWrite[h->physicalName] = now();
    g->lastWriteAny = now();
    h->wrote = true;
    markDirty();
    return int(size);
}

int vTruncate(const char *rawPath, off_t size, fuse_file_info *fi) {
    FuseTrace trace("truncate", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    std::string physicalName;
    {
        std::lock_guard l(g->lock);
        const Entry *e = fi ? g->index.findPhysical(reinterpret_cast<Handle *>(fi->fh)->physicalName) : g->index.find(path);
        if (!e) return -ENOENT;
        if (e->isDir) return -EISDIR;
        physicalName = e->physicalName;
    }
    const std::shared_ptr<std::mutex> fileLock = fileLockFor(physicalName);
    std::lock_guard fl(*fileLock);
    std::string iv;
    int64_t length;
    {
        std::lock_guard l(g->lock);
        const Entry *e = g->index.findPhysical(physicalName);
        if (!e) return -ENOENT;
        iv = e->iv;
        length = e->size;
    }
    const int fd = fi ? reinterpret_cast<Handle *>(fi->fh)->fd : openPhysical(physicalName, O_RDWR);
    if (fd < 0) return -EIO;
    int result = 0;
    std::string newIv;
    if (size == 0) {
        // A rewrite from scratch gets a fresh counter: the same keystream over new bytes would give
        // away the XOR of old and new, and the source may keep old revisions.
        if (::ftruncate(fd, 0) != 0) result = -EIO;
        else newIv = crypto::randomBytes(kIvSize);
    } else if (size < length) {
        if (::ftruncate(fd, size) != 0) result = -EIO;
    } else if (size > length) {
        if (!fillZeros(fd, iv, length, size)) result = -EIO;
    }
    if (!fi) {
        ::close(fd);
        if (!result) noteOutgoing(g->object(physicalName), int64_t(size));
    }
    if (result) return result;
    std::lock_guard l(g->lock);
    Entry *e = g->index.findPhysical(physicalName);
    if (!e) return 0;
    if (!newIv.empty()) e->iv = newIv;
    e->size = size;
    e->mtime = now();
    g->index.touch(e->path, Index::Content);
    g->lastWrite[e->physicalName] = now();
    if (fi) reinterpret_cast<Handle *>(fi->fh)->wrote = true;
    markDirty();
    return 0;
}

int vRelease(const char *tracePath, fuse_file_info *fi) {
    FuseTrace trace("release", tracePath);
    auto *h = reinterpret_cast<Handle *>(fi->fh);
    if (h->fd >= 0) ::close(h->fd);
    const bool write = h->kind == Kind::File && ((fi->flags & O_ACCMODE) != O_RDONLY || h->wrote);
    bool thumb = false;
    int64_t size = -1;
    {
        std::lock_guard l(g->lock);
        if (write) dropWriter(h->physicalName);
        if (h->wrote) {
            markDirty();
            if (Entry *e = g->index.findPhysical(h->physicalName)) {
                size = e->size;
                if (e->size > 0 && g->thumbnails) {
                    e->noThumb = false;
                    thumb = true;
                }
            }
        }
    }
    // Written and closed: on its way to the source.
    if (h->wrote && size >= 0) noteOutgoing(g->object(h->physicalName), size);
    if (thumb) queueThumbnail(h->physicalName);
    delete h;
    --g->openHandles;
    touchActivity();
    return 0;
}

int vFsync(const char *tracePath, int, fuse_file_info *) {
    FuseTrace trace("fsync", tracePath);
    std::lock_guard l(g->lock);
    g->changedAt = 0;
    g->wake.notify_all();
    return 0;
}

int vUnlink(const char *rawPath) {
    FuseTrace trace("unlink", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    if (!thumbOwner(path).empty()) return -EACCES;
    std::string physical;
    {
        std::lock_guard l(g->lock);
        const Entry *e = g->index.find(path);
        if (!e) return -ENOENT;
        if (e->isDir) return -EISDIR;
        physical = e->physicalName;
        g->index.remove(path);
        markDirty();
    }
    // In Google Drive, into its trash: as close to an undo as the vault gets.
    const std::string obj = g->object(physical);
    forgetOutgoing(obj);
    ::unlink(obj.c_str());
    return 0;
}

int vMkdir(const char *rawPath, mode_t) {
    FuseTrace trace("mkdir", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    if (!thumbOwner(path).empty()) return -EACCES;
    std::lock_guard l(g->lock);
    if (g->index.exists(path)) return -EEXIST;
    if (!g->index.isDir(Index::parentOf(path))) return -ENOENT;
    Entry e;
    e.path = path;
    e.isDir = true;
    e.mtime = now();
    g->index.insert(e);
    markDirty();
    return 0;
}

int vRmdir(const char *rawPath) {
    FuseTrace trace("rmdir", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    std::lock_guard l(g->lock);
    const Entry *e = g->index.find(path);
    if (!e) return -ENOENT;
    if (!e->isDir) return -ENOTDIR;
    if (path == "/") return -EBUSY;
    if (g->index.hasChildren(path)) return -ENOTEMPTY;
    g->index.remove(path);
    markDirty();
    return 0;
}

int vRename(const char *rawFrom, const char *rawTo, unsigned int flags) {
    FuseTrace trace("rename", rawFrom);
    touchActivity();
    const std::string from = Index::normalize(rawFrom);
    const std::string to = Index::normalize(rawTo);
    if (flags & RENAME_EXCHANGE) return -EINVAL;
    if (!thumbOwner(from).empty() || !thumbOwner(to).empty()) return -EACCES;
    std::string physical;
    {
        std::lock_guard l(g->lock);
        const Entry *src = g->index.find(from);
        if (!src) return -ENOENT;
        if (from == to) return 0;
        if (from == "/" || to.compare(0, from.size() + 1, from + '/') == 0) return -EINVAL;
        if (!g->index.isDir(Index::parentOf(to))) return -ENOENT;
        if (const Entry *dst = g->index.find(to)) {
            if (flags & RENAME_NOREPLACE) return -EEXIST;
            if (dst->isDir) {
                if (!src->isDir) return -EISDIR;
                if (g->index.hasChildren(to)) return -ENOTEMPTY;
            } else {
                if (src->isDir) return -ENOTDIR;
                physical = dst->physicalName;  // replaced: the old file's bytes go
            }
            g->index.remove(to);
        }
        g->index.rename(from, to);
        markDirty();
    }
    if (!physical.empty()) {
        forgetOutgoing(g->object(physical));
        ::unlink(g->object(physical).c_str());
    }
    return 0;
}

int vUtimens(const char *rawPath, const struct timespec tv[2], fuse_file_info *) {
    FuseTrace trace("utimens", rawPath);
    const std::string path = Index::normalize(rawPath);
    std::lock_guard l(g->lock);
    Entry *e = g->index.find(path);
    if (!e) return -ENOENT;
    const timespec &m = tv[1];
    if (m.tv_nsec == UTIME_OMIT) return 0;
    e->mtime = m.tv_nsec == UTIME_NOW ? now() : int64_t(m.tv_sec) * 1000 + m.tv_nsec / 1000000;
    g->index.touch(path, Index::Content);
    markDirty();
    return 0;
}

int vChmod(const char *rawPath, mode_t, fuse_file_info *) {
    FuseTrace trace("chmod", rawPath);
    std::lock_guard l(g->lock);
    return g->index.exists(Index::normalize(rawPath)) ? 0 : -ENOENT;
}

int vChown(const char *rawPath, uid_t, gid_t, fuse_file_info *) { return vChmod(rawPath, 0, nullptr); }

int vStatfs(const char *tracePath, struct statvfs *st) {
    FuseTrace trace("statfs", tracePath);
    if (::statvfs(g->opt.source.c_str(), st) != 0) return -errno;
    st->f_namemax = 255;
    return 0;
}

int vSetxattr(const char *rawPath, const char *name, const char *value, size_t size, int) {
    FuseTrace trace("setxattr", rawPath);
    touchActivity();
    const std::string path = Index::normalize(rawPath);
    std::string v(value, size);
    if (!std::strcmp(name, "user.myshell.vault.thumbnails")) {
        std::vector<std::string> targets;
        {
            std::lock_guard l(g->lock);
            const Entry *e = g->index.find(path);
            if (!e) return -ENOENT;
            std::vector<const Entry *> all = e->isDir ? g->index.descendants(path) : std::vector<const Entry *>{e};
            std::vector<std::string> retried;
            for (const Entry *c : all) {
                if (c->isDir || c->size == 0 || c->hasThumb()) continue;
                if (c->noThumb) retried.push_back(c->path);
                targets.push_back(c->physicalName);
            }
            for (const std::string &p : retried) {
                g->index.find(p)->noThumb = false;
                g->index.touch(p, Index::Thumbnail);
                markDirty();
            }
        }
        for (const std::string &t : targets) queueThumbnail(t);
        return 0;
    }
    if (!std::strcmp(name, "user.myshell.vault.check")) {
        {
            std::lock_guard l(g->checkMutex);
            g->checkNow = true;
        }
        g->checkWake.notify_all();
        return 0;
    }
    if (!std::strcmp(name, "user.myshell.vault.settings")) {
        size_t at = 0;
        while (at <= v.size()) {
            size_t end = v.find(';', at);
            if (end == std::string::npos) end = v.size();
            const std::string pair = v.substr(at, end - at);
            at = end + 1;
            const size_t eq = pair.find('=');
            auto trim = [](std::string s) {
                while (!s.empty() && isspace((unsigned char)s.front())) s.erase(s.begin());
                while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
                return s;
            };
            const std::string k = trim(pair.substr(0, eq));
            const std::string val = eq == std::string::npos ? std::string() : trim(pair.substr(eq + 1));
            if (k == "thumbnails") g->thumbnails = val == "1";
            else if (k == "idle") g->idleLock = std::atoi(val.c_str());
        }
        return 0;
    }
    if (!std::strcmp(name, "user.myshell.vault.password")) {
        // "<old>\0<new>": the old one has to be right. Argon2 twice: not under the lock.
        const size_t nul = v.find('\0');
        if (nul == std::string::npos || nul == v.size() - 1) {
            crypto::wipe(v);
            return -EINVAL;
        }
        std::string oldPw = v.substr(0, nul), newPw = v.substr(nul + 1);
        crypto::wipe(v);
        std::string header;
        {
            std::lock_guard l(g->lock);
            header = g->header;
        }
        Keys check;
        const bool right = openHeader(header, oldPw, &check) && check.vault == g->keys.vault;
        check.wipe();
        crypto::wipe(oldPw);
        if (!right) {
            crypto::wipe(newPw);
            return -EACCES;
        }
        const std::string fresh = rewrapHeader(g->keys, newPw);
        crypto::wipe(newPw);
        if (fresh.empty()) return -EIO;
        std::lock_guard l(g->lock);
        g->header = fresh;
        g->headerChanged = true;
        markDirty();
        g->changedAt = 0;
        return 0;
    }
    return -ENOTSUP;
}

std::map<std::string, std::string> attributesOf(const Entry &e) {
    std::map<std::string, std::string> out;
    if (e.isDir) return out;
    if (e.hasThumb()) out["user.myshell.vault.thumbnail"] = "1";
    if (e.thumb.valid() || e.hasThumb()) {
        cbor::Value m = e.thumb.toCbor(false);
        m.insert("poster", e.hasThumb());
        m.insert("story", e.story.valid() && e.thumb.story.valid());
        out["user.myshell.thumb"] = cbor::encode(m);
    }
    if (!e.thumb.hash.empty()) out["user.myshell.thumb.hash"] = e.thumb.hash;
    if (e.story.valid() && e.thumb.story.valid()) out["user.myshell.thumb.story"] = e.thumb.story.layoutString();
    if (e.thumb.valid())
        out["user.myshell.thumb.src"] = std::to_string(int(e.thumb.kind)) + ',' + std::to_string(e.thumb.srcW) + ',' +
                                        std::to_string(e.thumb.srcH) + ',' + std::to_string(e.thumb.durationMs) + ',' +
                                        std::to_string(e.thumb.pages);
    return out;
}

int vGetxattr(const char *rawPath, const char *name, char *value, size_t size) {
    FuseTrace trace("getxattr", rawPath);
    std::lock_guard l(g->lock);
    const Entry *e = g->index.find(Index::normalize(rawPath));
    if (!e) return -ENOENT;
    const auto attrs = attributesOf(*e);
    const auto it = attrs.find(name);
    if (it == attrs.end() || it->second.empty()) return -ENODATA;
    const std::string &v = it->second;
    if (size == 0) return int(v.size());
    if (size < v.size()) return -ERANGE;
    std::memcpy(value, v.data(), v.size());
    return int(v.size());
}

int vListxattr(const char *rawPath, char *list, size_t size) {
    FuseTrace trace("listxattr", rawPath);
    std::lock_guard l(g->lock);
    const Entry *e = g->index.find(Index::normalize(rawPath));
    if (!e) return -ENOENT;
    std::string names;
    for (const auto &[k, v] : attributesOf(*e)) names += k + '\0';
    if (size == 0) return int(names.size());
    if (size < names.size()) return -ERANGE;
    std::memcpy(list, names.data(), names.size());
    return int(names.size());
}

int vAccess(const char *rawPath, int) {
    FuseTrace trace("access", rawPath);
    const std::string path = Index::normalize(rawPath);
    std::lock_guard l(g->lock);
    const std::string owner = thumbOwner(path);
    return g->index.exists(owner.empty() ? path : owner) ? 0 : -ENOENT;
}

void *vInit(fuse_conn_info *, fuse_config *cfg) {
    cfg->use_ino = 0;
    cfg->nullpath_ok = 0;
    // Changes from other devices arrive in the index, not through the kernel: short caches.
    cfg->entry_timeout = 1.0;
    cfg->attr_timeout = 1.0;
    cfg->negative_timeout = 0;
    return nullptr;
}

// ── Starting up ──

void report(int fd, const std::string &line) {
    const std::string out = line + '\n';
    if (::write(fd, out.data(), out.size()) < 0) {}
    ::close(fd);
}

bool parseArgs(int argc, char **argv, Options *o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--source") o->source = next();
        else if (a == "--mountpoint") o->mountpoint = next();
        else if (a == "--state-dir") o->stateDir = next();
        else if (a == "--name") o->name = next();
        else if (a == "--create") o->create = true;
        else if (a == "--thumbnails") o->thumbnails = true;
        else if (a == "--idle-lock") o->idleLock = std::atoi(next().c_str());
        else if (a == "--check") o->check = true;
        else if (a == "--info") o->info = true;
        else if (a == "--drive-ids") next();  // v1's; nothing to do now
        else return false;
    }
    while (o->source.size() > 1 && o->source.back() == '/') o->source.pop_back();
    if (o->check || o->info) return !o->source.empty();
    return !o->source.empty() && !o->mountpoint.empty();
}

bool hasObjects(const std::string &source) {
    for (const char *sub : {"i", "t", "f"})
        if (!listDir(source + '/' + sub).empty()) return true;
    return false;
}

std::string msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
std::string msg(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    return buf;
}

// Unlocks (or makes) the vault into g; "" or "<code>: <message>". The index comes from this
// computer's copy or the source's, merged: the source's lags when an upload didn't finish (or the
// network drive wasn't there), and is brought up to date afterwards.
std::string openVault(std::string &password) {
    const std::string &source = g->opt.source;
    const bool sourceThere = isDirectory(source);
    bool remoteOk = false, localOk = false;
    const std::string remote = sourceThere ? readAll(g->masterPath(), &remoteOk) : std::string();
    const std::string local = g->opt.stateDir.empty() ? std::string() : readAll(g->localMaster(), &localOk);
    remoteOk = remoteOk && isV2(remote);
    localOk = localOk && isV2(local);
    const bool oldFormat = sourceThere && exists(source + '/' + kOldMetadataName);

    if (g->opt.create) {
        if (remoteOk) return msg("exists: There's already a vault in %s.", source.c_str());
        if (oldFormat) return msg("old: This folder holds a vault in the old format. Delete it from %s to make a new one.", where());
        if (sourceThere && hasObjects(source)) {
            return localOk ? std::string("damaged: This folder already has a vault whose index is missing; unlock it instead, "
                                         "and it will be mended.")
                           : std::string("damaged: This folder has a vault whose index (vault.enc) is missing. Restore it "
                                         "(a trash or version history) instead of making a new vault.");
        }
        for (const char *sub : {"", "/i", "/t", "/f"})
            if (!mkpath(source + sub)) return msg("io: Couldn't make the vault's folder in %s: %s.", where(), strerror(errno));
        g->header = newHeader(password, &g->keys);
        crypto::wipe(password);
        if (g->header.empty()) return "io: Couldn't set up the vault's encryption.";
        g->index.initEmpty();
        g->dirty = true;
        if (!saveIndex()) return "io: Couldn't write the new vault.";
        return {};
    }

    if (!remoteOk && !localOk) {
        if (!sourceThere)
            return g->place == Place::Local
                       ? msg("missing: The vault's folder (%s) isn't there.", source.c_str())
                       : msg("missing: The vault's folder (%s) isn't there: is %s connected?", source.c_str(), where());
        if (oldFormat)
            return "old: This is a vault in the old format, which this version can't open.";
        if (hasObjects(source))
            return msg("damaged: This vault's index (vault.enc) is missing from %s and there's no copy on this computer. "
                       "Look for it in a trash or version history.", where());
        return msg("missing: There's no vault in %s.", source.c_str());
    }

    struct Copy {
        bool unlocked = false, ok = false;
        Keys keys;
        Master master;
        Index index;
        std::unordered_map<std::string, std::string> byHash;
        std::string why;
    };
    std::string kdfWhy;
    auto open = [&](const std::string &bytes) {
        Copy c;
        std::string why;
        if (!openHeader(bytes.substr(0, kHeaderSize), password, &c.keys, &why)) {
            if (!why.empty()) kdfWhy = why;
            return c;
        }
        c.unlocked = true;
        g->keys = c.keys;  // loadPages reads with g's keys
        if (!openMaster(bytes, c.keys, &c.master)) c.why = "vault.enc is damaged";
        else c.ok = indexFrom(c.master, &c.index, &c.byHash, &c.why);
        return c;
    };
    Copy theirs = remoteOk ? open(remote) : Copy();
    Copy mine = localOk && local != remote ? open(local) : Copy();
    crypto::wipe(password);
    if (!kdfWhy.empty() && !theirs.unlocked && !mine.unlocked) {
        g->keys.wipe();
        return "io: " + kdfWhy;
    }
    if (remoteOk && !theirs.unlocked && mine.unlocked)
        return "password: The vault's password was changed on another device. Use the new one.";
    if (!theirs.unlocked && !mine.unlocked) {
        g->keys.wipe();
        return "password: That isn't the vault's password.";
    }
    if (!theirs.ok && !mine.ok) {
        g->keys.wipe();
        return "damaged: The vault's index can't be read: " + (theirs.unlocked ? theirs.why : mine.why) + ".";
    }
    if (theirs.unlocked && !theirs.ok) logf("%s's copy of the index can't be read (%s): using this computer's", where(), theirs.why.c_str());
    // Only this computer's copy: the source isn't there (a network drive not mounted) or behind.
    const bool fromLocal = !theirs.ok;
    if (fromLocal && !mine.unlocked) {
        // local == remote and remote unreadable: nothing else to go on
        g->keys.wipe();
        return "damaged: The vault's index can't be read: " + theirs.why + ".";
    }

    const Copy &base = theirs.ok ? theirs : mine;
    g->keys = base.keys;
    g->header = (theirs.ok ? remote : local).substr(0, kHeaderSize);
    g->master = base.master;
    g->packs = base.master.packs;
    g->pageByHash = base.byHash;
    g->index = base.index;
    if (theirs.ok && mine.ok) {
        g->index.merge(mine.index);
        for (const auto &[k, v] : mine.master.packs) g->packs[k] = v;
        for (const auto &[k, v] : mine.byHash) g->pageByHash[k] = v;
        g->master.generation = std::max(g->master.generation, mine.master.generation);
    }

    g->lastMeta = theirs.ok ? statOf(g->masterPath()) : Meta(-1, -1);
    if (!theirs.ok || !matchesLocked(theirs.master)) {
        logf("this computer has changes %s's copy lacks: updating it", where());
        for (const std::string &p : pageNamesOf(mine.master))
            if (!exists(g->object(p))) g->unpushedPages.insert(p);
        g->dirty = true;
        g->changedAt = 0;
    } else if (!g->opt.stateDir.empty() && (!localOk || remote != local)) {
        saveLocal(g->localMaster(), remote);
    }
    return {};
}

// ── --info, --check ──

int runInfo() {
    bool ok = false;
    const std::string master = readAll(g->masterPath(), &ok);
    if (!ok) {
        std::printf("no vault.enc in %s\n", g->opt.source.c_str());
        return 1;
    }
    KdfParams p;
    if (!isV2(master) || !headerParams(master, &p)) {
        std::printf("%s: not a v2 vault%s\n", g->masterPath().c_str(),
                    exists(g->opt.source + '/' + kOldMetadataName) ? " (an old v1 vault is here)" : "");
        return 1;
    }
    std::printf("v2 vault, Argon2id %u MiB, %u passes, %u lanes; vault.enc %zu bytes; place: %s\n", p.memKiB / 1024,
                p.iterations, p.lanes, master.size(), g->place == Place::Drive ? "Google Drive" : g->place == Place::Network ? "network drive" : "local folder");
    const std::string why = crypto::available();
    std::printf("cryptography here: %s\n", why.empty() ? "ready" : why.c_str());
    return 0;
}

// Opens everything with the password and writes nothing: the index's pages decoded and encoded
// again (they must come out byte for byte: pages are named by their hash), every file's copy and
// every pack looked for.
int runCheck(std::string &password) {
    bool ok = false;
    const std::string master = readAll(g->masterPath(), &ok);
    if (!ok || !isV2(master)) {
        std::printf("FAIL: no v2 vault.enc in %s\n", g->opt.source.c_str());
        return 1;
    }
    std::string why;
    const int64_t t0 = now();
    if (!openHeader(master.substr(0, kHeaderSize), password, &g->keys, &why)) {
        crypto::wipe(password);
        std::printf("FAIL: %s\n", why.empty() ? "that isn't the vault's password" : why.c_str());
        return 1;
    }
    crypto::wipe(password);
    std::printf("password: right (key derived in %.1f s)\n", double(now() - t0) / 1000);
    Master m;
    if (!openMaster(master, g->keys, &m)) {
        std::printf("FAIL: vault.enc's body doesn't decrypt\n");
        return 1;
    }
    std::printf("master: generation %llu, %zu folders, %zu packs\n", (unsigned long long)m.generation, m.folders.size(),
                m.packs.size());
    Index index;
    std::unordered_map<std::string, std::string> byHash;
    if (!indexFrom(m, &index, &byHash, &why)) {
        std::printf("FAIL: %s\n", why.c_str());
        return 1;
    }
    int files = 0, dirs = 0;
    int64_t bytes = 0;
    for (const auto &[path, e] : index.entries()) {
        if (e.isDir) ++dirs;
        else {
            ++files;
            bytes += e.size;
        }
    }
    std::printf("index: %d files (%.1f MB), %d folders, %zu tombstones\n", files, double(bytes) / 1e6, dirs,
                index.tombstones().size());
    // Encoded again: the same pages, by hash.
    const auto pages = index.toPages();
    size_t total = 0, same = 0;
    for (const auto &[folder, list] : pages)
        for (size_t i = 0; i < list.size(); ++i) {
            ++total;
            const auto h = byHash.find(sha256(list[i]));
            const auto names = m.folders.find(folder);
            if (h != byHash.end() && names != m.folders.end() && i < names->second.size() && names->second[i] == h->second) ++same;
        }
    std::printf("pages: %zu read, %zu written again here; %zu of them byte-identical\n", pageNamesOf(m).size(), total, same);
    int missing = 0, cut = 0, thumbsGone = 0;
    std::unordered_map<std::string, std::vector<DirItem>> buckets;
    for (const auto &[path, e] : index.entries()) {
        if (e.isDir) continue;
        const std::string b = e.physicalName.substr(5, 2);
        if (!buckets.count(b)) buckets[b] = listDir(g->opt.source + "/f/" + b);
        const auto &list = buckets[b];
        const auto it = std::find_if(list.begin(), list.end(), [&](const DirItem &d) { return d.name == e.physicalName; });
        if (it == list.end()) {
            if (++missing <= 5) std::printf("  missing: %s\n", path.c_str());
        } else if (it->size < e.size) {
            if (++cut <= 5) std::printf("  cut short: %s (%lld of %lld bytes)\n", path.c_str(), (long long)it->size, (long long)e.size);
        }
    }
    std::unordered_set<std::string> packsHave;
    for (const DirItem &d : listDir(g->opt.source + "/t")) packsHave.insert(d.name);
    for (const auto &[path, e] : index.entries())
        if ((e.poster.valid() && !packsHave.count(e.poster.pack)) || (e.story.valid() && !packsHave.count(e.story.pack))) ++thumbsGone;
    std::printf("objects: %d files missing, %d cut short, %d thumbnails' packs missing\n", missing, cut, thumbsGone);
    g->keys.wipe();
    const bool good = total == same && !missing && !cut;
    std::printf("%s\n", good ? "OK: this build reads and writes this vault as it is"
                             : total != same ? "NOTE: some pages would be written differently (a save renames them; nothing is lost)"
                                             : "NOTE: some files' encrypted copies aren't there");
    return good ? 0 : 1;
}

// ── One process a vault ──

// stateDir/lock, held while the process runs (lingering included). Unlocking again while the last
// one is still finishing its uploads stops that one first: they'd both write the same index.
int takeLock() {
    if (g->opt.stateDir.empty()) return -1;
    mkpath(g->opt.stateDir);
    const std::string path = g->opt.stateDir + "/lock";
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    for (int i = 0; i < 100; ++i) {
        if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
            const std::string pid = std::to_string(::getpid()) + "\n";
            if (::ftruncate(fd, 0) == 0 && ::pwrite(fd, pid.data(), pid.size(), 0) < 0) {}
            return fd;
        }
        if (i % 10 == 0) {
            char buf[32] = {};
            if (::pread(fd, buf, sizeof buf - 1, 0) > 0) {
                const int other = std::atoi(buf);
                // Only one that's lingering (status.json says it isn't mounted) is asked to go.
                const std::string st = readAll(g->opt.stateDir + "/status.json");
                if (other > 0 && other != ::getpid() && st.find("\"mounted\":false") != std::string::npos)
                    ::kill(other, SIGTERM);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    ::close(fd);
    return -2;
}

std::atomic<bool> lingerStop{false};
void onLingerSignal(int) { lingerStop = true; }

}  // namespace

int main(int argc, char *argv[]) {
    Vault vault;
    g = &vault;
    if (!parseArgs(argc, argv, &vault.opt)) {
        std::fprintf(stderr,
                     "usage: myshell-vault --source <folder> --mountpoint <dir> [--create] [--thumbnails] "
                     "[--idle-lock <min>] [--state-dir <dir>] [--name <name>] < password\n"
                     "       myshell-vault --check --source <folder> [--state-dir <dir>] < password\n"
                     "       myshell-vault --info --source <folder>\n");
        std::printf("error io: usage: myshell-vault --source <dir> --mountpoint <dir> [options] < password\n");
        return 2;
    }
    vault.place = placeOf(vault.opt.source);
    if (vault.opt.info) return runInfo();

    // The password, before anything else (one line on stdin).
    std::string password;
    for (char c; ::read(STDIN_FILENO, &c, 1) == 1 && c != '\n';) password += c;

    if (const std::string why = crypto::available(); !why.empty()) {
        crypto::wipe(password);
        std::printf("error io: %s\n", why.c_str());
        return 1;
    }
    if (vault.opt.check) {
        // Reads only: this computer's copies of pages are neither read nor written.
        vault.opt.stateDir.clear();
        return runCheck(password);
    }

    // Into the background straight away (before any thread): the parent waits for the child's
    // one-line verdict, prints it and exits.
    int pipeFds[2];
    if (::pipe(pipeFds) != 0) return 2;
    const pid_t pid = ::fork();
    if (pid < 0) return 2;
    if (pid > 0) {
        ::close(pipeFds[1]);
        crypto::wipe(password);
        std::string line;
        char buf[256];
        for (ssize_t n; (n = ::read(pipeFds[0], buf, sizeof buf)) > 0;) line.append(buf, size_t(n));
        if (line.empty()) line = "error io: The vault process quit.\n";
        if (::write(STDOUT_FILENO, line.data(), line.size()) < 0) {}
        return line.rfind("ok", 0) == 0 ? 0 : 1;
    }
    ::close(pipeFds[0]);
    ::setsid();
    const int status = pipeFds[1];

    vault.thumbnails = vault.opt.thumbnails;
    vault.idleLock = vault.opt.idleLock;
    vault.activity = now();

    const int lockFd = takeLock();
    if (lockFd == -2) {
        crypto::wipe(password);
        report(status, "error mount: This vault is open already.");
        return 1;
    }

    // stderr into the log from here (the verdict goes through the pipe).
    if (!vault.opt.stateDir.empty()) {
        mkpath(vault.opt.stateDir);
        const int log = ::open((vault.opt.stateDir + "/vault.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (log >= 0) {
            ::dup2(log, STDERR_FILENO);
            ::close(log);
        }
    }
    logf("unlocking %s (%s)", vault.opt.source.c_str(), where());

    if (const std::string err = openVault(password); !err.empty()) {
        logf("not unlocked: %s", err.c_str());
        report(status, "error " + err);
        return 1;
    }

    const int devnull = ::open("/dev/null", O_RDWR);
    ::dup2(devnull, STDIN_FILENO);
    ::dup2(devnull, STDOUT_FILENO);
    if (vault.opt.stateDir.empty()) ::dup2(devnull, STDERR_FILENO);

    fuse_operations ops = {};
    ops.getattr = vGetattr;
    ops.readdir = vReaddir;
    ops.open = vOpen;
    ops.create = vCreate;
    ops.read = vRead;
    ops.write = vWrite;
    ops.truncate = vTruncate;
    ops.release = vRelease;
    ops.fsync = vFsync;
    ops.unlink = vUnlink;
    ops.mkdir = vMkdir;
    ops.rmdir = vRmdir;
    ops.rename = vRename;
    ops.utimens = vUtimens;
    ops.chmod = vChmod;
    ops.chown = vChown;
    ops.statfs = vStatfs;
    ops.setxattr = vSetxattr;
    ops.getxattr = vGetxattr;
    ops.listxattr = vListxattr;
    ops.access = vAccess;
    ops.init = vInit;

    mkpath(vault.opt.mountpoint);
    std::string prog = "myshell-vault", o = "-o", mountOpts = "fsname=myshell-vault,subtype=myshell-vault,noatime";
    char *fuseArgv[] = {prog.data(), o.data(), mountOpts.data(), nullptr};
    fuse_args args = FUSE_ARGS_INIT(3, fuseArgv);
    fuse *fs = fuse_new(&args, &ops, sizeof ops, nullptr);
    if (!fs || fuse_mount(fs, vault.opt.mountpoint.c_str()) != 0) {
        report(status, "error mount: Couldn't open the vault as a folder (FUSE).");
        return 1;
    }
    fuse_set_signal_handlers(fuse_get_session(fs));
    vault.mounted = true;

    tray = std::make_unique<Tray>([] { openInFiles(); }, [] { std::thread(unmountSelf).detach(); });

    std::thread keeper(housekeeper);
    std::vector<std::thread> thumbs;
    if (!ThumbnailerClient::helperPath().empty()) {
        for (int i = 0; i < kThumbWorkers; ++i) thumbs.emplace_back(thumbnailWorker);
    } else if (vault.opt.thumbnails) {
        logf("no myshell-thumbnailer: files written in won't get thumbnails");
    }
    std::thread pack(packer);
    std::thread check(checker);
    std::thread report_(reporter);
    for (int i = 0; i < 2; ++i) std::thread(prefetchWorker, prefetch).detach();
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            reportStuckCalls();
        }
    }).detach();
    report(status, "ok");
    logf("unlocked at %s", vault.opt.mountpoint.c_str());

    fuse_loop_config *cfg = fuse_loop_cfg_create();
    fuse_loop_cfg_set_max_threads(cfg, 16);
    fuse_loop_mt(fs, cfg);
    fuse_loop_cfg_destroy(cfg);

    // Off the mount before anything else: a signal ends the loop with the mount still up and
    // nobody answering it, and whatever waits on it would wait for good.
    fuse_remove_signal_handlers(fuse_get_session(fs));
    fuse_unmount(fs);
    vault.mounted = false;
    logf("locked");

    // Unlocked no more: write what's left. Thumbnails being made are dropped; made ones are packed.
    vault.stopping = true;
    vault.wake.notify_all();
    vault.thumbWake.notify_all();
    {
        std::lock_guard l(prefetch->m);
        prefetch->stopping = true;
        prefetch->queue.clear();
    }
    prefetch->wake.notify_all();
    vault.checkWake.notify_all();
    keeper.join();
    for (std::thread &t : thumbs) t.join();
    pack.join();
    check.join();
    flushBatch();
    {
        std::lock_guard l(vault.lock);
        vault.changedAt = 0;
    }
    packFds.clear();
    saveIndex();
    // Nothing more is read or written in the clear: only the index's key is kept, to push it.
    crypto::wipe(vault.keys.files);
    crypto::wipe(vault.keys.thumbs);

    // Uploads still going (and an index not yet at the source): stay until they're done, the tray
    // saying so, the machine kept awake. A SIGTERM (logout, the next unlock) ends it.
    struct sigaction sa{};
    sa.sa_handler = onLingerSignal;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGHUP, &sa, nullptr);
    const int64_t lingerFrom = now();
    bool said = false;
    for (;;) {
        bool pushing;
        {
            std::lock_guard l(vault.lock);
            pushing = vault.dirty || vault.pushPending;
        }
        size_t going;
        {
            std::lock_guard l(vault.upMutex);
            going = vault.outgoing.size();
        }
        if ((!pushing && going == 0) || lingerStop || now() - lingerFrom > kLingerMaxMs) break;
        if (!said) {
            logf("finishing %zu uploads%s before quitting", going, pushing ? " and the index" : "");
            said = true;
        }
        if (pushing) {
            bool due;
            {
                std::lock_guard l(vault.lock);
                due = vault.dirty || now() >= vault.nextPush;
            }
            if (due) saveIndex();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    if (said) logf(lingerStop ? "stopped while finishing uploads" : "uploads done");

    reporterStop = true;
    report_.join();
    {
        Status s = currentStatus();
        writeStatus(s, false);
    }
    setHold(false);
    if (tray) tray->stop();
    vault.keys.wipe();
    fuse_destroy(fs);
    if (lockFd >= 0) ::close(lockFd);
    return 0;
}
