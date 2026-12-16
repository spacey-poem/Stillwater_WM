// myshell-archive: an archive (zip, 7z, rar, tar and its compressed kinds,
// iso, comic books, ...) opened as a folder. Qt-free port of the MyShell
// repo's files/archive/main.cpp; same arguments, output and behaviour, so
// Files (tools/files-neo/archives.*) and the original Files both use it.
//
//   printf '%s\n' <passwords to try> | myshell-archive --archive <file>
//       --mountpoint <dir> --cache <dir> [--idle <minutes>] [--log <file>]
//
// Serves the archive as a FUSE filesystem at --mountpoint, so the Files
// window, its viewer and image stepping, thumbnails, copy/paste, drag and
// drop and every other app see an ordinary folder. 7-Zip (the 7z command)
// does the archive work, so whatever it opens opens here, encrypted zip,
// 7z and rar included.
//
// Reading: a file is extracted into --cache when it's opened — streamed,
// so reading starts while the rest is still coming (a video plays at once)
// — and served from there. Files packed into one solid block (7z, solid
// rar) come out together: one costs as much as all of them. The cache is
// emptied when the archive is closed, and trimmed while it's open.
//
// Writing (zip, 7z and plain tar on a writable disk; the rest mount
// read-only): changes are made in the cache and saved into the archive a
// moment after they stop — deletions and renames as 7-Zip's own, new and
// changed files added — so pasting in, cutting out, renaming and saving a
// file opened from the archive in another app all work.
//
// Passwords come on stdin, one per line, tried in order (Files sends the
// one kept for this archive, then others it knows); they go to 7-Zip on
// its stdin too, never on a command line (visible in /proc).
//
// Prints one line once mounted — "ok <n> rw|ro", n being which password
// line opened it (-1: none needed) — or "error <code>: <message>" (codes:
// password, open, mount, io), then runs on in the background. Closing is
// unmounting (fusermount3 -u), which saves what's left first; it also
// closes itself after --idle minutes unused.
//
// Status, as an extended attribute on the root:
//   user.myshell.archive.state = idle | pending | saving | error: <message>
// and setting user.myshell.archive.save (any value) saves at once.

#define FUSE_USE_VERSION 312
#include <fuse3/fuse.h>

#include "sevenzip.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace {

namespace fs = std::filesystem;
using Str = std::string;

constexpr int64_t kSaveDelayMs = 1500;
constexpr int64_t kCacheLimit = int64_t(1) << 30;  // clean extracted files kept, at most
constexpr int kMaxExtractions = 4;                 // 7z processes extracting at once
constexpr size_t kBatch = 200;                     // names per 7z command line

int64_t now() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void logLine(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::fputs("myshell-archive: ", stderr);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
    va_end(ap);
}

void wipe(Str &s) { std::fill(s.begin(), s.end(), '\0'); }
void mkpath(const Str &p) { std::error_code ec; fs::create_directories(p, ec); }
void removeAll(const Str &p) { std::error_code ec; fs::remove_all(p, ec); }
bool exists(const Str &p) { struct stat st; return ::lstat(p.c_str(), &st) == 0; }

struct Options {
    Str archive, mountpoint, cache, log;
    int idle = 20;
};

// One extraction under way: whoever needs its result waits here.
struct Job {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
    bool block = false;  // a solid block (several files, out together), not one file streamed
};

struct Node {
    bool isDir = false;
    int64_t size = 0;    // as listed; -1 = the archive doesn't say
    int64_t mtime = 0;   // ms
    Str arch;            // its name in the archive (after the changes logged so far); "" = only here
    int block = -1;      // the solid block it's packed in; -1 = on its own
    bool encrypted = false;
    bool dirty = false;  // changed here: saved into the archive with the next save
    enum Content { Absent, Extracting, Present } content = Absent;
    std::shared_ptr<Job> job;
    Str extractedAs;     // a block extraction's name for it (arch may change meanwhile)
    int opens = 0;
    int64_t lastUse = 0;
};

struct Handle {
    bool dir = false;         // a folder opened for listing (no fd)
    int fd = -1;
    Str path;                 // where it is now; "" once deleted
    bool writing = false;
    bool wrote = false;
    std::shared_ptr<Job> job; // streaming in when opened: reads wait for it (set once, at open)
};

// A pending change to the archive itself, in order.
struct Op {
    enum Kind { Delete, Rename } kind;
    std::vector<Str> names;  // Delete: names; Rename: old, new, old, new, ...
};

struct Archive {
    Options opt;
    Str sevenZip;
    Str source;          // what 7z reads: the archive, or a compressed tarball's tar in the cache
    Str cacheRoot;       // extracted and changed files, at their paths
    Str password;
    Str type;            // 7-Zip's: "zip", "7z", "Rar5", "tar", ...
    Str prefix;          // what every name in the archive starts with ("./" in some tars)
    bool readOnly = true;
    bool headersEncrypted = false;
    bool zipAes = true;
    bool solidStream = false;  // a solid rar: one stream, everything comes out together

    // Lock order: mutate, then archiveRW, then lock.
    std::shared_mutex mutate;     // shared: a change from a FUSE call; exclusive: a save or reload
    std::shared_mutex archiveRW;  // shared: 7z reading the archive; exclusive: 7z rewriting it
    std::mutex lock;              // the model below
    std::map<Str, Node> nodes;    // by path ("/", "/a", "/a/b.jpg"), sorted (renames walk a subtree)
    std::unordered_map<Str, std::set<Str>> kids;  // folder path -> names
    std::unordered_set<Handle *> handles;
    std::vector<Op> log;
    uint64_t gen = 0, savedGen = 0;  // changes made, and saved
    int64_t changedAt = 0;
    int writers = 0;
    Str error;
    bool saving = false;
    std::pair<int64_t, int64_t> archiveStat{-1, -1};  // the archive's (mtime, size) as last read or written

    std::atomic<int64_t> activity{0};
    std::atomic<int> openHandles{0};
    std::atomic<int> extracting{0};
    std::atomic<bool> stopping{false};
    std::atomic<bool> saveNow{false};
    std::mutex wakeMutex;
    std::condition_variable wake;
    std::mutex slotMutex;
    std::condition_variable slotFree;
    int slotsUsed = 0;
    std::atomic<uint64_t> tmpCounter{0};
};

Archive *g = nullptr;

void touch() { g->activity = now(); }

Str parentOf(const Str &path) {
    const size_t slash = path.rfind('/');
    return slash == Str::npos || slash == 0 ? Str("/") : path.substr(0, slash);
}
Str nameOf(const Str &path) { return path.substr(path.rfind('/') + 1); }
Str join(const Str &dir, const Str &name) { return dir == "/" ? "/" + name : dir + "/" + name; }
bool under(const Str &path, const Str &dir) { return path.size() > dir.size() + 1 && path.compare(0, dir.size() + 1, dir + "/") == 0; }
Str cacheFile(const Str &path) { return g->cacheRoot + path; }

