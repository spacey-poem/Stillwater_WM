#include "ways.hpp"
#include "common.hpp"
#include "usage.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <systemd/sd-bus.h>

namespace netd {

namespace plugins = stillwater::plugins;

WaysConfig waysCfg;

namespace {

// ---- the dialer ----

constexpr const char *kNoDialer = "the dialer isn't there";

std::string ask(const std::string &dialer, const std::string &req, int *fdOut) {
    const int c = connectTo(dialer);
    if (c < 0) return std::string("ERR ") + kNoDialer;
    timeouts(c, 20);  // a name server that is slow; a connection takes 8 s at most
    std::string reply;
    if (sendAll(c, req + "\n")) {
        char buf[1024];
        iovec iov{buf, sizeof buf};
        alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))];
        msghdr mh{};
        mh.msg_iov = &iov, mh.msg_iovlen = 1, mh.msg_control = ctrl, mh.msg_controllen = sizeof ctrl;
        ssize_t n;
        while ((n = ::recvmsg(c, &mh, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) {
        }
        if (n > 0) reply.assign(buf, size_t(n));
        if (cmsghdr *h = n > 0 ? CMSG_FIRSTHDR(&mh) : nullptr; h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) {
            int fd;
            std::memcpy(&fd, CMSG_DATA(h), sizeof fd);
            if (fdOut) *fdOut = fd;
            else ::close(fd);
        }
    }
    ::close(c);
    while (!reply.empty() && reply.back() == '\n') reply.pop_back();
    return reply.empty() ? "ERR no answer" : reply;
}

std::string base64(const std::string &s) {
    static const char *k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < s.size(); i += 3) {
        const uint32_t n = uint32_t(uint8_t(s[i])) << 16 | (i + 1 < s.size() ? uint32_t(uint8_t(s[i + 1])) << 8 : 0) | (i + 2 < s.size() ? uint8_t(s[i + 2]) : 0);
        o += k[n >> 18], o += k[n >> 12 & 63], o += i + 1 < s.size() ? k[n >> 6 & 63] : '=', o += i + 2 < s.size() ? k[n & 63] : '=';
    }
    return o;
}

bool readAll(int fd, char *to, size_t n) {
    while (n) {
        const ssize_t got = ::read(fd, to, n);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        to += got, n -= size_t(got);
    }
    return true;
}

// Asks the proxy at the other end of `fd` for `host`:`port`; then the socket is that connection.
bool throughHttp(int fd, const Route &r, const std::string &host, int port, std::string &why) {
    const std::string at = (host.find(':') != std::string::npos ? "[" + host + "]" : host) + ":" + std::to_string(port);
    std::string head = "CONNECT " + at + " HTTP/1.1\r\nHost: " + at + "\r\n";
    if (!r.user.empty()) head += "Proxy-Authorization: Basic " + base64(r.user + ":" + r.password) + "\r\n";
    std::string got;
    if (!sendAll(fd, head + "\r\n")) return why = "the proxy went away", false;
    // A byte at a time: what follows the blank line is the server's.
    for (char c; got.size() < 16384 && got.find("\r\n\r\n") == std::string::npos;) {
        if (!readAll(fd, &c, 1)) return why = "the proxy didn't answer", false;
        got += c;
    }
    const size_t sp = got.find(' ');
    const int code = sp == std::string::npos ? 0 : std::atoi(got.c_str() + sp);
    return code / 100 == 2 || (why = code == 407 ? "the proxy wants a name and password" : "the proxy refused (" + std::to_string(code) + ")", false);
}

