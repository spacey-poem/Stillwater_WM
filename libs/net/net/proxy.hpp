// The broker for a library that makes its own connections and knows only HTTP proxies (mpv, FFmpeg): a proxy on 127.0.0.1 with a
// password made up at each start. Every connection it is asked for, so every redirect and playlist segment too, goes past `ask`
// and then to the broker (client.hpp), named as the app that `ask` says.
//
//   net::Proxy proxy(ask, said);
//   mpv_set_option_string(mpv, "http-proxy", proxy.url().c_str());     // "" when it couldn't listen
//
// https comes as CONNECT; plain http with the whole address in the request, of which the server gets the path only, one request
// a connection. Threads: one listens, one per connection; the destructor ends them all.
#pragma once

#include "net/client.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace stillwater::net {

class Proxy {
public:
    // May this be connected to, and as whom? On the connection's thread: only what doesn't change, or is locked.
    using Ask = std::function<bool(bool https, const std::string &host, uint16_t port, App &app, std::string &why)>;
    // A connection that didn't come about: "host:port: why". On its thread, once per host.
    using Said = std::function<void(const std::string &)>;

    // Listens at once (port()); starts no thread before start(), so that the process can give up the network in between.
    Proxy(Ask ask, Said said);
    ~Proxy();
    Proxy(const Proxy &) = delete;
    Proxy &operator=(const Proxy &) = delete;

    void start();
    uint16_t port() const;
    std::string url() const;  // http://stillwater:<password>@127.0.0.1:<port>

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

}  // namespace stillwater::net
