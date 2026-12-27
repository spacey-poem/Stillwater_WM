#include "net/client.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace stillwater::net {

namespace {

constexpr const char *kSocket = "/run/stillwater-net.sock";
constexpr const char *kState = "/var/lib/stillwater-net";  // there from the day it is installed: a broker that is down isn't one that never was

// The proxy curl is told of has an address that is never connected to: this socket is what it gets.
curl_socket_t onSocket(void *, curlsocktype purpose, curl_sockaddr *) {
    const int fd = purpose == CURLSOCKTYPE_IPCXN ? dialBroker() : -1;
    return fd < 0 ? CURL_SOCKET_BAD : fd;
}
int onSockopt(void *, curl_socket_t, curlsocktype) { return CURL_SOCKOPT_ALREADY_CONNECTED; }

// One line, whatever is in it.
std::string clean(std::string s) {
    for (char &c : s)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    return s;
}

// Somebody records in Settings. Asked at most once a second, whatever is fetched.
bool recording() {
    static std::atomic<long long> asked{-1};
    static std::atomic<bool> on{false};
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    const long long now = t.tv_sec * 1000LL + t.tv_nsec / 1000000;
    long long was = asked;
    if ((was < 0 || now - was >= 1000) && asked.compare_exchange_strong(was, now)) on = control("RECORDING", 300).find("true") != std::string::npos;
    return on;
}

bool secretName(std::string n) {
    for (char &c : n)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    for (const char *w : {"key", "token", "secret", "sig", "auth", "pass", "pwd", "code", "session", "credential", "jwt"})
        if (n.find(w) != std::string::npos) return true;
    return n == "sid" || n == "pw";
}

// Long, with letters and digits: an id nobody would type.
bool secretValue(const std::string &v, size_t from) {
    return v.size() >= from && std::any_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }) &&
           std::any_of(v.begin(), v.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
}

}  // namespace

int dialBroker() {
    const std::string path = socketPath();
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof a.sun_path) return -1;
    std::memcpy(a.sun_path, path.c_str(), path.size() + 1);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

std::string socketPath() {
    if (const char *s = std::getenv("STILLWATER_NET_SOCKET"); s && *s) return *s == '/' ? s : "";
    return kSocket;
}

bool brokered() {
    if (const char *s = std::getenv("STILLWATER_NET_SOCKET"); s && *s) return *s == '/';
    return ::access(kSocket, F_OK) == 0 || ::access(kState, F_OK) == 0;
}

Via::Via(CURL *c, const char *endpoint) : c_(c), who_(endpoint) {
    if (brokered()) set("X-Stillwater-Endpoint: " + std::string(endpoint));
}

Via::Via(CURL *c, const App &app) : c_(c), who_("app:" + app.id), pass_(app.pass) {
    if (!brokered()) return;
    set("X-Stillwater-App: " + clean(app.id));
    headers_ = curl_slist_append(headers_, ("X-Stillwater-Rule: " + clean(app.rule)).c_str());
    if (!app.pass.empty()) headers_ = curl_slist_append(headers_, ("X-Stillwater-Pass: " + clean(app.pass)).c_str());
    curl_easy_setopt(c_, CURLOPT_PROXYHEADER, headers_);
}

