// The request loop of the root daemons whose socket any local program can open (userswitchd,
// storaged). Requests are read side by side, so a client that connects and says nothing holds up
// nobody; they are answered one at a time (the daemons' state has one thread), the account served
// longest ago first, so one account's flood costs another at most the request being answered.
#pragma once

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <list>
#include <map>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace serve {

struct Limits {
    size_t maxBytes = 8192;  // of one request
    bool untilEof = false;   // a request ends with the client's half (else with its first line)
    int readMs = 5000;       // to say it in
    size_t perUid = 8;       // open at once: one more puts out that account's oldest
    size_t total = 256;      // more than this many (root aside) are turned away
};

inline long long nowMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

// `known(uid)`: false hands the connection to `handle` at once, unread, to refuse. `handle(fd,
// request)`: the request whole, or longer than maxBytes. `tick()`: every round, 5 s apart at most.
template <class Known, class Handle, class Tick>
void loop(int listenFd, const volatile sig_atomic_t &stop, const Limits &lim, Known known, Handle handle, Tick tick) {
    struct Conn {
        int fd;
        uid_t uid;
        long long until;
        bool whole = false;
        std::string in;
    };
    std::list<Conn> conns;  // the oldest first
    std::map<uid_t, unsigned long long> served;
    unsigned long long turn = 0;
    auto wipe = [](std::string &s) {
        if (!s.empty()) explicit_bzero(s.data(), s.size());
        s.clear();
    };
    auto drop = [&](typename std::list<Conn>::iterator c) {
        wipe(c->in);
        // Not only close(): a child being forked meanwhile may hold a copy.
        shutdown(c->fd, SHUT_RDWR);
        close(c->fd);
        return conns.erase(c);
    };
    fcntl(listenFd, F_SETFL, fcntl(listenFd, F_GETFL) | O_NONBLOCK);

    while (!stop) {
        std::vector<pollfd> fds{{listenFd, POLLIN, 0}};
        long long wait = 5000;
        const long long before = nowMs();
        for (const Conn &c : conns) {
            fds.push_back({c.whole ? -1 : c.fd, POLLIN, 0});
            wait = std::min(wait, c.whole ? 0 : std::max(0LL, c.until - before));
        }
        const int n = poll(fds.data(), fds.size(), int(wait));
        tick();
        if (n < 0) continue;

        size_t i = 1;
        for (auto c = conns.begin(); c != conns.end(); ++i) {
            if (c->whole) {
                ++c;
                continue;
            }
            bool gone = false;
            while (fds[i].revents && !c->whole && !gone) {
                char buf[4096];
                const ssize_t r = read(c->fd, buf, sizeof buf);
                if (r < 0 && errno == EINTR) continue;
                if (r < 0 && errno == EAGAIN) break;
                if (r <= 0) {
                    if (r == 0 && lim.untilEof) c->whole = true;
                    else gone = true;
                    break;
                }
                if (c->in.size() + size_t(r) > c->in.capacity()) {  // no copy of a password left behind
                    std::string bigger;
                    bigger.reserve(2 * (c->in.size() + size_t(r)));
                    bigger = c->in;
                    wipe(c->in);
                    c->in.swap(bigger);
                }
                c->in.append(buf, size_t(r));
                explicit_bzero(buf, sizeof buf);
                if (c->in.size() > lim.maxBytes || (!lim.untilEof && c->in.find('\n') != std::string::npos)) c->whole = true;
            }
            if (gone || (!c->whole && nowMs() >= c->until)) c = drop(c);
            else ++c;
        }

        while (fds[0].revents & POLLIN) {
            const int fd = accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (fd < 0) break;
            ucred who{};
            socklen_t len = sizeof who;
            if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &len) != 0 || (conns.size() >= lim.total && who.uid != 0)) {
                close(fd);
                continue;
            }
            if (!known(who.uid)) {
                std::string none;
                handle(fd, none);
                close(fd);
                continue;
            }
            size_t theirs = 0;
            auto oldest = conns.end();
            for (auto c = conns.begin(); c != conns.end(); ++c) {
                if (c->uid != who.uid || c->whole) continue;
                if (theirs++ == 0) oldest = c;
            }
            if (who.uid != 0 && theirs >= lim.perUid) drop(oldest);
            conns.push_back({fd, who.uid, nowMs() + lim.readMs, false, {}});
            conns.back().in.reserve(4096);
        }

        auto next = conns.end();
        for (auto c = conns.begin(); c != conns.end(); ++c)
            if (c->whole && (next == conns.end() || served[c->uid] < served[next->uid])) next = c;
        if (next != conns.end()) {
            served[next->uid] = ++turn;
            fcntl(next->fd, F_SETFL, fcntl(next->fd, F_GETFL) & ~O_NONBLOCK);
            const timeval tv{5, 0};
            setsockopt(next->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            handle(next->fd, next->in);
            drop(next);
        }
    }
    while (!conns.empty()) drop(conns.begin());
}

}  // namespace serve