std::pair<int64_t, int64_t> statArchive() {
    struct stat st;
    if (::stat(g->opt.archive.c_str(), &st) != 0) return {-1, -1};
    return {int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000, int64_t(st.st_size)};
}

// A program run to its end (fusermount3), or left to run on (notify-send: reaped by a thread)
int runProgram(const std::vector<Str> &args, bool wait) {
    std::vector<Str> a = args;
    std::vector<char *> argv;
    for (auto &s : a) argv.push_back(s.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) return -1;
    auto reap = [pid] { int st = 0; while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {} return WIFEXITED(st) ? WEXITSTATUS(st) : -1; };
    if (wait) return reap();
    std::thread(reap).detach();
    return 0;
}

int run7z(const std::vector<Str> &args, const Str &password, int outFd = -1, Str *err = nullptr, const Str &cwd = {}) {
    return sevenzip::run(g->sevenZip, args, password, outFd, err, cwd);
}

// ── The model (all under g->lock) ──

Node *find(const Str &path) {
    auto it = g->nodes.find(path);
    return it == g->nodes.end() ? nullptr : &it->second;
}

const std::set<Str> &kidsOf(const Str &path) {
    static const std::set<Str> none;
    auto it = g->kids.find(path);
    return it == g->kids.end() ? none : it->second;
}

void addNode(const Str &path, const Node &node) {
    g->nodes[path] = node;
    if (path != "/") g->kids[parentOf(path)].insert(nameOf(path));
}

void removeNode(const Str &path) {
    g->nodes.erase(path);
    g->kids.erase(path);
    auto it = g->kids.find(parentOf(path));
    if (it != g->kids.end()) it->second.erase(nameOf(path));
}

// Folders the archive implies (a/b/c.txt with no a/ of its own).
void ensureParents(const Str &path, int64_t mtime) {
    const Str parent = parentOf(path);
    if (g->nodes.count(parent)) return;
    ensureParents(parent, mtime);
    Node dir;
    dir.isDir = true;
    dir.mtime = mtime;
    dir.content = Node::Present;
    addNode(parent, dir);
}

void build(const sevenzip::Listing &listing) {
    g->nodes.clear();
    g->kids.clear();
    const int64_t archiveTime = statArchive().first;
    Node root;
    root.isDir = true;
    root.mtime = archiveTime;
    root.content = Node::Present;
    g->nodes["/"] = root;
    // A solid rar is one stream: any file in it costs all before it.
    const bool oneBlock = g->solidStream;
    for (const auto &e : listing.entries) {
        const Str path = sevenzip::pathFor(e.path);
        if (path.empty()) continue;
        ensureParents(path, archiveTime);
        Node n;
        if (Node *existing = find(path)) n = *existing;  // a folder seen first as implied
        n.isDir = e.isDir;
        n.size = e.isDir ? 0 : e.size;
        n.mtime = e.mtime > 0 ? e.mtime : archiveTime;
        n.arch = e.path;
        n.encrypted = e.encrypted;
        n.block = e.isDir ? -1 : (oneBlock ? 0 : e.block);
        n.content = e.isDir ? Node::Present : Node::Absent;
        if (find(path)) g->nodes[path] = n;
        else addNode(path, n);
    }
}

void changed() {
    ++g->gen;
    g->changedAt = now();
}

void logOp(Op::Kind kind, const std::vector<Str> &names) {
    if (names.empty()) return;
    if (!g->log.empty() && g->log.back().kind == kind) g->log.back().names.insert(g->log.back().names.end(), names.begin(), names.end());
    else g->log.push_back(Op{kind, names});
}

// ── Extracting ──

// One of kMaxExtractions slots: a folder of thumbnails opens files by the
// dozen, and each would be a 7z process.
struct Slot {
    Slot() {
        std::unique_lock<std::mutex> l(g->slotMutex);
        g->slotFree.wait(l, [] { return g->slotsUsed < kMaxExtractions; });
        ++g->slotsUsed;
    }
    ~Slot() {
        { std::lock_guard<std::mutex> l(g->slotMutex); --g->slotsUsed; }
        g->slotFree.notify_one();
    }
};

void finishJob(const std::shared_ptr<Job> &job, bool ok) {
    {
        std::lock_guard<std::mutex> l(job->m);
        job->done = true;
        job->ok = ok;
    }
    job->cv.notify_all();
}

// The nodes a job is for, wherever they are now (a rename may have moved
// them; a deletion, dropped them).
std::vector<Str> nodesOf(const std::shared_ptr<Job> &job) {
    std::vector<Str> out;
    for (const auto &[path, n] : g->nodes)
        if (n.job == job) out.push_back(path);
    return out;
}

void streamOne(std::shared_ptr<Job> job, Str name, int fd) {
    bool ok;
    Str err;
    {
        Slot slot;
        std::shared_lock<std::shared_mutex> reading(g->archiveRW);
        ok = sevenzip::succeeded(run7z({"e", "-so", "-spd", "-bsp0", "--", g->source, name}, g->password, fd, &err));
    }
    ::close(fd);
    if (!ok) logLine("couldn't extract %s: %s", name.c_str(), sevenzip::reason(err).c_str());
    {
        std::lock_guard<std::mutex> l(g->lock);
        for (const Str &path : nodesOf(job)) {
            Node &n = g->nodes[path];
            n.job.reset();
            n.content = ok ? Node::Present : Node::Absent;
            n.lastUse = now();
            if (!ok) ::unlink(cacheFile(path).c_str());
        }
    }
    finishJob(job, ok);
    --g->extracting;
}

void extractBlock(std::shared_ptr<Job> job, std::vector<Str> names) {
    const Str tmp = g->opt.cache + "/x" + std::to_string(++g->tmpCounter);
    mkpath(tmp);
    bool ok = true;
    Str err;
    {
        Slot slot;
        std::shared_lock<std::shared_mutex> reading(g->archiveRW);
        for (size_t i = 0; ok && i < names.size(); i += kBatch) {
            std::vector<Str> args{"x", "-y", "-spd", "-bsp0", "-bso0", "-o" + tmp, "--", g->source};
            args.insert(args.end(), names.begin() + long(i), names.begin() + long(std::min(names.size(), i + kBatch)));
            ok = sevenzip::succeeded(run7z(args, g->password, -1, &err));
        }
    }
    if (!ok) logLine("couldn't extract a block: %s", sevenzip::reason(err).c_str());
    {
        std::lock_guard<std::mutex> l(g->lock);
        for (const Str &path : nodesOf(job)) {
            Node &n = g->nodes[path];
            const Str from = tmp + sevenzip::pathFor(n.extractedAs);
            const Str to = cacheFile(path);
            mkpath(parentOf(to));
            const bool moved = ok && ::rename(from.c_str(), to.c_str()) == 0;
            n.job.reset();
            n.extractedAs.clear();
            n.content = moved ? Node::Present : Node::Absent;
            n.lastUse = now();
        }
    }
    removeAll(tmp);
    finishJob(job, ok);
    --g->extracting;
}