void Via::set(const std::string &who) {
    headers_ = curl_slist_append(nullptr, who.c_str());
    curl_easy_setopt(c_, CURLOPT_PROXY, "http://127.0.0.1:1");
    curl_easy_setopt(c_, CURLOPT_NOPROXY, "");  // whatever the environment says
    curl_easy_setopt(c_, CURLOPT_HTTPPROXYTUNNEL, 1L);
    curl_easy_setopt(c_, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
    curl_easy_setopt(c_, CURLOPT_HEADEROPT, long(CURLHEADER_SEPARATE));  // the server never sees these
    curl_easy_setopt(c_, CURLOPT_PROXYHEADER, headers_);
    curl_easy_setopt(c_, CURLOPT_OPENSOCKETFUNCTION, onSocket);
    curl_easy_setopt(c_, CURLOPT_SOCKOPTFUNCTION, onSockopt);
}

Via::~Via() { curl_slist_free_all(headers_); }

std::string Via::refusal() const {
    long code = 0;
    if (!headers_ || curl_easy_getinfo(c_, CURLINFO_HTTP_CONNECTCODE, &code) != CURLE_OK) return {};
    return code == 0 || code == 200 ? std::string() : refusalText(code);
}

std::string shownUrl(const std::string &url) {
    std::string u = url.substr(0, url.find('#'));
    const size_t scheme = u.find("://"), host = scheme == std::string::npos ? 0 : scheme + 3;
    const size_t path = std::min(u.find_first_of("/?", host), u.size());
    std::string out = u.substr(0, host);
    const size_t at = u.rfind('@', path);
    out += at != std::string::npos && at >= host && at < path ? "***@" + u.substr(at + 1, path - at - 1) : u.substr(host, path - host);
    const size_t query = std::min(u.find('?', path), u.size());
    for (size_t p = path; p < query;) {
        const size_t next = std::min(u.find('/', p + 1), query);
        const std::string piece = u.substr(p + 1, next - p - 1);
        out += "/" + (piece.rfind("private-", 0) == 0 || secretValue(piece, 32) ? std::string("***") : piece);
        p = next;
    }
    for (size_t p = query; p < u.size();) {
        const size_t next = std::min(u.find_first_of("&;", p + 1), u.size());
        const std::string pair = u.substr(p, next - p);  // with its ? or &
        const size_t eq = pair.find('=');
        out += eq != std::string::npos && (secretName(pair.substr(1, eq - 1)) || secretValue(pair.substr(eq + 1), 24)) ? pair.substr(0, eq + 1) + "***"
               : eq == std::string::npos && secretValue(pair.substr(1), 24)                                             ? pair.substr(0, 1) + "***"
                                                                                                                        : pair;
        p = next;
    }
    if (out.size() > 2000) out.resize(2000);
    return out;
}

void Via::done(CURLcode rc) const {
    if (!headers_ || !recording()) return;
    char *url = nullptr, *method = nullptr;
    long status = 0;
    curl_off_t bytes = 0, us = 0;
    curl_easy_getinfo(c_, CURLINFO_EFFECTIVE_URL, &url);
    curl_easy_getinfo(c_, CURLINFO_EFFECTIVE_METHOD, &method);
    curl_easy_getinfo(c_, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(c_, CURLINFO_SIZE_DOWNLOAD_T, &bytes);
    curl_easy_getinfo(c_, CURLINFO_TOTAL_TIME_T, &us);
    std::string why = rc == CURLE_OK ? std::string() : refusal();
    if (rc != CURLE_OK && why.empty() && !(rc == CURLE_HTTP_RETURNED_ERROR && status)) why = curl_easy_strerror(rc);
    const int fd = dialBroker();
    if (fd < 0) return;
    std::string line = "DETAIL";
    for (const std::string &f : {who_, pass_, std::string(method ? method : ""), shownUrl(url ? url : ""), std::to_string(status), std::to_string(bytes), std::to_string(us / 1000), why})
        line += "\t" + clean(f);
    line += "\n";
    [[maybe_unused]] const ssize_t n = ::send(fd, line.data(), line.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    ::close(fd);
}

std::string refusalText(long code) {
    switch (code) {  // system/net/netd.cpp's
    case 403: return "not an address it may reach";
    case 451: return "turned off in Settings";
    case 452: return "turned off by the administrator";
    case 453: return "not on a metered connection";
    case 502: return "the server can't be reached";
    case 503: return "too many connections at once";
    default: return "refused (" + std::to_string(code) + ")";
    }
}

std::string appHeaders(const App &app) {
    std::string h = "X-Stillwater-App: " + clean(app.id) + "\r\nX-Stillwater-Rule: " + clean(app.rule) + "\r\n";
    if (!app.pass.empty()) h += "X-Stillwater-Pass: " + clean(app.pass) + "\r\n";
    return h;
}

std::string control(const std::string &line, int timeoutMs) {
    const int fd = dialBroker();
    if (fd < 0) return {};
    std::string out;
    const std::string req = clean(line) + "\n";
    if (::send(fd, req.data(), req.size(), MSG_NOSIGNAL) == ssize_t(req.size())) {
        pollfd p{fd, POLLIN, 0};
        char buf[16384];
        while (out.size() < (8u << 20) && ::poll(&p, 1, timeoutMs) > 0) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            out.append(buf, size_t(n));
        }
    }
    ::close(fd);
    return out;
}

std::string urlFor(const char *endpoint, const std::string &usual) {
    if (!brokered()) return usual;
    const json::Value v = json::parse(control(std::string("REPLACED ") + endpoint, 2000));
    const std::string url = v.isObject() ? v.str("url") : std::string();
    return url.empty() ? usual : url;
}

bool Watch::open() {
    if (fd_ >= 0) return true;
    if (!brokered() || (fd_ = dialBroker()) < 0) return false;
    if (::send(fd_, "WATCH\n", 6, MSG_NOSIGNAL) != 6) close();
    return fd_ >= 0;
}

void Watch::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1, pid_ = 0;
    in_.clear();
}

bool Watch::read(std::vector<Moved> &out) {
    char buf[8192];
    while (fd_ >= 0) {
        const ssize_t n = ::recv(fd_, buf, sizeof buf, MSG_DONTWAIT);
        if (n > 0) {
            in_.append(buf, size_t(n));
            if (in_.size() < (1u << 20)) continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        close();
    }
    for (size_t nl; (nl = in_.find('\n')) != std::string::npos; in_.erase(0, nl + 1)) {
        const json::Value v = json::parse(in_.substr(0, nl));
        if (!v.isObject()) continue;
        // (A broker from before this answers {"error":...}: no pid, and its traffic stays the counter's.)
        if (v.get("pid")) pid_ = int(v.num("pid"));
        const json::Value *m = v.get("moved");
        if (!m || !m->isObject()) continue;
        for (const auto &[who, n] : m->o)
            if (n.isArray() && n.a.size() == 2 && n.a[0].n >= 0 && n.a[1].n >= 0) out.push_back({who, uint64_t(n.a[0].n), uint64_t(n.a[1].n)});
    }
    return fd_ >= 0;
}

Search::Search(const App &app, const std::vector<std::string> &types) {
    if (brokered()) {
        std::string line = "FIND\t" + clean(app.id) + "\t" + clean(app.pass) + "\t";
        for (const std::string &t : types) line += (line.back() == '\t' ? "" : " ") + clean(t);
        line += "\n";
        fd_ = dialBroker();
        if (fd_ < 0 || ::send(fd_, line.data(), line.size(), MSG_NOSIGNAL) != ssize_t(line.size())) error_ = "the network service doesn't answer";
        return;
    }
    int p[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, p) != 0) return;
    fd_ = p[0];
    // The same lines from a thread of our own, which ends when the other end is closed.
    const char *on = std::getenv("STILLWATER_TEST_FIND_ON");
    std::thread([out = p[1], types, on = std::string(on ? on : "")] {
        mdnsFind(types, 60000, [&](const Found &f) {
            const std::string l = "{\"name\":" + json::quote(f.name) + ",\"host\":" + json::quote(f.host) + ",\"address\":" + json::quote(f.address) + ",\"port\":" + std::to_string(f.port) +
                                  ",\"type\":" + json::quote(f.type) + "}\n";
            return ::send(out, l.data(), l.size(), MSG_NOSIGNAL) == ssize_t(l.size());
        }, out, on);
        ::close(out);
    }).detach();
}

Search::~Search() {
    if (fd_ >= 0) ::close(fd_);
}

void Search::read(std::vector<Found> &out) {
    char buf[8192];
    while (fd_ >= 0) {
        const ssize_t n = ::recv(fd_, buf, sizeof buf, MSG_DONTWAIT);
        if (n > 0 && in_.size() < (1u << 20)) {
            in_.append(buf, size_t(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        ::close(fd_), fd_ = -1;
    }
    for (size_t nl; (nl = in_.find('\n')) != std::string::npos; in_.erase(0, nl + 1)) {
        const json::Value v = json::parse(in_.substr(0, nl));
        if (!v.isObject()) continue;
        if (v.get("error")) error_ = v.str("error");
        Found f{v.str("name"), v.str("host"), v.str("address"), v.str("type"), int(v.num("port"))};
        if (!f.host.empty() && f.port > 0) out.push_back(std::move(f));
    }
}

}  // namespace stillwater::net
