// Which way a connection goes (docs/network.md): by the dialer in the machine's own network, by the one behind sw0, by one interface
// and no other, or through a proxy.
#pragma once

#include "plugins/net_rule.hpp"
#include "policy.hpp"

#include <functional>
#include <string>
#include <vector>

namespace netd {

struct WaysConfig {
    std::string dialer = "/run/stillwater-net/dialer.sock";
    std::string adapter = "/run/stillwater-net/sw0.sock", adapterState = "/run/stillwater-net/sw0.state";  // the adapter's (stillwater-net-adapter)
    std::string metered;  // tests: a file, there while it is metered
};
extern WaysConfig waysCfg;

struct Reached {
    int code = 502;   // 403: not an address it may reach
    std::string why;
};

// A connected socket to host:port, or -1. `route`: policy.hpp's ("" direct). The address is one `rule` allows. `told` hears each
// address that is tried, and which way ("sw0", "wg0", "a proxy at ...", "").
int reach(const stillwater::plugins::NetRule &rule, const std::string &host, int port, const std::string &route,
          const std::function<void(const std::string &ip, const std::string &via)> &told, Reached &out);

// NetworkManager says that the connection is metered, or probably is. Asked at most every 5 s.
bool metered();
// The interfaces that are up.
std::vector<std::string> links();
// {"state": "off" | "up" | "down", "why": "..."}
std::string adapterJson();

}  // namespace netd
