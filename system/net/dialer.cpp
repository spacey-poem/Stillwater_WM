// stillwater-net-dialer: the only one of Stillwater's programs with the internet (docs/network.md). It does what the broker
// asks and decides nothing: looks a name up, or connects to an address and hands the connected socket over.
//
//   RESOLVE <name> [<interface>]  "OK <address> ..." | "ERR <why>"
//   DIAL <address> <port> [<interface>]     "OK" with the socket (SCM_RIGHTS) | "ERR <why>"
//                                 With an interface: by that one or not at all; names from its own name servers, if it has any
//   LINKS                         "OK <interface> ...": those that are up with an address
//   FIND <type> ...               for a minute, or until the asker goes: a line for each server that says it is there (net/mdns.hpp),
//                                 "<address> <port> <host> <type> <name>"
//
// One request a connection, a thread each. Only its own account and root are heard (the broker runs as that account).
// Names go through the C library, so by systemd-resolved, a VPN's split DNS, /etc/hosts: as everything else here does. One in
// .local is asked for on the network first: not every system's C library does.
//   stillwater-net-dialer [--socket PATH]     (else systemd's)
//   --pin NAME=ADDRESS   tests: NAME is ADDRESS, as DNS would say
//   --find-on INTERFACE  tests: only there
#include "common.hpp"
#include "net/mdns.hpp"
#include "util/json.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <csignal>
#include <fcntl.h>
#include <ifaddrs.h>
#include <map>
#include <net/if.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <set>
#include <sstream>
#include <thread>

namespace {

using namespace netd;

constexpr int kMaxAtOnce = 256;
constexpr int kConnectMs = 8000;
std::multimap<std::string, std::string> pins;
std::string findOn;
std::atomic<int> atOnce{0};
std::atomic<int> finding{0};

// systemd-resolved, about one interface's name servers (varlink). "" when it can't say: there is none, or that link has none.
std::string resolveOn(const std::string &name, const std::string &link) {
    namespace json = stillwater::json;
    const unsigned index = ::if_nametoindex(link.c_str());
    if (!index) return "ERR " + link + " isn't there";
    const int c = connectTo("/run/systemd/resolve/io.systemd.Resolve");
    if (c < 0) return {};
    timeouts(c, 10);
    std::string got = "{\"method\":\"io.systemd.Resolve.ResolveHostname\",\"parameters\":{\"ifindex\":" + std::to_string(index) + ",\"name\":" + json::quote(name) + ",\"flags\":0}}";
    const bool sent = sendAll(c, got + '\0');
    got.clear();
    char buf[4096];
    for (ssize_t n; sent && got.size() < 65536 && got.find('\0') == std::string::npos && (n = ::read(c, buf, sizeof buf)) > 0;) got.append(buf, size_t(n));
    ::close(c);
    const json::Value v = json::parse(got.substr(0, got.find('\0')));
    if (!v.isObject()) return {};
    if (const std::string e = v.str("error"); !e.empty()) return e == "io.systemd.Resolve.NoNameServers" ? "" : "ERR " + e.substr(e.rfind('.') + 1);
    std::string out = "OK";
    const json::Value *p = v.get("parameters"), *list = p ? p->get("addresses") : nullptr;
    if (list && list->isArray())
        for (const json::Value &a : list->a) {
            const json::Value *b = a.isObject() ? a.get("address") : nullptr;
            if (!b || !b->isArray() || (b->a.size() != 4 && b->a.size() != 16)) continue;
            uint8_t raw[16];
            for (size_t i = 0; i < b->a.size(); ++i) raw[i] = uint8_t(b->a[i].n);
            char ip[INET6_ADDRSTRLEN];
            if (inet_ntop(b->a.size() == 4 ? AF_INET : AF_INET6, raw, ip, sizeof ip)) out += std::string(" ") + ip;
        }
    return out.size() > 2 ? out : "ERR no address";
}

std::string links() {
    std::set<std::string> names;
    ifaddrs *list = nullptr;
    if (::getifaddrs(&list) != 0) return "OK";
    for (const ifaddrs *i = list; i; i = i->ifa_next)
        if (i->ifa_addr && (i->ifa_addr->sa_family == AF_INET || i->ifa_addr->sa_family == AF_INET6) && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK)) names.insert(i->ifa_name);
    ::freeifaddrs(list);
    std::string out = "OK";
    for (const std::string &n : names) out += " " + n;
    return out;
}

std::string resolve(const std::string &name, const std::string &link) {
    if (const auto [a, b] = pins.equal_range(name); a != b) {
        std::string out = "OK";
        for (auto i = a; i != b; ++i) out += " " + i->second;
        return out;
    }
    if (name.size() > 6 && name.compare(name.size() - 6, 6, ".local") == 0) {
        std::string out = "OK";
        for (const std::string &ip : stillwater::net::mdnsAddress(name, 1000, findOn)) out += " " + ip;
        if (out.size() > 2) return out;
    }
    // (An address needs no name server.)
    in6_addr numeric;
    if (!link.empty() && inet_pton(AF_INET, name.c_str(), &numeric) != 1 && inet_pton(AF_INET6, name.c_str(), &numeric) != 1)
        if (std::string out = resolveOn(name, link); !out.empty()) return out;
    addrinfo hints{}, *list = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_ADDRCONFIG;
    if (const int e = getaddrinfo(name.c_str(), nullptr, &hints, &list); e != 0) return std::string("ERR ") + gai_strerror(e);
    std::string out = "OK";
    int n = 0;
    for (const addrinfo *i = list; i && n < 8; i = i->ai_next) {
        char ip[INET6_ADDRSTRLEN];
        const void *a = i->ai_family == AF_INET ? static_cast<const void *>(&reinterpret_cast<sockaddr_in *>(i->ai_addr)->sin_addr)
                      : i->ai_family == AF_INET6 ? static_cast<const void *>(&reinterpret_cast<sockaddr_in6 *>(i->ai_addr)->sin6_addr) : nullptr;
        if (a && inet_ntop(i->ai_family, a, ip, sizeof ip)) out += std::string(" ") + ip, ++n;
    }
    freeaddrinfo(list);
    return n ? out : "ERR no address";
}

