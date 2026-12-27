// The hosts a package may reach, and where they may land (docs/plugins.md "Access"). No dependencies: the network
// broker (system/net) goes by the same rules as the hosts of plugins.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::plugins {

// A host the plugin may reach (manifest "net"): "api.example.com", "*.cdn.example.com" (its
// subdomains, not itself), "http://nas.local:8080" (plain HTTP: local hosts only), "lan:music.example.com"
// (a public name that may resolve to a local-network address: split DNS, Tailscale). Without a port
// only the scheme's own (443, 80) is allowed.
//
// Where a host may land (checked before connecting, Net in stillwater-app):
//   public address                      any rule
//   local network (10/8, 172.16/12, 192.168/16, 100.64/10, fc00::/7)
//                                       a local rule (by name or address) or a lan: rule
//   this machine (127/8, ::1, 0/8, ::) or link local (169.254/16, fe80::/10)
//                                       a local rule only
// A plain-HTTP lan: rule must land on the local network (never sends in clear over the internet).
//
// A manifest's "endpoints" (the sockets permission) make rules of their own: "tcp://host:port", one address, for a connection
// whose protocol only the app knows. Nobody here can tell whether it is encrypted, so it may go in clear to the internet:
// what the person approved is that very address.
struct NetRule {
    std::string text;      // as written in the manifest (the grant's key)
    bool https = true;     // false: plain HTTP, or tcp
    bool tcp = false;      // "tcp://": a connection of the app's own protocol
    bool wildcard = false; // "*.": subdomains of host
    bool lan = false;      // "lan:": may resolve to a local-network address
    std::string host;      // lower case; an IPv6 literal without its brackets
    uint16_t port = 0;     // 0: the scheme's default
    bool local = false;    // a local host by its name or address (localhost, *.local, *.lan,
                           // *.home.arpa, *.internal, a private or loopback address)
};
// Parses one "net" entry; false (and why) if it is not one.
bool parseNetRule(std::string_view text, NetRule &out, std::string &why);
// What the consent card shows for it ("music.example.com (may be on your network)").
std::string netRuleLabel(const NetRule &r);
// A server's address as a person or a manifest gives it: "nas.local", "192.168.1.5:1884", "[fd00::1]:99", "fd00::1"; `port`
// where it has none (0: it must have one). `out`: "host:port", lower case. False and why not.
bool parseAddress(std::string_view text, uint16_t port, std::string &out, std::string &why);
// The rule that allows a request (scheme "https", "http" or "tcp", host lower case, port), or nullptr. With
// both "x" and "lan:x" listed, the lan: one.
const NetRule *netAllowed(const std::vector<NetRule> &rules, std::string_view scheme, std::string_view host, uint16_t port);
// A host name that is local by its name or an address in a private, loopback or link-local range.
bool hostIsLocal(std::string_view host);
enum class AddressKind { Public, Network, Machine };  // Machine: loopback, unspecified, link local
AddressKind addressKind(std::string_view ip);         // a numeric IPv4 or IPv6 address (else Public)
// addressKind(ip) != Public.
bool addressIsLocal(std::string_view ip);
// Whether rule `r` may connect to an address of kind `k` (the table above); else why not, into why.
bool netAddressAllowed(const NetRule &r, AddressKind k, std::string &why);

}  // namespace stillwater::plugins