// Starts getting path's content out of the archive, unless it's on its way
// (under g->lock). Its job, or null when it's already here.
std::shared_ptr<Job> startExtraction(const Str &path, int *error) {
    Node *n = find(path);
    if (!n || n->isDir) { *error = n ? EISDIR : ENOENT; return nullptr; }
    if (n->content == Node::Present) return nullptr;
    if (n->content == Node::Extracting) return n->job;

    auto job = std::make_shared<Job>();
    const Str file = cacheFile(path);
    mkpath(parentOf(file));
    // Alone in its block (or in no block at all): streamed into its cache
    // file, which readers can open at once.
    std::vector<Str> block;
    if (n->block >= 0) {
        for (const auto &[p, b] : g->nodes)
            if (!b.isDir && b.block == n->block && b.content == Node::Absent && !b.arch.empty()) block.push_back(p);
    }
    ++g->extracting;
    if (block.size() <= 1) {
        const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) { --g->extracting; *error = errno; return nullptr; }
        n->content = Node::Extracting;
        n->job = job;
        std::thread(streamOne, job, n->arch, fd).detach();
        return job;
    }
    job->block = true;
    std::vector<Str> names;
    for (const Str &p : block) {
        Node &b = g->nodes[p];
        b.content = Node::Extracting;
        b.job = job;
        b.extractedAs = b.arch;
        names.push_back(b.arch);
    }
    std::thread(extractBlock, job, names).detach();
    return job;
}

void waitFor(const std::shared_ptr<Job> &job) {
    std::unique_lock<std::mutex> l(job->m);
    job->cv.wait(l, [&] { return job->done; });
}

// Brings path's whole content into the cache (empty: starts it empty
// instead), waiting for it. 0 or an errno. Takes g->lock itself.
int ensurePresent(const Str &path, bool empty) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        std::shared_ptr<Job> job;
        {
            std::lock_guard<std::mutex> l(g->lock);
            Node *n = find(path);
            if (!n) return ENOENT;
            if (n->isDir) return EISDIR;
            if (n->content == Node::Present) return 0;
            if (empty && n->content == Node::Absent) {
                const Str file = cacheFile(path);
                mkpath(parentOf(file));
                const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                if (fd < 0) return errno;
                ::close(fd);
                n->content = Node::Present;
                return 0;
            }
            int error = 0;
            job = startExtraction(path, &error);
            if (error) return error;
            if (!job) return 0;
        }
        waitFor(job);
        if (!job->ok) return EIO;
    }
    return EIO;
}

// ── Saving into the archive ──

void notifyFailure(const Str &message) {
    runProgram({"notify-send", "-a", "Files", "-i", "dialog-warning",
                "Couldn't save changes to “" + fs::path(g->opt.archive).filename().string() + "”", message}, false);
}

std::vector<Str> addSwitches() {
    std::vector<Str> out;
    if (g->password.empty()) return out;
    out.push_back("-p");
    if (g->type == "zip") out.push_back(g->zipAes ? "-mem=AES256" : "-mem=ZipCrypto");
    if (g->type == "7z" && g->headersEncrypted) out.push_back("-mhe=on");
    return out;
}

void reload(bool keepChanges);

// Writes the logged deletions and renames, then the new and changed files,
// into the archive. Everything that changes the model waits meanwhile
// (reads go on).
void save(bool force) {
    std::unique_lock<std::shared_mutex> frozen(g->mutate);
    std::vector<Op> ops;
    std::vector<Str> adds;
    uint64_t gen;
    {
        std::lock_guard<std::mutex> l(g->lock);
        if (g->gen == g->savedGen) return;
        // A file still being written: later (or now, if it's the last
        // chance — the archive is closing).
        if (g->writers > 0 && !force) return;
        ops = g->log;
        for (const auto &[path, n] : g->nodes) {
            if (!n.dirty || path == "/") continue;
            // A folder only when empty: one with files comes with them.
            if (n.isDir && !kidsOf(path).empty()) continue;
            adds.push_back(path.substr(1));
        }
        gen = g->gen;
        g->saving = true;
    }

    bool ok = true;
    Str err;
    {
        std::unique_lock<std::shared_mutex> writing(g->archiveRW);
        for (const Op &op : ops) {
            const size_t step = op.kind == Op::Rename ? kBatch * 2 : kBatch;
            for (size_t i = 0; ok && i < op.names.size(); i += step) {
                std::vector<Str> args{op.kind == Op::Delete ? "d" : "rn", "-spd", "-bsp0", "-bso0", "--", g->source};
                args.insert(args.end(), op.names.begin() + long(i), op.names.begin() + long(std::min(op.names.size(), i + step)));
                ok = sevenzip::succeeded(run7z(args, g->password, -1, &err));
            }
            if (!ok) break;
        }
        for (size_t i = 0; ok && i < adds.size(); i += kBatch) {
            std::vector<Str> args{"a", "-spd", "-bsp0", "-bso0"};
            for (auto &s : addSwitches()) args.push_back(s);
            args.push_back("--");
            args.push_back(g->source);
            for (size_t k = i; k < std::min(adds.size(), i + kBatch); ++k) args.push_back(g->prefix + adds[k]);
            ok = sevenzip::succeeded(run7z(args, g->password, -1, &err, g->cacheRoot));
        }
    }

    std::unique_lock<std::mutex> l(g->lock);
    g->saving = false;
    g->archiveStat = statArchive();
    if (ok) {
        g->log.clear();
        for (auto &[path, n] : g->nodes) {
            if (!n.dirty) continue;
            n.dirty = false;
            if (path != "/") n.arch = g->prefix + path.substr(1);
        }
        g->savedGen = gen;
        g->error.clear();
        if (!g->nodes.empty()) g->nodes["/"].mtime = g->archiveStat.first;
        logLine("saved (%zu deletions/renames, %zu files)", ops.size(), adds.size());
        return;
    }
    g->error = sevenzip::reason(err);
    logLine("save failed: %s", g->error.c_str());
    notifyFailure(g->error.empty() ? "7-Zip couldn't write the archive." : g->error);
    // What the archive really holds now, with this side's new and changed
    // files kept to try again; deletions and renames that didn't make it
    // show again.
    g->log.clear();
    l.unlock();
    reload(true);
}

