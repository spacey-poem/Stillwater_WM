#include "net/proxy.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <list>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <set>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace stillwater::net {

namespace {

constexpr size_t kMaxHead = 32768;
constexpr size_t kMaxOpen = 64;
constexpr int kHeadMs = 10000, kBrokerMs = 30000;

std::string base64(std::string_view in) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        uint32_t v = uint32_t(uint8_t(in[i])) << 16;
        if (i + 1 < in.size()) v |= uint32_t(uint8_t(in[i + 1])) << 8;
        if (i + 2 < in.size()) v |= uint8_t(in[i + 2]);
        out += t[v >> 18 & 63];
        out += t[v >> 12 & 63];
        out += i + 1 < in.size() ? t[v >> 6 & 63] : '=';
        out += i + 2 < in.size() ? t[v & 63] : '=';
    }
    return out;
}

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

// "host:port", "[v6]:port", "host" (the port is then `port`'s).
bool hostPort(std::string_view s, std::string &host, uint16_t &port) {
    std::string_view p;
    if (!s.empty() && s[0] == '[') {
        const size_t end = s.find(']');
        if (end == s.npos) return false;
        host = s.substr(1, end - 1);
        s.remove_prefix(end + 1);
        if (!s.empty() && s[0] != ':') return false;
        if (!s.empty()) p = s.substr(1);
    } else {
        const size_t c = s.find(':');
        host = s.substr(0, c);
        if (c != s.npos) p = s.substr(c + 1);
    }
    host = lower(host);
    if (!p.empty()) {
        unsigned n = 0;
        for (const char c : p) {
            if (c < '0' || c > '9' || (n = n * 10 + unsigned(c - '0')) > 65535) return false;
        }
        port = uint16_t(n);
    }
    return !host.empty() && port && host.find_first_of(" \t@/\\\"") == host.npos;
}

bool same(std::string_view a, std::string_view b) {  // whatever differs, in the same time
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

}  // namespace

struct Proxy::Impl {
    Ask ask;
    Said said;
    std::string secret, auth;
    int listenFd = -1, stopFd = -1;
    uint16_t port = 0;
    std::thread listener;
    std::atomic<bool> stopping{false};

    struct Conn {
        std::thread th;
        std::atomic<bool> done{false};
    };
    std::list<Conn> conns;  // the listening thread's
    std::mutex mu;
    std::set<std::string> told;

    void tell(const std::string &where, const std::string &why) {
        {
            std::lock_guard l(mu);
            if (told.size() > 1000 || !told.insert(where + why).second) return;
        }
        if (said) said(where + ": " + why);
    }

