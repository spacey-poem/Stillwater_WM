#pragma once
// Filesystem calls the window's thread can't do without (list this folder, is it still there,
// how full is that disk), bounded: each runs on a thread of its own and is waited on for at
// most waitMs. One that overruns leaves its mount marked unresponsive (a USB disk mid-reset,
// ntfs-3g stuck behind a failed read, a FUSE daemon waiting on the network) and later calls
// there get their fallback at once, without a thread, until the stuck one comes back. A call
// into such a mount can't be interrupted (the thread is in D state), so the window doesn't
// make it: it would hang with it.
//
//   const bool there = fsguard::call(path, false, [=] { return std::filesystem::is_directory(path); });
//   fsguard::slowReads(path)  // a network mount, a vault or an archive: what a file is goes by its name
//   fsguard::stuck(path)      // a call there hasn't come back yet
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <thread>
#include <unordered_map>
#include <vector>

namespace stillwater::fsguard {

constexpr int kWaitMs = 1000;

struct Mount {
    std::string root;
    std::string type;    // "ext4", "fuse.myshell-drive", …
    std::string source;  // "/dev/sda3", …
};

// mountinfo's octal escapes ("\040" for a space)
inline std::string unescape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '7' && s[i + 2] >= '0' && s[i + 2] <= '7' &&
            s[i + 3] >= '0' && s[i + 3] <= '7') {
            out.push_back(char(((s[i + 1] - '0') << 6) | ((s[i + 2] - '0') << 3) | (s[i + 3] - '0')));
            i += 3;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

// Every mount, from /proc/self/mountinfo (no filesystem is asked anything); read again at most
// every half second, since the details pane and the places ask often
inline std::vector<Mount> mounts() {
    static std::mutex mu;
    static std::vector<Mount> cache;
    static auto readAt = std::chrono::steady_clock::time_point{};
    std::lock_guard l(mu);
    const auto now = std::chrono::steady_clock::now();
    if (readAt != std::chrono::steady_clock::time_point{} && now - readAt < std::chrono::milliseconds(500)) return cache;
    readAt = now;
    cache.clear();
    std::ifstream f("/proc/self/mountinfo");
    std::string line;
    while (std::getline(f, line)) {
        // id parent major:minor root mountpoint options [optional…] - type source super
        std::istringstream in(line);
        std::vector<std::string> fields;
        for (std::string w; in >> w;) fields.push_back(std::move(w));
        size_t dash = 0;
        for (size_t i = 0; i < fields.size(); ++i) if (fields[i] == "-") { dash = i; break; }
        if (fields.size() < 5 || dash == 0 || dash + 2 >= fields.size()) continue;
        cache.push_back({unescape(fields[4]), fields[dash + 1], unescape(fields[dash + 2])});
    }
    return cache;
}

// The mount path is on (the longest root it's under)
inline Mount mountFor(const std::string &path) {
    Mount best{"/", {}, {}};
    for (const Mount &m : mounts()) {
        const std::string &r = m.root;
        if (r == "/" && best.type.empty()) best = m;
        const std::string pre = r.back() == '/' ? r : r + "/";
        if (r.size() > best.root.size() && (path == r || path.compare(0, pre.size(), pre) == 0)) best = m;
    }
    return best;
}

inline std::string mountOf(const std::string &path) { return mountFor(path).root; }

inline bool isDrive(const std::string &path) {
    const Mount m = mountFor(path);
    return m.type == "fuse.myshell-drive" && path.size() > m.root.size();
}

inline bool isVault(const std::string &path) {
    const Mount m = mountFor(path);
    return m.type == "fuse.myshell-vault" && path.size() > m.root.size();
}

// On a network mount: every read is a round trip
inline bool remote(const std::string &path) {
    const std::string type = mountFor(path).type;
    for (const char *prefix : {"nfs", "cifs", "smb", "fuse.sshfs", "fuse.myshell-drive", "fuse.rclone", "fuse.gvfsd-fuse", "9p", "davfs",
                               "fuse.s3fs", "afs", "ceph"})
        if (type.rfind(prefix, 0) == 0) return true;
    return false;
}

// Reads there can take seconds: a network mount, or a vault or archive (decrypted or unpacked
// on the way, from Drive as often as not). What a file is, there, goes by its name.
inline bool slowReads(const std::string &path) {
    const std::string type = mountFor(path).type;
    return type == "fuse.myshell-vault" || type == "fuse.myshell-archive" || remote(path);
}

inline std::mutex &registryLock() {
    static std::mutex m;
    return m;
}
// Mount root -> calls there that overran and haven't returned
inline std::unordered_map<std::string, int> &overdue() {
    static std::unordered_map<std::string, int> h;
    return h;
}

inline bool stuckMount(const std::string &root) {
    std::lock_guard l(registryLock());
    auto it = overdue().find(root);
    return it != overdue().end() && it->second > 0;
}

inline bool stuck(const std::string &path) { return stuckMount(mountOf(path)); }

template <typename T, typename Fn>
T call(const std::string &path, T fallback, Fn fn, int waitMs = kWaitMs) {
    const std::string root = mountOf(path);
    if (stuckMount(root)) return fallback;
    struct State {
        std::mutex m;
        std::condition_variable cv;
        bool done = false, overran = false;
        T value{};
    };
    auto s = std::make_shared<State>();
    std::thread([s, fn, root]() mutable {
        T v = fn();
        bool overran;
        {
            std::lock_guard l(s->m);
            s->value = std::move(v);
            s->done = true;
            overran = s->overran;
        }
        s->cv.notify_all();
        if (overran) {
            std::lock_guard l(registryLock());
            if (--overdue()[root] <= 0) overdue().erase(root);
            std::fprintf(stderr, "fsguard: %s answering again\n", root.c_str());
        }
    }).detach();
    std::unique_lock l(s->m);
    if (s->cv.wait_for(l, std::chrono::milliseconds(waitMs), [&] { return s->done; })) return s->value;
    // Marked while still holding the call's lock, so its return (which unmarks) can't come between
    s->overran = true;
    {
        std::lock_guard rl(registryLock());
        ++overdue()[root];
    }
    l.unlock();
    std::fprintf(stderr, "fsguard: %s not answering (%s); left behind\n", root.c_str(), path.c_str());
    return fallback;
}

inline bool isDir(const std::string &path, int waitMs = 500) {
    if (path.empty() || stuck(path)) return false;
    if (!slowReads(path)) {
        std::error_code ec;
        return std::filesystem::is_directory(path, ec);
    }
    return call<bool>(path, false, [path] {
        std::error_code ec;
        return std::filesystem::is_directory(path, ec);
    }, waitMs);
}

inline bool statPath(const std::string &path, struct stat *st, bool followLinks = true, int waitMs = 500) {
    if (path.empty() || !st || stuck(path)) return false;
    if (!slowReads(path)) {
        return (followLinks ? ::stat(path.c_str(), st) : ::lstat(path.c_str(), st)) == 0;
    }
    struct Result {
        bool ok = false;
        struct stat st{};
    };
    Result res = call<Result>(path, Result{}, [path, followLinks] {
        Result r;
        r.ok = (followLinks ? ::stat(path.c_str(), &r.st) : ::lstat(path.c_str(), &r.st)) == 0;
        return r;
    }, waitMs);
    if (res.ok) *st = res.st;
    return res.ok;
}

inline std::string readXattr(const std::string &path, const char *name, int waitMs = 500) {
    if (path.empty() || !name || stuck(path)) return {};
    auto readFn = [path, attr = std::string(name)]() -> std::string {
        char buf[4096];
        const ssize_t n = ::getxattr(path.c_str(), attr.c_str(), buf, sizeof(buf) - 1);
        if (n <= 0) return {};
        return std::string(buf, size_t(n));
    };
    if (!slowReads(path)) return readFn();
    return call<std::string>(path, std::string{}, std::move(readFn), waitMs);
}

}  // namespace stillwater::fsguard
