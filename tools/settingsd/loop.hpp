// The daemon's one thread: poll(2) over watched fds, monotonic timers,
// child exits (SIGCHLD) and quit signals (SIGINT/SIGTERM) through a
// signalfd, and pre-poll hooks (the sd-bus connections flush and say what
// they wait for there). Worker threads hand results back through an
// eventfd they watch here; nothing else is thread-safe.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include <poll.h>
#include <sys/types.h>

namespace settingsd {

class Loop {
public:
    using Fn = std::function<void()>;

    Loop();
    ~Loop();
    Loop(const Loop &) = delete;
    Loop &operator=(const Loop &) = delete;

    // fn(revents) while `fd` has `events`. An id for unwatch/modify;
    // both are safe from inside a callback.
    int watch(int fd, short events, std::function<void(short)> fn);
    void modify(int id, short events);
    void unwatch(int id);

    // fn after delayMs, then every repeatMs (0: once). Safe to cancel from
    // inside its own callback.
    uint64_t timer(int64_t delayMs, Fn fn, int64_t repeatMs = 0);
    void cancel(uint64_t id);
    bool active(uint64_t id) const { return timers_.count(id) != 0; }

    // fn(wait status) when `pid` exits; children nobody asked about are reaped too.
    void child(pid_t pid, std::function<void(int)> fn);

    // Runs before every poll; returns a timeout in ms it needs (-1: none).
    void prePoll(std::function<int64_t()> fn);

    // SIGHUP's handler (the store re-reads its files).
    void onHangup(Fn fn) { hangup_ = std::move(fn); }

    int run();  // until quit(); the exit code
    void quit(int code = 0);

private:
    struct Watch {
        int fd;
        short events;
        std::function<void(short)> fn;
        bool dead = false;
    };
    struct Timer {
        int64_t due, repeat;
        Fn fn;
    };
    void onSignal();
    void reap();

    int sigFd_ = -1;
    int nextWatch_ = 1;
    uint64_t nextTimer_ = 1;
    std::map<int, Watch> watches_;
    std::map<uint64_t, Timer> timers_;
    std::map<pid_t, std::function<void(int)>> children_;
    std::vector<std::function<int64_t()>> prePoll_;
    Fn hangup_;
    bool quit_ = false;
    int code_ = 0;
};

}  // namespace settingsd
