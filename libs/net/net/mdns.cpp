#include "mdns.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <ifaddrs.h>
#include <map>
#include <net/if.h>
#include <poll.h>
#include <set>
#include <sys/socket.h>
#include <unistd.h>

namespace stillwater::net {

namespace {

constexpr uint32_t kGroup = 0xe00000fb;  // 224.0.0.251
constexpr uint16_t kPort = 5353;
constexpr size_t kMost = 64;  // of anything: whoever sends more is not to be listed
enum : uint16_t { A = 1, PTR = 12, SRV = 33 };

long long nowMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

// A name as it is on the wire, without compression: each label after its length. Letters as they came; key() to compare.
using Name = std::string;

Name key(Name n) {
    for (size_t at = 0; at < n.size(); at += 1 + uint8_t(n[at]))
        for (size_t i = at + 1; i <= at + uint8_t(n[at]) && i < n.size(); ++i)
            if (n[i] >= 'A' && n[i] <= 'Z') n[i] = char(n[i] + 32);
    return n;
}

Name wire(const std::string &dotted) {
    Name n;
    for (size_t at = 0; at < dotted.size();) {
        const size_t dot = std::min(dotted.find('.', at), dotted.size());
        if (dot == at || dot - at > 63) return {};
        n += char(dot - at);
        n.append(dotted, at, dot - at);
        at = dot + 1;
    }
    return n;
}

// Plain letters, digits and hyphens only; else "".
std::string dotted(const Name &n) {
    std::string out;
    for (size_t at = 0; at < n.size(); at += 1 + uint8_t(n[at])) {
        if (at) out += '.';
        for (const char c : n.substr(at + 1, uint8_t(n[at]))) {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return {};
            out += c;
        }
    }
    return out;
}

bool readName(const uint8_t *p, size_t len, size_t &at, Name &out) {
    out.clear();
    size_t i = at;
    bool jumped = false;
    for (int hops = 0;;) {
        if (i >= len) return false;
        const uint8_t n = p[i];
        if ((n & 0xc0) == 0xc0) {
            if (i + 1 >= len || ++hops > 16) return false;
            if (!jumped) at = i + 2, jumped = true;
            i = size_t(n & 0x3f) << 8 | p[i + 1];
            continue;
        }
        if (n > 63 || i + 1 + n > len || out.size() + n + 1 > 254) return false;
        if (n == 0) {
            if (!jumped) at = i + 1;
            return true;
        }
        out.append(reinterpret_cast<const char *>(p + i), size_t(n) + 1);
        i += size_t(n) + 1;
    }
}

// The first label, fit to be shown: valid UTF-8 without control and direction characters.
std::string shown(const Name &n) {
    std::string out;
    if (n.empty()) return out;
    const std::string s = n.substr(1, uint8_t(n[0]));
    for (size_t i = 0; i < s.size() && out.size() < 77;) {
        const uint8_t c = uint8_t(s[i]);
        const int more = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
        uint32_t u = more == 0 ? c : more > 0 ? c & (0x3fu >> more) : 0;
        bool ok = more >= 0 && i + size_t(more) < s.size() + (more == 0);
        for (int k = 1; ok && k <= more; ++k) {
            ok = (uint8_t(s[i + size_t(k)]) & 0xc0) == 0x80;
            u = u << 6 | (uint8_t(s[i + size_t(k)]) & 0x3f);
        }
        static constexpr uint32_t kLeast[] = {0, 0x80, 0x800, 0x10000};
        ok = ok && u >= kLeast[more] && u <= 0x10ffff && !(u >= 0xd800 && u <= 0xdfff);
        if (!ok) {
            ++i;
            continue;
        }
        const bool hidden = u < 0x20 || (u >= 0x7f && u < 0xa0) || u == 0xad || u == 0x61c || (u >= 0x200b && u <= 0x200f) || (u >= 0x2028 && u <= 0x202e) ||
                            (u >= 0x2060 && u <= 0x206f) || u == 0xfeff || (u >= 0xfff9 && u <= 0xfffb) || u >= 0xe0000;
        if (!hidden) out.append(s, i, size_t(more) + 1);
        i += size_t(more) + 1;
    }
    return out;
}

struct Query {
    Name name;
    uint16_t type;
    bool operator<(const Query &o) const { return type != o.type ? type < o.type : name < o.name; }
};

class Asker {
public:
    explicit Asker(const std::string &on) {
        group_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        const int yes = 1, no = 0;
        sockaddr_in g = to();
        if (group_ >= 0) {
            setsockopt(group_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
            setsockopt(group_, IPPROTO_IP, IP_MULTICAST_ALL, &no, sizeof no);
            // On the group's address, not on any: what is sent to this computer's own port 5353 stays Avahi's.
            if (::bind(group_, reinterpret_cast<sockaddr *>(&g), sizeof g) != 0) ::close(group_), group_ = -1;
        }
        ifaddrs *list = nullptr;
        if (::getifaddrs(&list) != 0) return;
        for (const ifaddrs *i = list; i && links_.size() < 16; i = i->ifa_next) {
            if (!i->ifa_addr || !i->ifa_netmask || i->ifa_addr->sa_family != AF_INET || !(i->ifa_flags & IFF_UP)) continue;
            if (on.empty() ? (i->ifa_flags & (IFF_LOOPBACK | IFF_POINTOPOINT)) || !(i->ifa_flags & IFF_MULTICAST) : on != i->ifa_name) continue;
            Link l;
            l.addr = reinterpret_cast<sockaddr_in *>(i->ifa_addr)->sin_addr;
            l.mask = reinterpret_cast<sockaddr_in *>(i->ifa_netmask)->sin_addr.s_addr;
            l.mreq.imr_multiaddr = g.sin_addr, l.mreq.imr_address = l.addr, l.mreq.imr_ifindex = int(::if_nametoindex(i->ifa_name));
            if (group_ >= 0) setsockopt(group_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &l.mreq, sizeof l.mreq);
            l.fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            sockaddr_in own{};
            own.sin_family = AF_INET, own.sin_addr = l.addr;
            if (l.fd >= 0 && (::bind(l.fd, reinterpret_cast<sockaddr *>(&own), sizeof own) != 0 || setsockopt(l.fd, IPPROTO_IP, IP_MULTICAST_IF, &l.mreq, sizeof l.mreq) != 0))
                ::close(l.fd), l.fd = -1;
            links_.push_back(l);
        }
        ::freeifaddrs(list);
    }
    ~Asker() {
        if (group_ >= 0) ::close(group_);
        for (const Link &l : links_)
            if (l.fd >= 0) ::close(l.fd);
    }
    Asker(const Asker &) = delete;
    Asker &operator=(const Asker &) = delete;

    void ask(const std::set<Query> &q) {
        std::string m(12, '\0');
        int n = 0;
        const auto send = [&] {
            if (!n) return;
            m[5] = char(n);
            const sockaddr_in g = to();
            for (const Link &l : links_) {
                if (l.fd >= 0) ::sendto(l.fd, m.data(), m.size(), MSG_NOSIGNAL, reinterpret_cast<const sockaddr *>(&g), sizeof g);
                if (group_ >= 0 && setsockopt(group_, IPPROTO_IP, IP_MULTICAST_IF, &l.mreq, sizeof l.mreq) == 0)
                    ::sendto(group_, m.data(), m.size(), MSG_NOSIGNAL, reinterpret_cast<const sockaddr *>(&g), sizeof g);
            }
            m.assign(12, '\0'), n = 0;
        };
        for (const Query &e : q) {
            m += e.name + '\0' + char(e.type >> 8) + char(e.type & 255) + '\0' + '\1';
            if (++n == 20 || m.size() > 1000) send();
        }
        send();
    }

    // Waits up to `ms`, takes what has come. False: stopFd hung up.
    template <class F> bool take(int ms, int stopFd, F &&packet) {
        std::vector<pollfd> p{{stopFd, 0, 0}, {group_, POLLIN, 0}};
        for (const Link &l : links_) p.push_back({l.fd, POLLIN, 0});
        if (::poll(p.data(), p.size(), std::max(0, ms)) <= 0) return true;
        if (stopFd >= 0 && p[0].revents) return false;
        uint8_t buf[9000];
        for (size_t i = 1; i < p.size(); ++i) {
            if (!(p[i].revents & (POLLIN | POLLERR))) continue;
            for (int round = 0; round < 32; ++round) {
                sockaddr_in from{};
                socklen_t len = sizeof from;
                const ssize_t n = ::recvfrom(p[i].fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &len);
                if (n < 0) break;
                // Only a neighbour's, and only answers.
                if (ntohs(from.sin_port) == kPort && near(from.sin_addr.s_addr) && n >= 12 && (buf[2] & 0xf8) == 0x80) packet(buf, size_t(n));
            }
        }
        return true;
    }

    bool near(uint32_t a) const {
        return std::any_of(links_.begin(), links_.end(), [&](const Link &l) { return (a & l.mask) == (l.addr.s_addr & l.mask); });
    }
    bool any() const { return !links_.empty(); }

private:
    struct Link {
        int fd = -1;
        in_addr addr{};
        uint32_t mask = 0;
        ip_mreqn mreq{};
    };
    static sockaddr_in to() {
        sockaddr_in g{};
        g.sin_family = AF_INET, g.sin_port = htons(kPort), g.sin_addr.s_addr = htonl(kGroup);
        return g;
    }
    int group_ = -1;
    std::vector<Link> links_;
};

// What the answers said so far.
struct Heard {
    struct Server {
        Name name, target;
        std::string type;
        int port = 0;
        bool told = false;
    };
    std::map<Name, std::string> types;          // asked for: on the wire -> as given
    std::map<Name, Server> servers;             // by instance
    std::map<Name, std::vector<uint32_t>> hosts;  // network order
    std::set<Name> wanted;                      // hosts: no other's addresses are kept