int dial(const std::string &ip, int port, const std::string &link, std::string &why) {
    sockaddr_storage ss{};
    socklen_t len = 0;
    auto *v4 = reinterpret_cast<sockaddr_in *>(&ss);
    auto *v6 = reinterpret_cast<sockaddr_in6 *>(&ss);
    if (inet_pton(AF_INET, ip.c_str(), &v4->sin_addr) == 1) ss.ss_family = AF_INET, v4->sin_port = htons(uint16_t(port)), len = sizeof *v4;
    else if (inet_pton(AF_INET6, ip.c_str(), &v6->sin6_addr) == 1) ss.ss_family = AF_INET6, v6->sin6_port = htons(uint16_t(port)), len = sizeof *v6;
    else return why = "not an address", -1;
    const int fd = ::socket(ss.ss_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return why = std::strerror(errno), -1;
    if (!link.empty() && setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, link.c_str(), socklen_t(link.size() + 1)) != 0) {
        why = errno == ENODEV ? link + " isn't there" : link + ": " + std::strerror(errno);
        return ::close(fd), -1;
    }
    int err = ::connect(fd, reinterpret_cast<sockaddr *>(&ss), len) == 0 ? 0 : errno;
    if (err == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        const long long until = nowMs() + kConnectMs;
        int n;
        while ((n = ::poll(&p, 1, int(std::max(0LL, until - nowMs())))) < 0 && errno == EINTR) {
        }
        socklen_t l = sizeof err;
        if (n <= 0) err = ETIMEDOUT;
        else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l) != 0) err = errno;
    }
    if (err) {
        ::close(fd);
        return why = std::strerror(err), -1;
    }
    const int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
    return fd;
}

void find(int c, std::istringstream &in) {
    std::vector<std::string> types;
    for (std::string t; types.size() < 8 && in >> t;) types.push_back(t);
    stillwater::net::mdnsFind(types, 60000, [&](const stillwater::net::Found &f) {
        return sendAll(c, f.address + " " + std::to_string(f.port) + " " + f.host + " " + f.type + " " + f.name + "\n");
    }, c, findOn);
}

void serve(int c) {
    timeouts(c, 5);
    std::string line;
    for (char ch; line.size() < 512 && ::read(c, &ch, 1) == 1 && ch != '\n';) line += ch;
    std::istringstream in(line);
    std::string verb, what, link, out = "ERR bad request";
    int port = 0, fd = -1;
    in >> verb;
    if (verb == "FIND") {
        if (++finding <= 8) find(c, in);
        --finding;
        ::close(c);
        --atOnce;
        return;
    }
    in >> what;
    if (verb == "DIAL") in >> port;
    in >> link;
    if (verb == "LINKS") {
        out = links();
    } else if (verb == "RESOLVE" && !what.empty()) {
        out = resolve(what, link);
    } else if (verb == "DIAL" && port > 0 && port < 65536) {
        std::string why;
        fd = dial(what, port, link, why);
        out = fd >= 0 ? "OK" : "ERR " + why;
    }
    out += "\n";
    iovec iov{out.data(), out.size()};
    msghdr mh{};
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    alignas(cmsghdr) char ctrl[CMSG_SPACE(sizeof(int))] = {};
    if (fd >= 0) {
        mh.msg_control = ctrl;
        mh.msg_controllen = sizeof ctrl;
        cmsghdr *h = CMSG_FIRSTHDR(&mh);
        h->cmsg_level = SOL_SOCKET, h->cmsg_type = SCM_RIGHTS, h->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(h), &fd, sizeof fd);
    }
    ::sendmsg(c, &mh, MSG_NOSIGNAL);
    if (fd >= 0) ::close(fd);
    ::close(c);
    --atOnce;
}

}  // namespace

int main(int argc, char **argv) {
    std::string path;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i], v = argv[i + 1];
        if (a == "--socket") path = v;
        else if (a == "--find-on") findOn = v;
        else if (const size_t eq = v.find('='); a == "--pin" && eq != std::string::npos) pins.emplace(v.substr(0, eq), v.substr(eq + 1));
    }
    std::signal(SIGPIPE, SIG_IGN);
    const int l = listenOn(path, 0600);
    if (l < 0) return logf("no socket: %s", std::strerror(errno)), 1;
    for (;;) {
        const int c = ::accept4(l, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) {
            if (errno != EINTR && errno != ECONNABORTED) ::usleep(50000);
            continue;
        }
        ucred who{};
        socklen_t len = sizeof who;
        if (getsockopt(c, SOL_SOCKET, SO_PEERCRED, &who, &len) != 0 || (who.uid != geteuid() && who.uid != 0) || atOnce >= kMaxAtOnce) {
            ::close(c);
            continue;
        }
        ++atOnce;
        try {
            std::thread(serve, c).detach();
        } catch (...) {
            --atOnce;
            ::close(c);
        }
    }
}