bool throughSocks(int fd, const Route &r, const std::string &host, const std::string &ip, int port, std::string &why) {
    why = "the proxy didn't answer";
    char b[262];
    if (!sendAll(fd, r.user.empty() ? std::string("\5\1\0", 3) : std::string("\5\1\2", 3)) || !readAll(fd, b, 2)) return false;
    if (b[0] != 5 || b[1] == char(0xff)) return why = b[0] != 5 ? "that is no SOCKS5 proxy" : "the proxy wants a name and password", false;
    if (b[1] == 2) {
        if (!sendAll(fd, std::string("\1") + char(r.user.size()) + r.user + char(r.password.size()) + r.password) || !readAll(fd, b, 2)) return false;
        if (b[1] != 0) return why = "the proxy doesn't take that name and password", false;
    }
    std::string q("\5\1\0", 3);
    char raw[16];
    if (ip.empty()) q += '\3', q += char(host.size()), q += host;
    else if (::inet_pton(AF_INET, ip.c_str(), raw) == 1) q += '\1', q.append(raw, 4);
    else if (::inet_pton(AF_INET6, ip.c_str(), raw) == 1) q += '\4', q.append(raw, 16);
    else return why = "not an address", false;
    q += char(port >> 8), q += char(port & 255);
    if (!sendAll(fd, q) || !readAll(fd, b, 4)) return false;
    if (b[1] != 0) return why = "the proxy refused (" + std::to_string(int(b[1])) + ")", false;
    size_t rest = b[3] == 1 ? 4 : b[3] == 4 ? 16 : 0;
    if (b[3] == 3) {
        if (!readAll(fd, b, 1)) return false;
        rest = uint8_t(b[0]);
    }
    return readAll(fd, b, rest + 2);
}

std::vector<std::string> addresses(const std::string &host, const std::string &link, std::string &why) {
    std::vector<std::string> out;
    const std::string found = ask(waysCfg.dialer, "RESOLVE " + host + (link.empty() ? "" : " " + link), nullptr);
    if (found.rfind("OK", 0) != 0) return why = found.substr(std::min<size_t>(found.size(), 4)), out;
    std::istringstream in(found.substr(2));
    for (std::string ip; in >> ip;) out.push_back(ip);
    if (out.empty()) why = "no address";
    return out;
}

// sw0's state: "up", or "down" and why; "off" there is none. It says itself whether it is made right; that nothing comes through (a
// firewall it doesn't know) shows only here: twice a connection timed out there that was made without it.
struct Adapter {
    std::mutex mu;
    long long made = 0;  // when it was given up
    int lost = 0;

    std::pair<std::string, std::string> state() {
        struct stat st{};
        std::ifstream in(waysCfg.adapterState);
        std::string word, why;
        if (::stat(waysCfg.adapterState.c_str(), &st) != 0 || !std::getline(in, word)) return {"off", ""};
        std::getline(in, why);
        std::lock_guard<std::mutex> l(mu);
        // Tried again after ten minutes.
        if (lost >= 2 && nowMs() - made > 600000) lost = 0;
        if (word == "up" && lost >= 2) return {"down", "connections through it time out: a firewall, perhaps"};
        return {word == "up" ? "up" : "down", why};
    }
    void result(bool through) {
        std::lock_guard<std::mutex> l(mu);
        lost = through ? 0 : lost + 1;
        if (lost == 2) made = nowMs(), logf("sw0: connections through it time out, without it they don't: not used for ten minutes");
    }
} adapter;

int dial(const std::string &ip, int port, const std::string &link, std::string &via, std::string &why) {
    int fd = -1;
    const std::string req = "DIAL " + ip + " " + std::to_string(port);
    bool late = false;
    // sw0 has no IPv6, and doesn't lead back to this computer.
    if (link.empty() && ip.find(':') == std::string::npos && plugins::addressKind(ip) != plugins::AddressKind::Machine && adapter.state().first == "up") {
        const std::string a = ask(waysCfg.adapter, req, &fd);
        if (fd >= 0) return adapter.result(true), via = "sw0", fd;
        // Its firewall says "no route" for this computer's own addresses in the local network; and it may just have gone.
        why = a.substr(std::min<size_t>(a.size(), 4));
        late = why == std::strerror(ETIMEDOUT);
        if (!late && why != std::strerror(EHOSTUNREACH) && why != std::strerror(ENETUNREACH) && why != kNoDialer) return -1;
    }
    via = link;
    const std::string a = ask(waysCfg.dialer, req + (link.empty() ? "" : " " + link), &fd);
    if (fd < 0) why = a.substr(std::min<size_t>(a.size(), 4));
    else if (late) adapter.result(false);
    return fd;
}

}  // namespace

