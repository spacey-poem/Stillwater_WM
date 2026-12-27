// Servers that say on the local network that they are there (mDNS, DNS-SD: RFC 6762, 6763): asked for by type, and names in
// .local. For the dialer (system/net/dialer.cpp), and for an app's address card where there is no broker (docs/network.md).
//
// Asks only, never announces. IPv4. It needs no Avahi and gets along with one: a socket on the multicast group's own port hears
// what a firewall lets through as mDNS, one on a port of its own the answers sent straight back. Anybody on the network may claim
// any name here: what is found is for a person to look at.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::net {

struct Found {
    std::string name;     // what it calls itself ("Mosquitto on nas"); from a stranger: only printable text, 80 bytes at most
    std::string host;     // "nas.local", or its address where that isn't a plain name
    std::string address;  // "192.168.1.10"
    std::string type;     // "_mqtt._tcp"
    int port = 0;
};

// "_mqtt._tcp": lower case, TCP only.
bool mdnsType(std::string_view type);

// Asks for `types` again and again, for `ms`, or until `tell` says false or `stopFd` hangs up (-1: none). Each is told of once.
// `on`: only that interface ("": all that are up; tests use lo).
void mdnsFind(const std::vector<std::string> &types, int ms, const std::function<bool(const Found &)> &tell, int stopFd = -1, const std::string &on = {});

// The addresses of "nas.local"; {} nobody answered in `ms`.
std::vector<std::string> mdnsAddress(const std::string &name, int ms, const std::string &on = {});

}  // namespace stillwater::net