// Re-reads the archive (changed by something else, or a save failed).
// keepChanges: files written here and not yet saved stay, to be saved.
void reload(bool keepChanges) {
    const sevenzip::Listing listing = sevenzip::list(g->sevenZip, g->source, g->password);
    std::lock_guard<std::mutex> l(g->lock);
    if (!sevenzip::succeeded(listing.code) && listing.entries.empty()) {
        logLine("couldn't re-read the archive: %s", sevenzip::reason(listing.err).c_str());
        return;
    }
    std::map<Str, Node> kept;
    for (const auto &[path, n] : g->nodes) {
        if (keepChanges && n.dirty && !n.isDir) { kept[path] = n; continue; }
        if (!n.isDir && n.content == Node::Present) ::unlink(cacheFile(path).c_str());
    }
    build(listing);
    for (const auto &[path, node] : kept) {
        ensureParents(path, now());
        Node n = node;
        if (Node *there = find(path)) n.arch = there->arch;
        else n.arch.clear();
        if (find(path)) g->nodes[path] = n;
        else addNode(path, n);
    }
    g->archiveStat = statArchive();
    if (kept.empty()) g->savedGen = g->gen;
    else changed();
}

// Clean extracted files beyond kCacheLimit go, least recently used first.
void trimCache() {
    std::lock_guard<std::mutex> l(g->lock);
    int64_t total = 0;
    std::vector<std::pair<int64_t, Str>> candidates;
    for (const auto &[path, n] : g->nodes) {
        if (n.isDir || n.dirty || n.content != Node::Present) continue;
        total += std::max<int64_t>(0, n.size);
        // Not one just extracted for an open() that's about to use it.
        if (n.opens == 0 && now() - n.lastUse > 5000) candidates.push_back({n.lastUse, path});
    }
    if (total <= kCacheLimit) return;
    std::sort(candidates.begin(), candidates.end());
    for (const auto &c : candidates) {
        if (total <= kCacheLimit * 3 / 4) break;
        Node &n = g->nodes[c.second];
        ::unlink(cacheFile(c.second).c_str());
        n.content = Node::Absent;
        total -= std::max<int64_t>(0, n.size);
    }
}

void housekeeper() {
    int64_t lastCheck = 0, lastTrim = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> l(g->wakeMutex);
            g->wake.wait_for(l, std::chrono::milliseconds(500));
        }
        if (g->stopping) return;
        const int64_t t = now();

        bool pending, due;
        {
            std::lock_guard<std::mutex> l(g->lock);
            pending = g->gen != g->savedGen;
            due = pending && !g->readOnly && g->writers == 0 && (g->saveNow || t - g->changedAt >= kSaveDelayMs);
        }
        if (due) {
            g->saveNow = false;
            save(false);
            continue;
        }

        // Changed by something else (another app, a sync): read it again,
        // unless there are changes of ours to save over it.
        if (t - lastCheck >= 2000) {
            lastCheck = t;
            bool stale;
            {
                std::lock_guard<std::mutex> l(g->lock);
                const auto st = statArchive();
                stale = !pending && st.first >= 0 && st != g->archiveStat && g->source == g->opt.archive;
            }
            if (stale) {
                logLine("the archive changed; reading it again");
                std::unique_lock<std::shared_mutex> frozen(g->mutate);
                std::unique_lock<std::shared_mutex> writing(g->archiveRW);
                reload(false);
            }
        }
        if (t - lastTrim >= 10000) {
            lastTrim = t;
            trimCache();
        }

        if (g->opt.idle > 0 && !pending && g->openHandles == 0 && g->extracting == 0
            && t - g->activity > int64_t(g->opt.idle) * 60 * 1000) {
            logLine("closing after %d idle minutes", g->opt.idle);
            // Ends fuse_loop_mt in main(), which does the rest.
            runProgram({"fusermount3", "-u", g->opt.mountpoint}, true);
            g->activity = now();
        }
    }
}

// ── The filesystem ──

Str pathArg(const char *raw) { return raw ? Str(raw) : Str(); }

void fillStat(const Node &n, const Str &path, struct stat *st) {
    std::memset(st, 0, sizeof(*st));
    st->st_uid = getuid();
    st->st_gid = getgid();
    // Like the archive itself: private if it's encrypted.
    const mode_t file = g->password.empty() ? 0644 : 0600, dir = g->password.empty() ? 0755 : 0700;
    st->st_mode = n.isDir ? S_IFDIR | dir : S_IFREG | file;
    st->st_nlink = n.isDir ? 2 : 1;
    int64_t size = std::max<int64_t>(0, n.size), mtime = n.mtime;
    if (!n.isDir && n.dirty) {
        struct stat c;
        if (::stat(cacheFile(path).c_str(), &c) == 0) {
            size = c.st_size;
            mtime = int64_t(c.st_mtim.tv_sec) * 1000 + c.st_mtim.tv_nsec / 1000000;
        }
    }
    st->st_size = n.isDir ? 0 : size;
    st->st_blksize = 128 * 1024;
    st->st_blocks = (st->st_size + 511) / 512;
    st->st_mtim.tv_sec = st->st_atim.tv_sec = st->st_ctim.tv_sec = time_t(mtime / 1000);
    st->st_mtim.tv_nsec = st->st_atim.tv_nsec = st->st_ctim.tv_nsec = long(mtime % 1000) * 1000000;
}

int aGetattr(const char *rawPath, struct stat *st, fuse_file_info *fi) {
    touch();
    if (!rawPath && fi) {
        // By handle: what the model says while it has a path — never the
        // cache file's size, which is short while it's streaming in (the
        // kernel would take that for the end of the file).
        const auto *h = reinterpret_cast<Handle *>(fi->fh);
        std::lock_guard<std::mutex> l(g->lock);
        if (h->path.empty()) {
            if (::fstat(h->fd, st) != 0) return -errno;
            st->st_mode = S_IFREG | (st->st_mode & 0777);
            return 0;
        }
        const Node *n = find(h->path);
        if (!n) return -ENOENT;
        fillStat(*n, h->path, st);
        return 0;
    }
    const Str path = pathArg(rawPath);
    std::lock_guard<std::mutex> l(g->lock);
    const Node *n = find(path);
    if (!n) return -ENOENT;
    fillStat(*n, path, st);
    return 0;
}

// The folder's path is kept on its handle: with nullpath_ok, readdir()
// gets none of its own.
int aOpendir(const char *rawPath, fuse_file_info *fi) {
    touch();
    const Str path = pathArg(rawPath);
    std::lock_guard<std::mutex> l(g->lock);
    const Node *n = find(path);
    if (!n) return -ENOENT;
    if (!n->isDir) return -ENOTDIR;
    auto *h = new Handle;
    h->dir = true;
    h->path = path;
    g->handles.insert(h);
    fi->fh = reinterpret_cast<uint64_t>(h);
    return 0;
}

int aReleasedir(const char *, fuse_file_info *fi) {
    auto *h = reinterpret_cast<Handle *>(fi->fh);
    {
        std::lock_guard<std::mutex> l(g->lock);
        g->handles.erase(h);
    }
    delete h;
    return 0;
}