    void packet(const uint8_t *p, size_t len) {
        const auto u16 = [&](size_t i) { return uint16_t(p[i] << 8 | p[i + 1]); };
        // Twice: an address may stand before the server it belongs to.
        for (int pass = 0; pass < 2; ++pass) {
            size_t at = 12;
            Name n;
            for (int q = u16(4); q > 0; --q) {
                if (!readName(p, len, at, n) || at + 4 > len) return;
                at += 4;
            }
            for (int r = u16(6) + u16(8) + u16(10); r > 0; --r) {
                if (!readName(p, len, at, n) || at + 10 > len) return;
                const uint16_t type = u16(at), size = u16(at + 8);
                const bool gone = !u16(at + 4) && !u16(at + 6);  // it says goodbye
                const size_t data = at + 10;
                if ((u16(at + 2) & 0x7fff) != 1 || data + size > len) {
                    if (data + size > len) return;
                    at = data + size;
                    continue;
                }
                at = data + size;
                if (gone) continue;
                const Name k = key(n);
                Name to;
                size_t d = data;
                if (type == PTR && pass == 0) {
                    const auto t = types.find(k);
                    if (t == types.end() || !readName(p, len, d, to) || d > at || servers.size() >= kMost) continue;
                    // "<name>.<type>.local", nothing else.
                    if (to.empty() || key(to.substr(1 + uint8_t(to[0]))) != k) continue;
                    Server &s = servers[key(to)];
                    if (s.type.empty()) s.name = to, s.type = t->second;
                } else if (type == SRV && size > 6) {
                    const auto s = servers.find(k);
                    if (s == servers.end() || s->second.port) continue;
                    d += 6;
                    if (!readName(p, len, d, to) || d > at || to.empty()) continue;
                    s->second.port = u16(data + 4), s->second.target = to;
                    wanted.insert(key(to));
                } else if (type == A && size == 4 && wanted.count(k)) {
                    uint32_t a;
                    std::memcpy(&a, p + data, 4);
                    auto &v = hosts[k];
                    if (v.size() < 8 && std::find(v.begin(), v.end(), a) == v.end()) v.push_back(a);
                }
            }
        }
    }
};

std::string text(uint32_t a) {
    char s[INET_ADDRSTRLEN] = "";
    ::inet_ntop(AF_INET, &a, s, sizeof s);
    return s;
}

}  // namespace

bool mdnsType(std::string_view t) {
    const size_t dot = t.find('.');
    if (dot == std::string_view::npos || dot < 2 || dot > 16 || t[0] != '_' || t.substr(dot) != "._tcp") return false;
    return std::all_of(t.begin() + 1, t.begin() + long(dot), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
}

void mdnsFind(const std::vector<std::string> &types, int ms, const std::function<bool(const Found &)> &tell, int stopFd, const std::string &on) {
    Asker net(on);
    Heard h;
    for (const std::string &t : types)
        if (mdnsType(t)) h.types[key(wire(t + ".local"))] = t;
    if (h.types.empty()) return;
    const long long start = nowMs(), end = start + ms;
    long long next = start, detail = 0;
    int wait = 1000;
    for (long long now = start; now < end; now = nowMs()) {
        std::set<Query> q;
        const bool all = now >= next;
        if (all) {
            for (const auto &[n, t] : h.types) q.insert({n, PTR});
            next = now + wait, wait = std::min(wait * 2, 20000);
        }
        if (all || (detail && now >= detail)) {  // what the answers left out
            for (const auto &[n, s] : h.servers) {
                if (!s.port) q.insert({s.name, SRV});
                else if (!h.hosts.count(key(s.target))) q.insert({s.target, A});
            }
            detail = 0;
        }
        if (!q.empty()) net.ask(q);
        const size_t knew = h.servers.size() + h.wanted.size();
        if (!net.take(int(std::min({next, end, detail ? detail : end}) - now), stopFd, [&](const uint8_t *p, size_t n) { h.packet(p, n); })) return;
        if (h.servers.size() + h.wanted.size() != knew) detail = nowMs() + 100;
        for (auto &[k, s] : h.servers) {
            const auto a = s.port ? h.hosts.find(key(s.target)) : h.hosts.end();
            if (s.told || a == h.hosts.end()) continue;
            s.told = true;
            // One of the network it was heard on, if it has several.
            const auto here = std::find_if(a->second.begin(), a->second.end(), [&](uint32_t x) { return net.near(x); });
            Found f;
            f.address = text(here != a->second.end() ? *here : a->second.front());
            f.name = shown(s.name), f.host = dotted(a->first), f.type = s.type, f.port = s.port;
            if (f.host.size() < 7 || f.host.compare(f.host.size() - 6, 6, ".local") != 0) f.host = f.address;
            if (f.name.empty()) f.name = f.host;
            if (!tell(f)) return;
        }
    }
}

std::vector<std::string> mdnsAddress(const std::string &name, int ms, const std::string &on) {
    const Name n = wire(name);
    std::vector<std::string> out;
    if (n.empty()) return out;
    Asker net(on);
    if (!net.any()) return out;
    Heard h;
    h.wanted.insert(key(n));
    const long long end = nowMs() + ms;
    long long next = 0;
    for (long long now = nowMs(); now < end && h.hosts.empty(); now = nowMs()) {
        if (now >= next) net.ask({{n, A}}), next = now + 300;
        net.take(int(std::min(next, end) - now), -1, [&](const uint8_t *p, size_t len) { h.packet(p, len); });
    }
    if (!h.hosts.empty())
        for (const uint32_t a : h.hosts.begin()->second) out.push_back(text(a));
    return out;
}

}  // namespace stillwater::net
