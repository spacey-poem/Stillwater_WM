// Filesystem calls still running, for a FUSE daemon (myshell-vault): one that takes longer than kStuckMs is
// logged while it's still stuck (the process calling it is in D state by then, and nothing else
// would say which call, on which path, on which thread), and again when it finally returns.
//
//   int dRead(const char *path, ...) { FuseTrace t("read", path); ... }
//   reportStuckCalls(); // every second or so, from a thread of its own

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>

#include <sys/syscall.h>
#include <unistd.h>

namespace fusetrace {

constexpr int64_t kStuckMs = 10 * 1000;

struct Call {
    const char *op;
    std::string path;
    long tid;
    int64_t start;
    bool reported = false;
};

inline std::mutex mutex;
inline std::unordered_map<uint64_t, Call> calls;
inline std::atomic<uint64_t> nextId{1};

inline int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace fusetrace

class FuseTrace {
public:
    FuseTrace(const char *op, const char *path) : id_(fusetrace::nextId++) {
        std::lock_guard<std::mutex> l(fusetrace::mutex);
        fusetrace::calls.emplace(id_, fusetrace::Call{op, path ? path : "", long(::syscall(SYS_gettid)),
                                                      fusetrace::nowMs()});
    }
    ~FuseTrace() {
        std::lock_guard<std::mutex> l(fusetrace::mutex);
        const auto it = fusetrace::calls.find(id_);
        if (it == fusetrace::calls.end()) return;
        const fusetrace::Call &c = it->second;
        if (c.reported)
            fprintf(stderr, "fuse: %s %s (thread %ld) returned after %.1f s\n", c.op, c.path.c_str(), c.tid,
                    double(fusetrace::nowMs() - c.start) / 1000);
        fusetrace::calls.erase(it);
    }
    FuseTrace(const FuseTrace &) = delete;
    FuseTrace &operator=(const FuseTrace &) = delete;

private:
    uint64_t id_;
};

inline void reportStuckCalls() {
    const int64_t t = fusetrace::nowMs();
    std::lock_guard<std::mutex> l(fusetrace::mutex);
    for (auto &[id, c] : fusetrace::calls) {
        if (c.reported || t - c.start < fusetrace::kStuckMs) continue;
        c.reported = true;
        fprintf(stderr, "fuse: %s %s (thread %ld) stuck for %.1f s\n", c.op, c.path.c_str(), c.tid,
                double(t - c.start) / 1000);
    }
}