int aReaddir(const char *rawPath, void *buf, fuse_fill_dir_t fill, off_t, fuse_file_info *fi, fuse_readdir_flags flags) {
    touch();
    const Str path = rawPath ? pathArg(rawPath) : reinterpret_cast<Handle *>(fi->fh)->path;
    std::lock_guard<std::mutex> l(g->lock);
    const Node *dir = find(path);
    if (!dir) return -ENOENT;
    if (!dir->isDir) return -ENOTDIR;
    fill(buf, ".", nullptr, 0, fuse_fill_dir_flags(0));
    fill(buf, "..", nullptr, 0, fuse_fill_dir_flags(0));
    const bool plus = flags & FUSE_READDIR_PLUS;
    for (const Str &name : kidsOf(path)) {
        const Str child = join(path, name);
        const Node *n = find(child);
        if (!n) continue;
        struct stat st;
        fillStat(*n, child, &st);
        fill(buf, name.c_str(), &st, 0, plus ? FUSE_FILL_DIR_PLUS : fuse_fill_dir_flags(0));
    }
    return 0;
}

int openHandle(const Str &path, int flags, bool writing, std::shared_ptr<Job> job, fuse_file_info *fi) {
    int oflags = O_CLOEXEC | (writing ? O_RDWR : O_RDONLY);
    if (writing && (flags & O_APPEND)) oflags |= O_APPEND;
    const int fd = ::open(cacheFile(path).c_str(), oflags);
    if (fd < 0) return -errno;
    auto *h = new Handle;
    h->fd = fd;
    h->path = path;
    h->writing = writing;
    h->job = std::move(job);
    Node &n = g->nodes[path];
    ++n.opens;
    n.lastUse = now();
    if (writing) ++g->writers;
    g->handles.insert(h);
    ++g->openHandles;
    fi->fh = reinterpret_cast<uint64_t>(h);
    // Size unknown (some stream formats): read to the end, whatever the kernel thinks it is.
    fi->direct_io = n.size < 0 && !n.dirty;
    return 0;
}

void markDirty(const Str &path) {
    Node *n = find(path);
    if (!n || n->dirty) return;
    n->dirty = true;
    changed();
}

int aOpen(const char *rawPath, fuse_file_info *fi) {
    touch();
    const Str path = pathArg(rawPath);
    const bool writing = (fi->flags & O_ACCMODE) != O_RDONLY;
    if (writing) {
        if (g->readOnly) return -EROFS;
        std::shared_lock<std::shared_mutex> changing(g->mutate);
        const bool trunc = fi->flags & O_TRUNC;
        if (const int e = ensurePresent(path, trunc)) return -e;
        std::lock_guard<std::mutex> l(g->lock);
        if (!find(path)) return -ENOENT;
        if (trunc) {
            if (::truncate(cacheFile(path).c_str(), 0) != 0) return -errno;
            markDirty(path);
        }
        const int r = openHandle(path, fi->flags, true, nullptr, fi);
        if (r == 0 && trunc) reinterpret_cast<Handle *>(fi->fh)->wrote = true;
        return r;
    }

    for (int attempt = 0; attempt < 3; ++attempt) {
        std::shared_ptr<Job> job;
        {
            std::lock_guard<std::mutex> l(g->lock);
            int error = 0;
            job = startExtraction(path, &error);
            if (error) return -error;
            // Here already, or streaming in (readers wait in read()).
            if (!job || !job->block) return openHandle(path, fi->flags, false, job, fi);
        }
        // Coming out with the rest of its block.
        waitFor(job);
        if (!job->ok) return -EIO;
    }
    return -EIO;
}

int aCreate(const char *rawPath, mode_t, fuse_file_info *fi) {
    touch();
    if (g->readOnly) return -EROFS;
    const Str path = pathArg(rawPath);
    std::shared_lock<std::shared_mutex> changing(g->mutate);
    std::lock_guard<std::mutex> l(g->lock);
    const Node *parent = find(parentOf(path));
    if (!parent) return -ENOENT;
    if (!parent->isDir) return -ENOTDIR;
    Node *existing = find(path);
    if (existing && existing->isDir) return -EISDIR;
    const Str file = cacheFile(path);
    mkpath(parentOf(file));
    const int fd = ::open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    ::close(fd);
    if (existing) {
        existing->content = Node::Present;
        existing->job.reset();
    } else {
        Node n;
        n.mtime = now();
        n.content = Node::Present;
        addNode(path, n);
    }
    markDirty(path);
    const int r = openHandle(path, fi->flags, true, nullptr, fi);
    if (r == 0) reinterpret_cast<Handle *>(fi->fh)->wrote = true;
    return r;
}

int aRead(const char *, char *buf, size_t size, off_t offset, fuse_file_info *fi) {
    touch();
    const auto *h = reinterpret_cast<Handle *>(fi->fh);
    // Still streaming in: wait until it has got this far (or finished).
    // The kernel reads one handle from several threads at once (read-
    // ahead): h->job is set once, at open, and only ever read.
    if (const std::shared_ptr<Job> &job = h->job) {
        const int64_t want = int64_t(offset) + int64_t(size);
        std::unique_lock<std::mutex> l(job->m);
        while (!job->done) {
            struct stat st;
            if (::fstat(h->fd, &st) == 0 && st.st_size >= want) break;
            job->cv.wait_for(l, std::chrono::milliseconds(20));
        }
        if (job->done && !job->ok) return -EIO;
    }
    const ssize_t n = ::pread(h->fd, buf, size, offset);
    return n < 0 ? -errno : int(n);
}

int aWrite(const char *, const char *buf, size_t size, off_t offset, fuse_file_info *fi) {
    touch();
    auto *h = reinterpret_cast<Handle *>(fi->fh);
    if (!h->writing) return -EBADF;
    const ssize_t n = ::pwrite(h->fd, buf, size, offset);
    if (n < 0) return -errno;
    if (!h->wrote) {
        h->wrote = true;
        std::lock_guard<std::mutex> l(g->lock);
        if (!h->path.empty()) markDirty(h->path);
    }
    return int(n);
}

int aTruncate(const char *rawPath, off_t size, fuse_file_info *fi) {
    touch();
    if (g->readOnly) return -EROFS;
    if (fi) {
        auto *h = reinterpret_cast<Handle *>(fi->fh);
        if (::ftruncate(h->fd, size) != 0) return -errno;
        h->wrote = true;
        std::lock_guard<std::mutex> l(g->lock);
        if (!h->path.empty()) markDirty(h->path);
        return 0;
    }
    const Str path = pathArg(rawPath);
    std::shared_lock<std::shared_mutex> changing(g->mutate);
    if (const int e = ensurePresent(path, size == 0)) return -e;
    std::lock_guard<std::mutex> l(g->lock);
    if (!find(path)) return -ENOENT;
    if (::truncate(cacheFile(path).c_str(), size) != 0) return -errno;
    markDirty(path);
    return 0;
}