    // Until `fd` is ready; false: stopped, or too late.
    bool wait(int fd, short what, int ms) const {
        pollfd p[2] = {{fd, what, 0}, {stopFd, POLLIN, 0}};
        int r;
        do r = ::poll(p, 2, ms);
        while (r < 0 && errno == EINTR);
        return r > 0 && !p[1].revents;
    }
    bool sendAll(int fd, std::string_view s, int ms = kBrokerMs) const {
        while (!s.empty()) {
            const ssize_t n = ::send(fd, s.data(), s.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) s.remove_prefix(size_t(n));
            else if (n < 0 && errno == EAGAIN) {
                if (!wait(fd, POLLOUT, ms)) return false;
            } else if (n == 0 || errno != EINTR) return false;
        }
        return true;
    }
    // A request's or an answer's head, with the empty line; what came after it in `rest`.
    bool head(int fd, int ms, std::string &out, std::string &rest) const {
        char buf[4096];
        while (out.size() < kMaxHead) {
            if (!wait(fd, POLLIN, ms)) return false;
            const ssize_t n = ::recv(fd, buf, sizeof buf, MSG_DONTWAIT);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) return false;
            out.append(buf, size_t(n));
            if (const size_t end = out.find("\r\n\r\n"); end != out.npos) {
                rest = out.substr(end + 4);
                out.resize(end + 4);
                return true;
            }
        }
        return false;
    }
    void answer(int fd, const char *status, const char *more = "") const {
        sendAll(fd, std::string("HTTP/1.1 ") + status + "\r\n" + more + "Content-Length: 0\r\nConnection: close\r\n\r\n");
    }
    // Both ways until both have ended.
    void relay(int a, int b) const {
        int fd[2] = {a, b};
        bool open[2] = {true, true};  // from fd[i]
        std::vector<char> buf(65536);
        while (open[0] || open[1]) {
            pollfd p[3] = {{open[0] ? a : -1, POLLIN, 0}, {open[1] ? b : -1, POLLIN, 0}, {stopFd, POLLIN, 0}};
            if (::poll(p, 3, -1) < 0) {
                if (errno == EINTR) continue;
                return;
            }
            if (p[2].revents) return;
            for (int i = 0; i < 2; ++i) {
                if (!open[i] || !p[i].revents) continue;
                const ssize_t n = ::recv(fd[i], buf.data(), buf.size(), MSG_DONTWAIT);
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
                if (n < 0) return;
                if (n == 0) {
                    open[i] = false;
                    ::shutdown(fd[1 - i], SHUT_WR);
                    if (i == 1) return;  // the server is done: nobody waits for the rest of a request
                } else if (!sendAll(fd[1 - i], {buf.data(), size_t(n)}, -1)) {  // a paused player takes nothing for hours
                    return;
                }
            }
        }
    }

    void serve(int c) {
        std::string h, body;
        if (!head(c, kHeadMs, h, body)) return;
        std::vector<std::string_view> lines;
        for (size_t at = 0; at + 2 < h.size();) {
            const size_t end = h.find("\r\n", at);
            if (end == at) break;
            lines.push_back(std::string_view(h).substr(at, end - at));
            at = end + 2;
        }
        const std::string_view first = lines.empty() ? std::string_view() : lines[0];
        const size_t s1 = first.find(' '), s2 = first.rfind(' ');
        if (s1 == first.npos || s2 <= s1) return answer(c, "400 Bad request");
        const std::string_view method = first.substr(0, s1), target = first.substr(s1 + 1, s2 - s1 - 1);
        bool known = false;
        for (size_t i = 1; i < lines.size(); ++i) {
            const size_t colon = lines[i].find(':');
            if (colon == lines[i].npos || lower(std::string(lines[i].substr(0, colon))) != "proxy-authorization") continue;
            std::string_view v = lines[i].substr(colon + 1);
            while (!v.empty() && v[0] == ' ') v.remove_prefix(1);
            known = same(v, auth);
        }
        if (!known) return answer(c, "407 Who is it", "Proxy-Authenticate: Basic realm=\"stillwater\"\r\n");

        const bool tunnel = method == "CONNECT";
        std::string host, request;
        uint16_t port = tunnel ? 443 : 80;
        if (tunnel) {
            if (!hostPort(target, host, port)) return answer(c, "400 Bad request");
        } else {
            if (lower(std::string(target.substr(0, 7))) != "http://") return answer(c, "400 Bad request");
            const std::string_view rest = target.substr(7);
            const size_t slash = rest.find_first_of("/?");
            if (!hostPort(rest.substr(0, slash), host, port)) return answer(c, "400 Bad request");
            std::string path(slash == rest.npos ? std::string_view("/") : rest.substr(slash));
            if (path[0] == '?') path.insert(0, 1, '/');
            request = std::string(method) + " " + path + " HTTP/1.1\r\nConnection: close\r\n";
            for (size_t i = 1; i < lines.size(); ++i) {
                const std::string l = lower(std::string(lines[i]));
                if (l.rfind("proxy-", 0) == 0 || l.rfind("connection:", 0) == 0 || l.rfind("keep-alive:", 0) == 0) continue;
                request += std::string(lines[i]) + "\r\n";
            }
            request += "\r\n" + body;
        }
        const std::string where = (host.find(':') == host.npos ? host : "[" + host + "]") + ":" + std::to_string(port);
        App app;
        std::string why;
        if (!ask(tunnel, host, port, app, why)) {
            tell(where, why);
            return answer(c, "403 Not allowed");
        }
        const int b = dialBroker();
        if (b < 0) {
            tell(where, "the network service doesn't answer");
            return answer(c, "502 No network service");
        }
        std::string said_, left;
        int code = 0;
        if (sendAll(b, "CONNECT " + where + " HTTP/1.1\r\n" + appHeaders(app) + "\r\n") && head(b, kBrokerMs, said_, left) && said_.size() > 12)
            code = std::atoi(said_.c_str() + 9);
        if (code != 200) {
            tell(where, code ? refusalText(code) : "the network service hung up");
            answer(c, code == 502 || !code ? "502 Can't be reached" : "403 Not allowed");
        } else if (sendAll(tunnel ? c : b, tunnel ? std::string("HTTP/1.1 200 OK\r\n\r\n") + left : request) && (body.empty() || !tunnel || sendAll(b, body))) {
            relay(c, b);
        }
        ::close(b);
    }

    void listenLoop() {
        while (!stopping) {
            if (!wait(listenFd, POLLIN, -1)) break;
            const int c = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
            for (auto it = conns.begin(); it != conns.end();) {
                if (it->done) it->th.join(), it = conns.erase(it);
                else ++it;
            }
            if (c < 0) continue;
            if (conns.size() >= kMaxOpen) {
                ::close(c);
                continue;
            }
            Conn &n = conns.emplace_back();
            n.th = std::thread([this, c, &n] {
                serve(c);
                ::close(c);
                n.done = true;
            });
        }
        for (auto &n : conns) n.th.join();
        conns.clear();
    }
};

Proxy::Proxy(Ask ask, Said said) : d(std::make_unique<Impl>()) {
    d->ask = std::move(ask), d->said = std::move(said);
    unsigned char raw[16];
    if (::getrandom(raw, sizeof raw, 0) != ssize_t(sizeof raw)) return;
    static const char hex[] = "0123456789abcdef";
    for (const unsigned char c : raw) d->secret += hex[c >> 4], d->secret += hex[c & 15];
    d->auth = "Basic " + base64("stillwater:" + d->secret);
    d->stopFd = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    if (d->stopFd < 0 || fd < 0 || ::bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || ::listen(fd, 64) != 0 ||
        ::getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len) != 0) {
        if (fd >= 0) ::close(fd);
        return;
    }
    d->listenFd = fd;
    d->port = ntohs(a.sin_port);
}

void Proxy::start() {
    if (d->listenFd >= 0 && !d->listener.joinable()) d->listener = std::thread([this] { d->listenLoop(); });
}

Proxy::~Proxy() {
    d->stopping = true;
    if (d->stopFd >= 0) {
        const uint64_t one = 1;
        [[maybe_unused]] const ssize_t n = ::write(d->stopFd, &one, sizeof one);
    }
    if (d->listener.joinable()) d->listener.join();
    if (d->listenFd >= 0) ::close(d->listenFd);
    if (d->stopFd >= 0) ::close(d->stopFd);
}

uint16_t Proxy::port() const { return d->port; }
std::string Proxy::url() const { return d->port ? "http://stillwater:" + d->secret + "@127.0.0.1:" + std::to_string(d->port) : std::string(); }

}  // namespace stillwater::net
