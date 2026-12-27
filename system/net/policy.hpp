// What may be reached, and which way (docs/network.md): the administrator's file, then the person's choices.
//
// A key names who or what:
//   maps.tiles                   one of our own endpoints (libs/net/net/endpoints.hpp)
//   app:dev.example.weather      a plugin
//   app:dev.example.weather/api.example.com     one host of it ("off" only)
//   host:tracker.example.com     that host, whoever asks ("off" only)
//   *                            everyone (routes and "unmetered" only)
//
// The administrator's /etc/stillwater/network.json and the person's <state>/<uid>/policy.json are the same:
//   {"off": [KEY, ...],
//    "route": {KEY: ROUTE},          a key's own before "*"
//    "unmetered": [KEY, ...],        never on a metered connection
//    "replace": {ENDPOINT: URL},     another server for one of our own endpoints that can have one
//    "locked": true}                 the administrator's only: the person changes nothing
// What the administrator's says of a key holds, whatever the person's does. "off" and "unmetered" add up.
//
// ROUTE: "direct" | "if:wg0", that interface or not at all | a proxy: "http://[name:password@]host:port", "socks5://..." (names are
// looked up here), "socks5h://..." (by the proxy). A proxy isn't asked for what is in the local network.
#pragma once

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <sys/types.h>
#include <vector>

namespace netd {

bool validKey(const std::string &key);

struct Route {
    enum Kind { Direct, Link, Http, Socks, SocksNames } kind = Direct;  // SocksNames: the proxy looks names up
    std::string link, host, user, password;
    int port = 0;
    bool proxy() const { return kind >= Http; }
};
bool parseRoute(const std::string &text, Route &out, std::string &why);
// Without the password.
std::string shownRoute(const std::string &text);

// A replacement's server: https, or http where its name says it is in the local network.
struct Place {
    std::string host;
    int port = 443;
    bool local = false;
};
bool parseReplacement(const std::string &endpoint, const std::string &url, Place &out, std::string &why);

struct Rules {
    std::set<std::string> off, unmetered;
    std::map<std::string, std::string> route, replace;
    bool locked = false;
};

class Policy {
public:
    Policy(std::string stateDir, std::string managedFile) : state_(std::move(stateDir)), managed_(std::move(managedFile)) {}

    enum class Says { Yes, Off, Managed };
    // `who`: an endpoint's id or "app:<id>".
    Says ask(uid_t uid, const std::string &who, const std::string &host);
    std::string route(uid_t uid, const std::string &who);  // "" direct
    bool unmetered(uid_t uid, const std::string &who);
    std::string replaced(uid_t uid, const std::string &endpoint);  // "" it isn't

    // Each changes one of the person's; false and why not. An empty route or address: none any more.
    bool set(uid_t uid, const std::string &key, bool off, std::string &why);
    bool setRoute(uid_t uid, const std::string &key, const std::string &route, std::string &why);
    bool setUnmetered(uid_t uid, const std::string &key, bool on, std::string &why);
    bool setReplacement(uid_t uid, const std::string &endpoint, const std::string &url, std::string &why);

    Rules person(uid_t uid);
    Rules managed();
    bool managedBroken();

private:
    struct Managed {
        Rules rules;
        bool broken = false;  // there, and not to be read: nothing gets through until it is mended
        long long mtime = -1;
        long long size = -1;
    };
    const Rules &personNow(uid_t uid);
    const Managed &managedNow();
    bool save(uid_t uid, Rules next, std::string &why);

    std::string state_, managed_;
    std::mutex mu_;
    std::map<uid_t, Rules> people_;
    Managed m_;
};

}  // namespace netd
