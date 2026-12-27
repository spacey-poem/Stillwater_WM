// An app's connections in its own protocol (WIT sdk/wit/sockets.wit; docs/plugins.md "Sockets"). The host decides where to: the
// manifest's endpoints with the addresses approved in plugins.json, looked at for each connection. What goes over one is the app's.
//
// Each connection has a thread and a curl handle that only connects (CURLOPT_CONNECT_ONLY): curl brings the TLS and its
// certificates, and the way through the network broker (net::Via). Bytes wait in a buffer each way; the eventfd tells the
// app's loop that something changed.
#pragma once

#include "outside.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace swapp {

class Sockets {
public:
    Sockets(const stillwater::plugins::Manifest &m, const Outside &outside);
    ~Sockets();  // ends them all: a second at most

    // One call (swr_socket_op).
    int64_t call(uint32_t op, uint32_t id, uint32_t n, swr_bytes in, swr_out *out);
    std::string request;  // ASK during a call: the endpoint; the card opens after it

    int fd() const;
    // What happened since: socket id -> is it open (setting-changed "socket:<id>").
    std::vector<std::pair<uint32_t, bool>> changed();
    // plugins.json changed: the endpoints whose address is another now, and whether they have one. Their connections end.
    std::vector<std::pair<std::string, bool>> refresh();
    // Looks for servers it could be, for the card (nullptr: it isn't one to be found).
    std::unique_ptr<stillwater::net::Search> search(const stillwater::plugins::EndpointDecl &e) const;
    // The person's answer on the card. "" or why it wasn't kept.
    std::string give(const std::string &endpoint, const std::string &address);
    std::string address(const std::string &endpoint) const { return list_.endpoint(m_, endpoint); }

private:
    struct Conn;
    struct Shared;
    static void run(std::shared_ptr<Conn> c);

    const stillwater::plugins::Manifest &m_;
    const Outside &outside_;
    stillwater::plugins::EnabledList list_;
    std::map<std::string, std::string> seen_;  // endpoint -> address
    std::shared_ptr<Shared> shared_;
    std::map<uint32_t, std::shared_ptr<Conn>> conns_;
    uint32_t next_ = 1;
};

}  // namespace swapp