int reach(const plugins::NetRule &rule, const std::string &host, int port, const std::string &text, const std::function<void(const std::string &, const std::string &)> &told, Reached &out) {
    Route r;
    if (!text.empty() && !parseRoute(text, r, out.why)) return -1;
    if (r.proxy() && plugins::hostIsLocal(host)) r = {};
    if (r.kind == Route::Link && plugins::addressKind(host) == plugins::AddressKind::Machine) r = {};
    if (r.kind == Route::Link && (host == "localhost" || (host.size() > 10 && host.compare(host.size() - 10, 10, ".localhost") == 0))) r = {};
    std::string why, via;
    std::vector<std::string> ips;
    // What the address leads to is checked here, except by a proxy that is to look the name up itself. One that speaks HTTP is given
    // the name (it may go by it), but not one that is known here to lead into the local network.
    if (r.kind != Route::SocksNames) {
        std::string first;
        for (const std::string &ip : addresses(host, r.link, why)) {
            if (first.empty()) first = ip;
            if (plugins::netAddressAllowed(rule, plugins::addressKind(ip), why)) ips.push_back(ip);
        }
        if (ips.empty() && !first.empty()) return told(first, ""), out = {403, why}, -1;
        if (ips.empty() && r.kind != Route::Http) return out = {502, why.empty() ? "no address" : why}, -1;
    }
    if (!r.proxy()) {
        for (const std::string &ip : ips) {
            told(ip, r.link);
            if (const int fd = dial(ip, port, r.link, via, why); fd >= 0) return told(ip, via), fd;
        }
        return out = {502, why}, -1;
    }
    const std::string name = "the proxy " + r.host + ":" + std::to_string(r.port);
    told("", name);
    why.clear();
    for (const std::string &ip : addresses(r.host, "", why)) {
        const int fd = dial(ip, r.port, "", via, why);
        if (fd < 0) continue;
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) & ~O_NONBLOCK);  // (the dialer's are; relay() sets it again)
        timeouts(fd, 20);  // it connects before it answers
        if (r.kind == Route::Http ? throughHttp(fd, r, host, port, why) : throughSocks(fd, r, host, r.kind == Route::Socks ? ips.front() : "", port, why)) return fd;
        ::close(fd);
        return out = {502, why}, -1;
    }
    return out = {502, name + ": " + why}, -1;
}

bool metered() {
    if (!waysCfg.metered.empty()) return ::access(waysCfg.metered.c_str(), F_OK) == 0;
    static std::mutex m;
    static long long asked = -10000;
    static bool is = false;
    std::lock_guard<std::mutex> l(m);
    if (nowMs() - asked < 5000) return is;
    asked = nowMs();
    sd_bus *bus = nullptr;
    uint32_t v = 0;  // NMMetered: 0 unknown, 1 yes, 2 no, 3 probably, 4 probably not
    if (sd_bus_open_system(&bus) >= 0) {
        sd_bus_set_method_call_timeout(bus, 2000000);
        sd_bus_error e = SD_BUS_ERROR_NULL;
        if (sd_bus_get_property_trivial(bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager", "org.freedesktop.NetworkManager", "Metered", &e, 'u', &v) < 0) v = 0;
        sd_bus_error_free(&e);
        sd_bus_flush_close_unref(bus);
    }
    return is = v == 1 || v == 3;
}

std::vector<std::string> links() {
    std::vector<std::string> out;
    std::istringstream in(ask(waysCfg.dialer, "LINKS", nullptr));
    std::string s;
    in >> s;
    if (s != "OK") return out;
    while (in >> s) out.push_back(s);
    return out;
}

std::string adapterJson() {
    const auto [state, why] = adapter.state();
    return "{\"state\":" + quoted(state) + ",\"why\":" + quoted(why) + "}";
}

}  // namespace netd
