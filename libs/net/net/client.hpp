// Internet for Stillwater's own parts and the plugins' hosts: through the broker (system/net, docs/network.md), which knows
// who asks and for what, says yes or no, and keeps the log. The TLS stays between curl and the server.
//
//   net::Via via(curl, "maps.tiles");      // after the handle's other options, before the transfer; lives as long as it
//   if (rc != CURLE_OK) why = via.refusal();   // "" unless it was the broker that said no
//
// Without the broker (never installed, a build tree) nothing changes: curl connects by itself. Installed and not answering,
// the transfer fails: it doesn't go around.
//
// The broker sees each connection, so a redirect to another host is asked about too.
#pragma once

#include "net/mdns.hpp"

#include <curl/curl.h>

#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::net {

// The broker is installed here. STILLWATER_NET_SOCKET: another socket (tests); "-": none.
bool brokered();
std::string socketPath();

// Which plugin asks, the rule of its list that the host goes by (plugins/net_rule.hpp's text), and this process's pass
// (docs/storage.md), which proves that it is the plugins' host that says so.
struct App {
    std::string id, rule, pass;
};

class Via {
public:
    Via(CURL *c, const char *endpoint);
    Via(CURL *c, const App &app);
    ~Via();
    Via(const Via &) = delete;
    Via &operator=(const Via &) = delete;

    bool active() const { return headers_; }
    std::string refusal() const;
    // The transfer has ended (the handle still there): told to who records in Settings, if somebody does; else nothing.
    void done(CURLcode rc) const;

private:
    void set(const std::string &who);
    CURL *c_;
    std::string who_, pass_;
    curl_slist *headers_ = nullptr;
};

// The address of one of our endpoints: `usual`, or that of the server the person or the administrator put in its place. Asks the
// broker, so not from a thread that draws.
std::string urlFor(const char *endpoint, const std::string &usual);

// For who speaks to the broker without curl (proxy.hpp): a connection to it (-1 none), what a request says of `app` ("X-...: ...\r\n"
// lines), and what an answer other than 200 means.
int dialBroker();
std::string appHeaders(const App &app);
std::string refusalText(long code);

// What of an address may be shown: no name and password, no fragment, and "***" for what looks like a key or a token.
std::string shownUrl(const std::string &url);

// One request to the broker about itself (system/net/netd.cpp: STATUS, RECENT, USAGE, OFF, ...): its answer; "" when nobody answers.
std::string control(const std::string &line, int timeoutMs = 5000);

// What goes through the broker as it goes: for who counts traffic by process and would see only the broker's. To be polled for
// reading; the broker writes at most every 2 s.
class Watch {
public:
    struct Moved {
        std::string who;  // "maps.tiles", "app:<package>"
        uint64_t up = 0, down = 0;
    };
    ~Watch() { close(); }
    Watch() = default;
    Watch(const Watch &) = delete;
    Watch &operator=(const Watch &) = delete;

    bool open();  // false: there is no broker, or it doesn't answer
    void close();
    int fd() const { return fd_; }
    int pid() const { return pid_; }  // the broker's: whose traffic these are (0: not known yet)
    // What has come: appended to `out`. False: it is gone (and closed).
    bool read(std::vector<Moved> &out);

private:
    int fd_ = -1, pid_ = 0;
    std::string in_;
};

// Servers of these types (mdnsType) on the local network, for the host's own card where the person picks one: the app is never given
// the list. Through the broker, or by this process where there is none. To be polled for reading; it looks for a minute.
class Search {
public:
    Search(const App &app, const std::vector<std::string> &types);
    ~Search();
    Search(const Search &) = delete;
    Search &operator=(const Search &) = delete;

    int fd() const { return fd_; }  // -1: it is over
    // What has come, appended to `out`.
    void read(std::vector<Found> &out);
    const std::string &error() const { return error_; }  // "turned off", ...

private:
    int fd_ = -1;
    std::string in_, error_;
};

}  // namespace stillwater::net
