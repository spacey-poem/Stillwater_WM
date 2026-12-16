#include "loop.hpp"
#include "util.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>

#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>

namespace settingsd {

Loop::Loop() {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGCHLD);
    sigaddset(&set, SIGHUP);
    sigprocmask(SIG_BLOCK, &set, nullptr);
    std::signal(SIGPIPE, SIG_IGN);
    sigFd_ = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
    if (sigFd_ >= 0) watch(sigFd_, POLLIN, [this](short) { onSignal(); });
}

Loop::~Loop() {
    if (sigFd_ >= 0) ::close(sigFd_);
}

int Loop::watch(int fd, short events, std::function<void(short)> fn) {
    const int id = nextWatch_++;
    watches_[id] = Watch{fd, events, std::move(fn)};
    return id;
}

void Loop::modify(int id, short events) {
    if (auto it = watches_.find(id); it != watches_.end()) it->second.events = events;
}

void Loop::unwatch(int id) {
    if (auto it = watches_.find(id); it != watches_.end()) it->second.dead = true;
}

uint64_t Loop::timer(int64_t delayMs, Fn fn, int64_t repeatMs) {
    const uint64_t id = nextTimer_++;
    timers_[id] = Timer{monoMs() + std::max<int64_t>(0, delayMs), repeatMs, std::move(fn)};
    return id;
}

void Loop::cancel(uint64_t id) { timers_.erase(id); }

void Loop::child(pid_t pid, std::function<void(int)> fn) {
    if (pid > 0) children_[pid] = std::move(fn);
}

void Loop::prePoll(std::function<int64_t()> fn) { prePoll_.push_back(std::move(fn)); }

void Loop::quit(int code) {
    quit_ = true;
    code_ = code;
}

void Loop::onSignal() {
    signalfd_siginfo si{};
    bool chld = false;
    while (::read(sigFd_, &si, sizeof si) == sizeof si) {
        if (si.ssi_signo == SIGCHLD) chld = true;
        else if (si.ssi_signo == SIGHUP) { if (hangup_) hangup_(); }
        else quit(0);
    }
    if (chld) reap();
}

void Loop::reap() {
    int status = 0;
    pid_t pid;
    while ((pid = ::waitpid(-1, &status, WNOHANG)) > 0) {
        auto it = children_.find(pid);
        if (it == children_.end()) continue;
        auto fn = std::move(it->second);
        children_.erase(it);
        if (fn) fn(status);
    }
}

int Loop::run() {
    std::vector<pollfd> fds;
    std::vector<int> ids;
    while (!quit_) {
        int64_t timeout = -1;
        for (auto &fn : prePoll_) {
            const int64_t t = fn();
            if (t >= 0 && (timeout < 0 || t < timeout)) timeout = t;
        }
        if (quit_) break;
        const int64_t now = monoMs();
        for (const auto &[id, t] : timers_) {
            const int64_t left = std::max<int64_t>(0, t.due - now);
            if (timeout < 0 || left < timeout) timeout = left;
        }

        for (auto it = watches_.begin(); it != watches_.end();)
            it = it->second.dead ? watches_.erase(it) : std::next(it);
        fds.clear();
        ids.clear();
        for (const auto &[id, w] : watches_) {
            fds.push_back(pollfd{w.fd, w.events, 0});
            ids.push_back(id);
        }
        const int n = ::poll(fds.data(), fds.size(), timeout < 0 ? -1 : int(std::min<int64_t>(timeout, 1 << 30)));
        if (n < 0 && errno != EINTR) {
            std::perror("settingsd: poll");
            return 1;
        }
        for (size_t i = 0; n > 0 && i < fds.size() && !quit_; ++i) {
            if (!fds[i].revents) continue;
            auto it = watches_.find(ids[i]);
            if (it == watches_.end() || it->second.dead) continue;
            auto fn = it->second.fn;  // a copy: the callback may unwatch itself
            fn(fds[i].revents);
        }

        const int64_t after = monoMs();
        std::vector<uint64_t> due;
        for (const auto &[id, t] : timers_)
            if (t.due <= after) due.push_back(id);
        for (uint64_t id : due) {
            if (quit_) break;
            auto it = timers_.find(id);
            if (it == timers_.end()) continue;  // cancelled by an earlier one
            Fn fn = it->second.fn;
            if (it->second.repeat > 0) it->second.due = after + it->second.repeat;
            else timers_.erase(it);
            fn();
        }
    }
    return code_;
}

}  // namespace settingsd
