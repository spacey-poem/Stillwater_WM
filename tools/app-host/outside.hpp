// What an app's process may do outside itself, settled before anything of the app runs (docs/network.md, docs/plugins.md "Access"):
//
//   - the hosts it may reach (its manifest's, approved), and as whom the network broker hears of them;
//   - the proxy its mpv goes through (libs/net/net/proxy.hpp), so that each redirect and playlist segment is asked about too.
//     The system's video player, in the interface, plays an app's stream through the same one;
//   - confine(): the kernel then refuses this process every connection of its own (seccomp: TCP at most; Landlock: to that
//     proxy's port only, kernel 6.7). Not where there is no broker and the app has hosts or sockets: it has to connect by itself there;
//   - a starter, forked before that: programs that aren't the app's (the browser for a link, another app, the web resolver)
//     mustn't inherit it. It starts those and nothing else.
//
// It holds our libraries and the app's code to the broker. It is no sandbox around native code gone wrong: the session bus is
// still there, and through it other programs.
#pragma once

#include "net/proxy.hpp"
#include "plugins/package.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace swapp {

class Outside {
public:
    // Before any thread. `perms`: what the person granted.
    Outside(const stillwater::plugins::Manifest &m, uint32_t perms);
    ~Outside();
    Outside(const Outside &) = delete;
    Outside &operator=(const Outside &) = delete;

    // Gives up the network and starts the proxy. What to say about it, for the log.
    std::string confine();

    const std::vector<stillwater::plugins::NetRule> &hosts() const { return hosts_; }
    // How the broker hears of a request that goes by `rule`.
    stillwater::net::App as(const stillwater::plugins::NetRule &rule) const;
    // mpv's "http-proxy" ("": it connects by itself).
    std::string proxyUrl() const { return proxy_ ? proxy_->url() : std::string(); }
    // May a stream come from here (hosts(), and where the web resolver found one)? Without a proxy: yes, as nobody asks later.
    bool streamAllowed(const std::string &url, std::string &why) const;
    // The web resolver, which is the host's own, found a stream at `url`: its host is as good as a listed one until the app ends.
    void found(const std::string &url);

    // Starts argv[0], one of the starter's few, outside the confinement; its stdout to `out` (-1 nowhere). Its pid, or -1 and why.
    pid_t start(const std::vector<std::string> &argv, int out, std::string &why);

private:
    bool allowed(bool https, const std::string &host, uint16_t port, stillwater::net::App &app, std::string &why) const;

    std::string id_;
    bool sockets_ = false;  // may connect in its own protocol (sockets.hpp): a way out too
    std::vector<stillwater::plugins::NetRule> hosts_;
    std::unique_ptr<stillwater::net::Proxy> proxy_;
    mutable std::mutex mu_;
    std::set<std::string> found_;  // "host:port", https
    int starter_ = -1;
};

// The web resolver's helpers ("" not there): resolver.cpp's.
std::string resolverHelper();
std::string extractHelper();

}  // namespace swapp
