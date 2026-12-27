#include "plugins/net_rule.hpp"

#include <algorithm>
#include <arpa/inet.h>

namespace stillwater::plugins {

namespace {

bool lowerAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
bool hostChar(char c) { return lowerAlnum(c) || c == '-' || c == '.'; }

bool endsWith(std::string_view s, std::string_view tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

}  // namespace

AddressKind addressKind(std::string_view ip) {
    const std::string s(ip);
    unsigned char a[16];
    if (inet_pton(AF_INET, s.c_str(), a) == 1) {
        if (a[0] == 127 || a[0] == 0 || (a[0] == 169 && a[1] == 254)) return AddressKind::Machine;
        if (a[0] == 10 || (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168) || (a[0] == 100 && (a[1] & 0xc0) == 64))
            return AddressKind::Network;
        return AddressKind::Public;
    }
    if (inet_pton(AF_INET6, s.c_str(), a) == 1) {
        static const unsigned char loop[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        static const unsigned char none[16] = {};
        if (std::equal(a, a + 16, loop) || std::equal(a, a + 16, none)) return AddressKind::Machine;
        if (a[0] == 0xfe && (a[1] & 0xc0) == 0x80) return AddressKind::Machine;  // fe80::/10 link local
        if ((a[0] & 0xfe) == 0xfc) return AddressKind::Network;                   // fc00::/7 unique local
        static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (std::equal(a, a + 12, mapped)) {  // ::ffff:a.b.c.d: the IPv4 address's kind
            char v4[INET_ADDRSTRLEN];
            if (inet_ntop(AF_INET, a + 12, v4, sizeof v4)) return addressKind(v4);
        }
    }
    return AddressKind::Public;
}

bool addressIsLocal(std::string_view ip) { return addressKind(ip) != AddressKind::Public; }

bool netAddressAllowed(const NetRule &r, AddressKind k, std::string &why) {
    switch (k) {
    case AddressKind::Public:
        if (!r.https && !r.tcp && !r.local) return why = "plain http:// to an internet address", false;
        return true;
    case AddressKind::Network:
        if (r.local || r.lan) return true;
        return why = "a local-network address: the plugin must list it as \"lan:" + (r.tcp ? r.text.substr(6) : r.text) + "\" to reach it there", false;
    case AddressKind::Machine:
        if (r.local) return true;
        return why = "this computer or a link-local address: refused", false;
    }
    return false;
}

std::string netRuleLabel(const NetRule &r) {
    if (!r.lan) return r.text;
    return r.text.substr(4) + " (may be on your network)";
}

bool hostIsLocal(std::string_view host) {
    if (host == "localhost" || endsWith(host, ".localhost")) return true;
    for (std::string_view tail : {".local", ".lan", ".home.arpa", ".internal"})
        if (endsWith(host, tail)) return true;
    return addressIsLocal(host);
}

bool parseNetRule(std::string_view text, NetRule &out, std::string &why) {
    out = {};
    out.text = std::string(text);
    std::string_view t = text;
    if (t.size() > 260) return why = "too long", false;
    if (t.substr(0, 4) == "lan:") t.remove_prefix(4), out.lan = true;
    if (t.substr(0, 8) == "https://") t.remove_prefix(8);
    else if (t.substr(0, 7) == "http://") t.remove_prefix(7), out.https = false;
    else if (t.substr(0, 6) == "tcp://") t.remove_prefix(6), out.https = false, out.tcp = true;
    else if (t.find("://") != std::string_view::npos) return why = "only https:// or http://", false;
    if (t.substr(0, 2) == "*.") t.remove_prefix(2), out.wildcard = true;
    std::string_view host = t, port;
    if (!t.empty() && t[0] == '[') {  // [IPv6]:port
        const size_t close = t.find(']');
        if (close == std::string_view::npos) return why = "an unclosed [", false;
        host = t.substr(1, close - 1);
        std::string_view rest = t.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return why = "a host, then :port", false;
            port = rest.substr(1);
        }
        unsigned char a[16];
        if (inet_pton(AF_INET6, std::string(host).c_str(), a) != 1) return why = "not an IPv6 address", false;
        if (out.wildcard) return why = "*. before an address", false;
    } else {
        if (const size_t colon = t.find(':'); colon != std::string_view::npos) host = t.substr(0, colon), port = t.substr(colon + 1);
        if (host.empty() || host.size() > 253) return why = "no host", false;
        for (char c : host)
            if (!hostChar(c)) return why = "a host is lower-case letters, digits, '-' and '.'", false;
        if (host.front() == '.' || host.back() == '.' || host.find("..") != std::string_view::npos) return why = "not a host name", false;
        if (out.wildcard && host.find('.') == std::string_view::npos) return why = "*. needs a domain with a dot (*.example.com)", false;
    }
    if (!port.empty()) {
        if (port.size() > 5 || !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }))
            return why = "not a port", false;
        const int p = std::stoi(std::string(port));
        if (p <= 0 || p > 65535) return why = "not a port", false;
        out.port = uint16_t(p);
    }
    out.host = std::string(host);
    out.local = !out.wildcard && hostIsLocal(out.host);
    if (out.wildcard)
        for (std::string_view tail : {"local", "lan", "home.arpa", "internal", "localhost"})
            if (out.host == tail || endsWith(out.host, "." + std::string(tail))) out.local = true;
    if (out.tcp && (out.wildcard || !out.port)) return why = "tcp:// takes one host and its port", false;
    if (!out.https && !out.tcp && !out.local && !out.lan)
        return why = "plain http:// only for local hosts (localhost, *.local, *.lan, a private address, or lan:)", false;
    if (out.lan && out.local) out.lan = false;  // already local by its name: lan: adds nothing
    return true;
}

bool parseAddress(std::string_view text, uint16_t port, std::string &out, std::string &why) {
    std::string t;
    for (char c : text) t += c >= 'A' && c <= 'Z' ? char(c + 32) : c;
    while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\n')) t.pop_back();
    t.erase(0, t.find_first_not_of(" \t\n"));
    if (t.empty()) return why = "no address", false;
    if (t.find("://") != std::string::npos || t.find('/') != std::string::npos) return why = "only a name or address, and :port", false;
    unsigned char a[16];
    if (inet_pton(AF_INET6, t.c_str(), a) == 1) t = "[" + t + "]";
    const bool has = t[0] == '[' ? t.find("]:") != std::string::npos : t.find(':') != std::string::npos;
    if (!has && !port) return why = "its port too, as in " + t + ":1234", false;
    if (!has) t += ":" + std::to_string(port);
    NetRule r;
    if (!parseNetRule("tcp://" + t, r, why)) return false;
    out = (r.host.find(':') != std::string::npos ? "[" + r.host + "]" : r.host) + ":" + std::to_string(r.port);
    return true;
}

const NetRule *netAllowed(const std::vector<NetRule> &rules, std::string_view scheme, std::string_view host, uint16_t port) {
    const bool https = scheme == "https", tcp = scheme == "tcp";
    if (!https && !tcp && scheme != "http") return nullptr;
    const NetRule *found = nullptr;
    for (const NetRule &r : rules) {
        if (r.https != https || r.tcp != tcp) continue;
        if ((r.port ? r.port : (https ? 443 : 80)) != port) continue;
        if (!(r.wildcard ? (host.size() > r.host.size() + 1 && endsWith(host, "." + r.host)) : host == r.host)) continue;
        if (r.lan) return &r;
        if (!found) found = &r;
    }
    return found;
}

}  // namespace stillwater::plugins