int aRelease(const char *, fuse_file_info *fi) {
    auto *h = reinterpret_cast<Handle *>(fi->fh);
    {
        std::lock_guard<std::mutex> l(g->lock);
        if (h->writing) {
            --g->writers;
            // The save waits for things to go quiet from here.
            if (h->wrote) g->changedAt = now();
        }
        if (Node *n = h->path.empty() ? nullptr : find(h->path)) {
            --n->opens;
            n->lastUse = now();
        }
        g->handles.erase(h);
    }
    ::close(h->fd);
    delete h;
    --g->openHandles;
    touch();
    return 0;
}

int aFsync(const char *, int, fuse_file_info *) { return 0; }

int aUnlink(const char *rawPath) {
    touch();
    const Str path = pathArg(rawPath);
    std::shared_lock<std::shared_mutex> changing(g->mutate);
    std::lock_guard<std::mutex> l(g->lock);
    const Node *n = find(path);
    if (!n) return -ENOENT;
    if (n->isDir) return -EISDIR;
    if (!n->arch.empty()) logOp(Op::Delete, {n->arch});
    removeNode(path);
    ::unlink(cacheFile(path).c_str());
    for (Handle *h : g->handles)
        if (h->path == path) h->path.clear();
    changed();
    return 0;
}

int aMkdir(const char *rawPath, mode_t) {
    touch();
    if (g->readOnly) return -EROFS;
    const Str path = pathArg(rawPath);
    // A trash in the archive would keep deleted files in it (Files deletes
    // there for good, after asking).
    if (parentOf(path) == "/" && nameOf(path).rfind(".Trash", 0) == 0) return -EPERM;
    std::shared_lock<std::shared_mutex> changing(g->mutate);
    std::lock_guard<std::mutex> l(g->lock);
    if (find(path)) return -EEXIST;
    const Node *parent = find(parentOf(path));
    if (!parent) return -ENOENT;
    if (!parent->isDir) return -ENOTDIR;
    Node n;
    n.isDir = true;
    n.mtime = now();
    n.content = Node::Present;
    n.dirty = true;
    addNode(path, n);
    mkpath(cacheFile(path));
    changed();
    return 0;
}

int aRmdir(const char *rawPath) {
    touch();
    const Str path = pathArg(rawPath);
    if (path == "/") return -EBUSY;
    std::shared_lock<std::shared_mutex> changing(g->mutate);
    std::lock_guard<std::mutex> l(g->lock);
    const Node *n = find(path);
    if (!n) return -ENOENT;
    if (!n->isDir) return -ENOTDIR;
    if (!kidsOf(path).empty()) return -ENOTEMPTY;
    if (!n->arch.empty()) logOp(Op::Delete, {n->arch});
    removeNode(path);
    ::rmdir(cacheFile(path).c_str());
    changed();
    return 0;
}

int depth(const Str &p) { return int(std::count(p.begin(), p.end(), '/')); }

int aRename(const char *rawFrom, const char *rawTo, unsigned int flags) {
    touch();
    if (flags & RENAME_EXCHANGE) return -EINVAL;
    const Str from = pathArg(rawFrom), to = pathArg(rawTo);
    if (from == to) return 0;
    if (under(to, from)) return -EINVAL;
    std::shared_lock<std::shared_mutex> changing(g->mutate);
    std::lock_guard<std::mutex> l(g->lock);
    const Node *src = find(from);
    if (!src) return -ENOENT;
    const Node *toParent = find(parentOf(to));
    if (!toParent) return -ENOENT;
    if (!toParent->isDir) return -ENOTDIR;
    if (const Node *dst = find(to)) {
        if (flags & RENAME_NOREPLACE) return -EEXIST;
        if (dst->isDir != src->isDir) return dst->isDir ? -EISDIR : -ENOTDIR;
        if (dst->isDir && !kidsOf(to).empty()) return -ENOTEMPTY;
        // Replaced (how apps save: write a temporary file, rename it over).
        if (!dst->arch.empty()) logOp(Op::Delete, {dst->arch});
        const Str file = cacheFile(to);
        if (dst->isDir) ::rmdir(file.c_str()); else ::unlink(file.c_str());
        for (Handle *h : g->handles)
            if (h->path == to) h->path.clear();
        removeNode(to);
    }

    // The node and everything under it, moved — and renamed in the archive
    // (7-Zip's rn), deepest first so a folder's own entry goes last.
    std::vector<Str> moving{from};
    for (auto it = g->nodes.lower_bound(from + "/"); it != g->nodes.end() && under(it->first, from); ++it)
        moving.push_back(it->first);
    std::stable_sort(moving.begin(), moving.end(), [](const Str &a, const Str &b) { return depth(a) > depth(b); });
    std::vector<Str> pairs;
    std::vector<std::pair<Str, Node>> moved;
    for (const Str &oldPath : moving) {
        Node n = g->nodes[oldPath];
        const Str newPath = to + oldPath.substr(from.size());
        if (!n.arch.empty()) {
            const Str newArch = g->prefix + newPath.substr(1);
            pairs.push_back(n.arch);
            pairs.push_back(newArch);
            n.arch = newArch;
        }
        moved.push_back({newPath, n});
    }
    logOp(Op::Rename, pairs);
    const auto oldKids = g->kids;
    for (const Str &oldPath : moving) removeNode(oldPath);
    for (const auto &m : moved) addNode(m.first, m.second);
    for (const Str &oldPath : moving) {
        auto k = oldKids.find(oldPath);
        if (k != oldKids.end()) g->kids[to + oldPath.substr(from.size())].insert(k->second.begin(), k->second.end());
    }

    const Str cacheFrom = cacheFile(from), cacheTo = cacheFile(to);
    if (exists(cacheFrom)) {
        mkpath(parentOf(cacheTo));
        ::rename(cacheFrom.c_str(), cacheTo.c_str());
    }
    for (Handle *h : g->handles) {
        if (h->path == from) h->path = to;
        else if (under(h->path, from)) h->path = to + h->path.substr(from.size());
    }
    if (Node *dir = find(parentOf(to))) dir->mtime = now();
    changed();
    return 0;
}

int aUtimens(const char *rawPath, const struct timespec tv[2], fuse_file_info *fi) {
    touch();
    Str path;
    if (fi) {
        auto *h = reinterpret_cast<Handle *>(fi->fh);
        if (h->writing) ::futimens(h->fd, tv);
        path = h->path;
    } else {
        path = pathArg(rawPath);
    }
    std::lock_guard<std::mutex> l(g->lock);
    Node *n = find(path);
    if (!n) return fi ? 0 : -ENOENT;
    // Only a file changed here takes a new time: it's saved with it.
    // (An untouched file keeps the archive's; it isn't rewritten for this.)
    if (!n->dirty) return 0;
    if (!n->isDir && !fi) ::utimensat(AT_FDCWD, cacheFile(path).c_str(), tv, 0);
    if (tv && tv[1].tv_nsec != UTIME_OMIT)
        n->mtime = tv[1].tv_nsec == UTIME_NOW ? now() : int64_t(tv[1].tv_sec) * 1000 + tv[1].tv_nsec / 1000000;
    return 0;
}

