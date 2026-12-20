#include "plugins/oauth_listener.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <string_view>

namespace files::cloud {
namespace {

using Clock = std::chrono::steady_clock;

int msLeft(Clock::time_point until) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
    return int(std::max<long long>(0, ms));
}

enum class Wait { Ready, TimedOut, Stopped };
Wait waitFor(int fd, int stopFd, Clock::time_point until) {
    for (;;) {
        pollfd p[2] = {{fd, POLLIN, 0}, {stopFd, POLLIN, 0}};
        const int n = ::poll(p, 2, msLeft(until));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? Wait::TimedOut : Wait::Stopped;
        return p[1].revents ? Wait::Stopped : Wait::Ready;
    }
}

void answer(int fd, const char *status, const char *title, const char *text) {
    const std::string r = std::string("HTTP/1.1 ") + status +
                          "\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
                          "<!DOCTYPE html><html><body style=\"font-family:sans-serif;padding:40px;text-align:center\"><h2>" +
                          title + "</h2><p>" + text + "</p></body></html>";
    (void)!::send(fd, r.data(), r.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
}

}  // namespace

uint16_t OAuthListener::start(std::function<void()> done, std::string &why, Limits limits) {
    stop();
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof addr;
    const int stopFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd < 0 || stopFd < 0 || ::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0 || ::listen(fd, 8) != 0 ||
        ::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &len) != 0) {
        if (fd >= 0) ::close(fd);
        if (stopFd >= 0) ::close(stopFd);
        why = "could not listen on 127.0.0.1";
        return 0;
    }
    {
        std::lock_guard lk(mu_);
        state_ = State::Waiting;
        text_.clear();
    }
    stopFd_ = stopFd;
    thread_ = std::thread([this, fd, stopFd, limits, done = std::move(done)] { run(fd, stopFd, limits, done); });
    return ntohs(addr.sin_port);
}

void OAuthListener::stop() {
    if (stopFd_ >= 0) {
        const uint64_t one = 1;
        (void)!::write(stopFd_, &one, sizeof one);
    }
    if (thread_.joinable()) thread_.join();
    if (stopFd_ >= 0) ::close(stopFd_);
    stopFd_ = -1;
    std::lock_guard lk(mu_);
    state_ = State::Idle;
    text_.clear();
}

OAuthListener::State OAuthListener::poll(std::string &text) {
    std::lock_guard lk(mu_);
    const State s = state_;
    if (s == State::Done || s == State::Failed) {
        text = std::move(text_);
        text_.clear();
        state_ = State::Idle;
    }
    return s;
}

void OAuthListener::finish(State s, std::string text) {
    std::lock_guard lk(mu_);
    state_ = s;
    text_ = std::move(text);
}

void OAuthListener::run(int listenFd, int stopFd, Limits limits, std::function<void()> done) {
    const auto end = Clock::now() + std::chrono::milliseconds(limits.totalMs);
    bool answered = false;
    while (!answered) {
        const Wait w = waitFor(listenFd, stopFd, end);
        if (w == Wait::Stopped) break;
        if (w == Wait::TimedOut) {
            finish(State::Failed, "the sign-in wasn't finished in time");
            answered = true;
            break;
        }
        const int c = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (c < 0) continue;
        const auto clientEnd = std::min(end, Clock::now() + std::chrono::milliseconds(limits.clientMs));
        std::string req;
        bool stopped = false;
        while (req.find("\r\n") == std::string::npos && req.size() < 16384) {
            const Wait cw = waitFor(c, stopFd, clientEnd);
            stopped = cw == Wait::Stopped;
            if (cw != Wait::Ready) break;
            char buf[4096];
            const ssize_t n = ::recv(c, buf, sizeof buf, 0);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) break;
            req.append(buf, size_t(n));
        }
        // "GET /callback?<query> HTTP/1.1"; a browser's other requests (its icon) aren't the answer.
        constexpr std::string_view want = "GET /callback?";
        const size_t eol = req.find("\r\n");
        const size_t sp = eol == std::string::npos ? eol : req.find(' ', want.size());
        if (!stopped && eol != std::string::npos && req.compare(0, want.size(), want) == 0 && sp != std::string::npos && sp < eol) {
            answer(c, "200 OK", "Signed in", "You can close this tab and return to Files.");
            finish(State::Done, req.substr(want.size(), sp - want.size()));
            answered = true;
        } else if (!stopped && eol != std::string::npos) {
            answer(c, "404 Not Found", "Not here", "This address only finishes a sign-in.");
        }
        ::shutdown(c, SHUT_WR);
        ::close(c);
        if (stopped) break;
    }
    ::close(listenFd);
    if (answered && done) done();
}

}  // namespace files::cloud