int aChmod(const char *, mode_t, fuse_file_info *) { return 0; }
int aChown(const char *, uid_t, gid_t, fuse_file_info *) { return 0; }

int aStatfs(const char *, struct statvfs *st) {
    return ::statvfs(g->opt.cache.c_str(), st) == 0 ? 0 : -errno;
}

int aSetxattr(const char *rawPath, const char *name, const char *, size_t, int) {
    if (pathArg(rawPath) == "/" && std::strcmp(name, "user.myshell.archive.save") == 0) {
        g->saveNow = true;
        g->wake.notify_all();
        return 0;
    }
    return -ENOTSUP;
}

int aGetxattr(const char *rawPath, const char *name, char *value, size_t size) {
    if (pathArg(rawPath) != "/" || std::strcmp(name, "user.myshell.archive.state") != 0) return -ENODATA;
    Str state;
    {
        std::lock_guard<std::mutex> l(g->lock);
        state = g->saving ? Str("saving")
              : !g->error.empty() ? "error: " + g->error
              : Str(g->gen != g->savedGen ? "pending" : "idle");
    }
    if (size == 0) return int(state.size());
    if (size < state.size()) return -ERANGE;
    std::memcpy(value, state.data(), state.size());
    return int(state.size());
}

int aListxattr(const char *, char *, size_t) { return 0; }

int aAccess(const char *rawPath, int) {
    std::lock_guard<std::mutex> l(g->lock);
    return find(pathArg(rawPath)) ? 0 : -ENOENT;
}

void *aInit(fuse_conn_info *, fuse_config *cfg) {
    cfg->use_ino = 0;
    // Reads and writes go by handle; a deleted file still open has no path.
    cfg->nullpath_ok = 1;
    // Deleting an open file deletes it (no ".fuse_hidden" renames into the archive).
    cfg->hard_remove = 1;
    cfg->entry_timeout = 1.0;
    cfg->attr_timeout = 1.0;
    cfg->negative_timeout = 0;
    return nullptr;
}

// ── Opening ──

void report(int fd, const Str &line) {
    const Str out = line + "\n";
    if (::write(fd, out.data(), out.size()) < 0) {}
    ::close(fd);
}

bool parseArgs(int argc, char **argv, Options *o) {
    for (int i = 1; i < argc; ++i) {
        const Str a = argv[i];
        auto next = [&]() { return i + 1 < argc ? Str(argv[++i]) : Str(); };
        if (a == "--archive") o->archive = next();
        else if (a == "--mountpoint") o->mountpoint = next();
        else if (a == "--cache") o->cache = next();
        else if (a == "--log") o->log = next();
        else if (a == "--idle") o->idle = std::atoi(next().c_str());
        else return false;
    }
    return !o->archive.empty() && !o->mountpoint.empty() && !o->cache.empty();
}

// Lists the archive, finding the password among the candidates if it
// needs one; "" or "<code>: <message>". *used: the candidate that worked.
Str openArchive(const std::vector<Str> &candidates, int *used, sevenzip::Listing *listing) {
    *used = -1;
    *listing = sevenzip::list(g->sevenZip, g->source, {});
    if (sevenzip::isPasswordError(listing->err)) {
        // Even the names are encrypted (7z -mhe, rar -hp).
        g->headersEncrypted = true;
        bool found = false;
        for (size_t i = 0; i < candidates.size() && !found; ++i) {
            sevenzip::Listing attempt = sevenzip::list(g->sevenZip, g->source, candidates[i]);
            if (sevenzip::isPasswordError(attempt.err)) continue;
            *listing = std::move(attempt);
            g->password = candidates[i];
            *used = int(i);
            found = true;
        }
        if (!found) return "password: This archive needs its password.";
    }
    if (!sevenzip::succeeded(listing->code) && listing->entries.empty()) {
        const Str why = sevenzip::reason(listing->err);
        if (why.find("Can not open the file as archive") != Str::npos || why.find("Cannot open the file as archive") != Str::npos)
            return "open: Files can't open this kind of archive, or it's damaged.";
        return "open: " + (why.empty() ? Str("7-Zip couldn't read the archive.") : why);
    }

    // Names in the clear, contents not: try the candidates on the smallest
    // encrypted file.
    if (g->password.empty()) {
        const sevenzip::Entry *smallest = nullptr;
        for (const auto &e : listing->entries)
            if (e.encrypted && !e.isDir && (!smallest || e.size < smallest->size)) smallest = &e;
        if (smallest) {
            bool found = false;
            for (size_t i = 0; i < candidates.size() && !found; ++i) {
                Str err;
                const int code = run7z({"t", "-spd", "-bsp0", "-bso0", "--", g->source, smallest->path}, candidates[i], -1, &err);
                if (!sevenzip::succeeded(code)) continue;
                g->password = candidates[i];
                *used = int(i);
                found = true;
            }
            if (!found) return "password: This archive needs its password.";
        }
    }
    return {};
}

}  // namespace

int main(int argc, char *argv[]) {
    // The passwords to try, before anything else (a line each on stdin).
    std::vector<Str> candidates;
    {
        Str all;
        char buf[4096];
        for (ssize_t n; (n = ::read(STDIN_FILENO, buf, sizeof buf)) > 0;) all.append(buf, size_t(n));
        size_t at = 0;
        while (at < all.size()) {
            size_t nl = all.find('\n', at);
            if (nl == Str::npos) nl = all.size();
            Str line = all.substr(at, nl - at);
            at = nl + 1;
            if (!line.empty() && std::find(candidates.begin(), candidates.end(), line) == candidates.end()) candidates.push_back(line);
            wipe(line);
        }
        wipe(all);
    }

    // Into the background: the parent passes on the child's one-line
    // verdict and exits.
    int pipeFds[2];
    if (::pipe(pipeFds) != 0) return 2;
    const pid_t pid = ::fork();
    if (pid < 0) return 2;
    if (pid > 0) {
        ::close(pipeFds[1]);
        Str line;
        char buf[256];
        for (ssize_t n; (n = ::read(pipeFds[0], buf, sizeof buf)) > 0;) line.append(buf, size_t(n));
        if (line.empty()) line = "error io: The archive process quit.\n";
        if (::write(STDOUT_FILENO, line.data(), line.size()) < 0) {}
        return line.rfind("ok", 0) == 0 ? 0 : 1;
    }
    ::close(pipeFds[0]);
    ::setsid();
    ::signal(SIGPIPE, SIG_IGN);
    const int status = pipeFds[1];

    static Archive archive;
    g = &archive;
    auto failed = [&](const Str &line, int code) {
        for (auto &c : candidates) wipe(c);
        report(status, line);
        return code;
    };
    if (!parseArgs(argc, argv, &archive.opt))
        return failed("error io: usage: myshell-archive --archive <file> --mountpoint <dir> --cache <dir> < passwords", 2);
    archive.sevenZip = sevenzip::find();
    if (archive.sevenZip.empty()) return failed("error io: 7-Zip isn't installed (the 7zip package).", 1);

    removeAll(archive.opt.cache);
    archive.cacheRoot = archive.opt.cache + "/files";
    std::error_code ec;
    fs::create_directories(archive.cacheRoot, ec);
    if (ec) return failed("error io: Couldn't make the archive's cache folder.", 1);
    ::chmod(archive.opt.cache.c_str(), 0700);
    archive.source = archive.opt.archive;

    int used = -1;
    sevenzip::Listing listing;
    if (const Str err = openArchive(candidates, &used, &listing); !err.empty()) {
        removeAll(archive.opt.cache);
        return failed("error " + err, 1);
    }
    for (auto &c : candidates) wipe(c);
    archive.type = listing.props.count("Type") ? listing.props["Type"] : Str();

    // A compressed tarball: unpacked once into the cache (only its outer
    // layer: a plain tar, which 7-Zip reads file by file), and read-only.
    bool compressedTar = false;
    if (sevenzip::isCompressedTar(listing)) {
        const Str tar = archive.opt.cache + "/source.tar";
        const int fd = ::open(tar.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        Str err;
        if (fd < 0 || !sevenzip::succeeded(run7z({"e", "-so", "-bsp0", "--", archive.source}, archive.password, fd, &err))) {
            if (fd >= 0) ::close(fd);
            removeAll(archive.opt.cache);
            report(status, "error open: Couldn't unpack the archive: " + sevenzip::reason(err));
            return 1;
        }
        ::close(fd);
        archive.source = tar;
        listing = sevenzip::list(archive.sevenZip, archive.source, archive.password);
        archive.type = listing.props.count("Type") ? listing.props["Type"] : Str();
        compressedTar = true;
    }

    // The names' common "./" (some tars): new names get it too.
    if (!listing.entries.empty()
        && std::all_of(listing.entries.begin(), listing.entries.end(),
                       [](const sevenzip::Entry &e) { return e.path.rfind("./", 0) == 0 || e.path == "."; }))
        archive.prefix = "./";
    for (const auto &e : listing.entries)
        if (e.encrypted && !e.method.empty()) { archive.zipAes = e.method.find("AES") != Str::npos; break; }

    // A solid rar is one stream: getting any file out means unpacking
    // everything before it, so they come out together.
    auto lower = [](Str s) { for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; };
    archive.solidStream = listing.props.count("Solid") && listing.props["Solid"] == "+" && lower(archive.type).rfind("rar", 0) == 0;

    // Writable: what 7-Zip can update in place, on a disk Files can write.
    const Str name = fs::path(archive.opt.archive).filename().string();
    const Str folder = fs::path(archive.opt.archive).parent_path().string();
    static const std::regex volume(R"(\.(\d{3}|part\d+\.rar)$)", std::regex::icase);
    const bool splitVolume = std::regex_search(name, volume) || listing.props.count("Volumes");
    archive.readOnly = compressedTar || splitVolume
                    || !(archive.type == "zip" || archive.type == "7z" || archive.type == "tar")
                    || ::access(archive.opt.archive.c_str(), W_OK) != 0
                    || ::access((folder.empty() ? Str(".") : folder).c_str(), W_OK) != 0;

    {
        std::lock_guard<std::mutex> l(archive.lock);
        build(listing);
        archive.archiveStat = statArchive();
    }
    archive.activity = now();

    // stdio from here: /dev/null, and the log.
    const int devnull = ::open("/dev/null", O_RDWR);
    ::dup2(devnull, STDIN_FILENO);
    ::dup2(devnull, STDOUT_FILENO);
    const int log = archive.opt.log.empty() ? -1 : ::open(archive.opt.log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    ::dup2(log >= 0 ? log : devnull, STDERR_FILENO);

    fuse_operations ops = {};
    ops.getattr = aGetattr;
    ops.opendir = aOpendir;
    ops.readdir = aReaddir;
    ops.releasedir = aReleasedir;
    ops.open = aOpen;
    ops.create = aCreate;
    ops.read = aRead;
    ops.write = aWrite;
    ops.truncate = aTruncate;
    ops.release = aRelease;
    ops.fsync = aFsync;
    ops.unlink = aUnlink;
    ops.mkdir = aMkdir;
    ops.rmdir = aRmdir;
    ops.rename = aRename;
    ops.utimens = aUtimens;
    ops.chmod = aChmod;
    ops.chown = aChown;
    ops.statfs = aStatfs;
    ops.setxattr = aSetxattr;
    ops.getxattr = aGetxattr;
    ops.listxattr = aListxattr;
    ops.access = aAccess;
    ops.init = aInit;

    mkpath(archive.opt.mountpoint);
    Str prog = "myshell-archive", o = "-o";
    Str mountOpts = "fsname=myshell-archive,subtype=myshell-archive,noatime";
    if (archive.readOnly) mountOpts += ",ro";
    char *fuseArgv[] = {prog.data(), o.data(), mountOpts.data(), nullptr};
    fuse_args args = FUSE_ARGS_INIT(3, fuseArgv);
    fuse *fsys = fuse_new(&args, &ops, sizeof ops, nullptr);
    if (!fsys || fuse_mount(fsys, archive.opt.mountpoint.c_str()) != 0) {
        removeAll(archive.opt.cache);
        report(status, "error mount: Couldn't open the archive as a folder (FUSE).");
        return 1;
    }
    fuse_set_signal_handlers(fuse_get_session(fsys));

    std::thread keeper(housekeeper);
    report(status, "ok " + std::to_string(used) + (archive.readOnly ? " ro" : " rw"));
    logLine("opened %s (%s, %zu entries, %s)", archive.opt.archive.c_str(), archive.type.c_str(), listing.entries.size(),
            archive.readOnly ? "read-only" : "writable");

    fuse_loop_config *cfg = fuse_loop_cfg_create();
    fuse_loop_cfg_set_max_threads(cfg, 16);
    fuse_loop_mt(fsys, cfg);
    fuse_loop_cfg_destroy(cfg);

    // Off the mount first: a signal ends the loop with the mount still up
    // and nobody answering it, and whatever waits on it would wait
    // unkillably through the saving below. Unmounting fails those calls.
    fuse_remove_signal_handlers(fuse_get_session(fsys));
    fuse_unmount(fsys);

    // Closed: save what's left, and leave nothing extracted behind.
    archive.stopping = true;
    archive.wake.notify_all();
    keeper.join();
    if (!archive.readOnly) save(true);
    while (archive.extracting > 0) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    wipe(archive.password);
    fuse_destroy(fsys);
    removeAll(archive.opt.cache);
    return 0;
}
