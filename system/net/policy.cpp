#include "policy.hpp"
#include "common.hpp"
#include "net/endpoints.hpp"
#include "plugins/net_rule.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <fcntl.h>
#include <fstream>
#include <iterator>

namespace netd {

namespace json = stillwater::json;
namespace net = stillwater::net;
namespace plugins = stillwater::plugins;

namespace {

constexpr size_t kMost = 4096;

bool everyones(const std::string &key) { return key == "*"; }
// Who may have a way of their own.
bool validWho(const std::string &k) { return everyones(k) || (validKey(k) && k.find('/') == std::string::npos && k.rfind("host:", 0) != 0); }

bool port(const std::string &s, int &out) {
    if (s.empty() || s.size() > 5 || s.find_first_not_of("0123456789") != std::string::npos) return false;
    out = std::stoi(s);
    return out > 0 && out < 65536;
}

// "host", "host:port", "[v6]:port"; lower case.
bool hostPort(std::string s, std::string &host, int &p) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    const bool v6 = !s.empty() && s[0] == '[';
    const size_t close = v6 ? s.find(']') : std::string::npos;
    if (v6 && close == std::string::npos) return false;
    host = v6 ? s.substr(1, close - 1) : s.substr(0, s.find(':'));
    const std::string rest = s.substr(v6 ? close + 1 : host.size());
    if (!rest.empty() && (rest[0] != ':' || !port(rest.substr(1), p))) return false;
    return !host.empty() && host.size() <= 253 && host[0] != '-' && std::all_of(host.begin(), host.end(), [&](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || (v6 && c == ':');
    });
}

bool texts(const json::Value &v, const char *key, bool (*valid)(const std::string &), std::set<std::string> &out) {
    const json::Value *a = v.get(key);
    if (!a) return true;
    if (!a->isArray()) return false;
    for (const json::Value &k : a->a) {
        if (k.kind != json::Value::String || !valid(k.s)) return false;
        out.insert(k.s);
    }
    return true;
}

bool rulesOf(const std::string &path, Rules &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    const json::Value v = json::parse(text);
    if (!v.isObject() || !texts(v, "off", validKey, out.off) || !texts(v, "unmetered", validWho, out.unmetered)) return false;
    std::string why;
    if (const json::Value *r = v.get("route")) {
        if (!r->isObject()) return false;
        Route ignored;
        for (const auto &[k, to] : r->o) {
            if (!validWho(k) || to.kind != json::Value::String || !parseRoute(to.s, ignored, why)) return false;
            out.route[k] = to.s;
        }
    }
    if (const json::Value *r = v.get("replace")) {
        if (!r->isObject()) return false;
        Place ignored;
        for (const auto &[k, to] : r->o) {
            if (to.kind != json::Value::String || !parseReplacement(k, to.s, ignored, why)) return false;
            out.replace[k] = to.s;
        }
    }
    if (const json::Value *l = v.get("locked")) {
        if (l->kind != json::Value::Bool) return false;
        out.locked = l->b;
    }
    return true;
}

bool covers(const std::set<std::string> &off, const std::string &who, const std::string &host) {
    return !off.empty() && (off.count(who) || off.count(who + "/" + host) || off.count("host:" + host));
}

const std::string *way(const std::map<std::string, std::string> &routes, const std::string &who) {
    auto i = routes.find(who);
    if (i == routes.end()) i = routes.find("*");
    return i == routes.end() ? nullptr : &i->second;
}

}  // namespace

bool validKey(const std::string &k) {
    if (k.empty() || k.size() > 420) return false;
    return std::all_of(k.begin(), k.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == ':' || c == '/';
    });
}

bool parseRoute(const std::string &t, Route &out, std::string &why) {
    out = {};
    if (t == "direct") return true;
    if (t.size() > 500 || std::any_of(t.begin(), t.end(), [](char c) { return static_cast<unsigned char>(c) <= 0x20 || c == 0x7f; })) return why = "not a way out", false;
    if (t.rfind("if:", 0) == 0) {
        out.kind = Route::Link, out.link = t.substr(3);
        const bool good = !out.link.empty() && out.link.size() < 16 && out.link != "." && out.link != ".." && out.link.find('/') == std::string::npos;
        return good || (why = "not an interface's name", false);
    }
    static constexpr struct {
        const char *scheme;
        Route::Kind kind;
        int port;
    } kinds[] = {{"http://", Route::Http, 8080}, {"socks5://", Route::Socks, 1080}, {"socks5h://", Route::SocksNames, 1080}};
    for (const auto &k : kinds) {
        const std::string s = k.scheme;
        if (t.rfind(s, 0) != 0) continue;
        std::string rest = t.substr(s.size());
        if (!rest.empty() && rest.back() == '/') rest.pop_back();
        if (const size_t at = rest.rfind('@'); at != std::string::npos) {
            const std::string who = rest.substr(0, at);
            const size_t colon = who.find(':');
            out.user = who.substr(0, colon), out.password = colon == std::string::npos ? "" : who.substr(colon + 1);
            if (out.user.empty() || out.user.size() > 255 || out.password.size() > 255) return why = "not a name and password", false;
            rest = rest.substr(at + 1);
        }
        out.kind = k.kind, out.port = k.port;
        return hostPort(rest, out.host, out.port) || (why = "not a proxy's address", false);
    }
    return why = "a proxy starts with http://, socks5:// or socks5h://", false;
}

std::string shownRoute(const std::string &t) {
    const size_t at = t.rfind('@'), slashes = t.find("://");
    if (at == std::string::npos || slashes == std::string::npos) return t;
    const size_t colon = t.find(':', slashes + 3);
    return colon < at ? t.substr(0, colon + 1) + "***" + t.substr(at) : t;
}

bool parseReplacement(const std::string &endpoint, const std::string &url, Place &out, std::string &why) {
    out = {};
    const net::Endpoint *e = net::endpoint(endpoint);
    if (!e || !*e->replace) return why = "it can't have another server", false;
    if (url.size() > 1000 || std::any_of(url.begin(), url.end(), [](char c) { return static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7f; }))
        return why = "not an address", false;
    const bool https = url.rfind("https://", 0) == 0;
    if (!https && url.rfind("http://", 0) != 0) return why = "it starts with https://", false;
    const size_t from = https ? 8 : 7;
    const std::string at = url.substr(from, url.find_first_of("/?#", from) - from);
    out.port = https ? 443 : 80;
    if (at.find('@') != std::string::npos || !hostPort(at, out.host, out.port)) return why = "not an address", false;
    out.local = plugins::hostIsLocal(out.host);
    if (!https && !out.local) return why = "without encryption only a server in the local network", false;
    if (endpoint == "maps.tiles")
        for (const char *part : {"{z}", "{x}", "{y}"})
            if (url.find(part) == std::string::npos) return why = "it needs {z}, {x} and {y}", false;
    return true;
}

const Policy::Managed &Policy::managedNow() {
    struct stat st{};
    if (::stat(managed_.c_str(), &st) != 0) {
        const bool gone = errno == ENOENT || errno == ENOTDIR;
        m_ = {};
        m_.broken = !gone;
        return m_;
    }
    const long long mtime = st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    if (mtime == m_.mtime && st.st_size == m_.size) return m_;
    m_ = {};
    m_.mtime = mtime, m_.size = st.st_size;
    m_.broken = !rulesOf(managed_, m_.rules);
    if (m_.broken) logf("%s can't be read or isn't right: everything is refused until it is", managed_.c_str());
    return m_;
}

const Rules &Policy::personNow(uid_t uid) {
    const auto it = people_.find(uid);
    if (it != people_.end()) return it->second;
    Rules r;
    rulesOf(state_ + "/" + std::to_string(uid) + "/policy.json", r);
    r.locked = false;
    return people_[uid] = std::move(r);
}

Policy::Says Policy::ask(uid_t uid, const std::string &who, const std::string &host) {
    std::lock_guard<std::mutex> l(mu_);
    const Managed &m = managedNow();
    if (m.broken || covers(m.rules.off, who, host)) return Says::Managed;
    return covers(personNow(uid).off, who, host) ? Says::Off : Says::Yes;
}

std::string Policy::route(uid_t uid, const std::string &who) {
    std::lock_guard<std::mutex> l(mu_);
    const std::string *w = way(managedNow().rules.route, who);
    if (!w) w = way(personNow(uid).route, who);
    return w && *w != "direct" ? *w : std::string();
}

bool Policy::unmetered(uid_t uid, const std::string &who) {
    std::lock_guard<std::mutex> l(mu_);
    for (const auto *s : {&managedNow().rules.unmetered, &personNow(uid).unmetered})
        if (s->count(who) || s->count("*")) return true;
    return false;
}

std::string Policy::replaced(uid_t uid, const std::string &endpoint) {
    std::lock_guard<std::mutex> l(mu_);
    for (const auto *r : {&managedNow().rules.replace, &personNow(uid).replace})
        if (const auto i = r->find(endpoint); i != r->end()) return i->second;
    return {};
}

bool Policy::set(uid_t uid, const std::string &key, bool off, std::string &why) {
    if (!validKey(key)) return why = "bad key", false;
    std::lock_guard<std::mutex> l(mu_);
    Rules next = personNow(uid);
    if (off) next.off.insert(key);
    else next.off.erase(key);
    return save(uid, std::move(next), why);
}

bool Policy::setRoute(uid_t uid, const std::string &key, const std::string &route, std::string &why) {
    Route parsed;
    if (!validWho(key)) return why = "bad key", false;
    if (!route.empty() && !parseRoute(route, parsed, why)) return false;
    std::lock_guard<std::mutex> l(mu_);
    Rules next = personNow(uid);
    if (route.empty()) next.route.erase(key);
    else next.route[key] = route;
    return save(uid, std::move(next), why);
}

bool Policy::setUnmetered(uid_t uid, const std::string &key, bool on, std::string &why) {
    if (!validWho(key)) return why = "bad key", false;
    std::lock_guard<std::mutex> l(mu_);
    Rules next = personNow(uid);
    if (on) next.unmetered.insert(key);
    else next.unmetered.erase(key);
    return save(uid, std::move(next), why);
}

bool Policy::setReplacement(uid_t uid, const std::string &endpoint, const std::string &url, std::string &why) {
    Place parsed;
    if (!url.empty() && !parseReplacement(endpoint, url, parsed, why)) return false;
    std::lock_guard<std::mutex> l(mu_);
    Rules next = personNow(uid);
    if (url.empty()) next.replace.erase(endpoint);
    else next.replace[endpoint] = url;
    return save(uid, std::move(next), why);
}

bool Policy::save(uid_t uid, Rules next, std::string &why) {
    if (managedNow().rules.locked) return why = "locked by the administrator", false;
    if (next.off.size() > kMost || next.route.size() > kMost || next.unmetered.size() > kMost) return why = "too many", false;
    std::string text = "{";
    const auto list = [&](const char *name, const std::set<std::string> &s) {
        text += (text.size() > 1 ? ",\"" : "\"") + std::string(name) + "\":[";
        for (const std::string &k : s) text += (text.back() == '[' ? "" : ",") + json::quote(k);
        text += "]";
    };
    const auto map = [&](const char *name, const std::map<std::string, std::string> &m) {
        text += ",\"" + std::string(name) + "\":{";
        for (const auto &[k, v] : m) text += (text.back() == '{' ? "" : ",") + json::quote(k) + ":" + json::quote(v);
        text += "}";
    };
    list("off", next.off), list("unmetered", next.unmetered), map("route", next.route), map("replace", next.replace);
    text += "}\n";
    const std::string dir = state_ + "/" + std::to_string(uid), path = dir + "/policy.json", tmp = path + ".new";
    ::mkdir(dir.c_str(), 0700);
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    bool ok = fd >= 0 && ::write(fd, text.data(), text.size()) == ssize_t(text.size()) && ::fsync(fd) == 0;
    if (fd >= 0) ::close(fd);
    ok = ok && ::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) return why = "it couldn't be saved", false;
    people_[uid] = std::move(next);
    return true;
}

Rules Policy::person(uid_t uid) {
    std::lock_guard<std::mutex> l(mu_);
    return personNow(uid);
}

bool Policy::managedBroken() {
    std::lock_guard<std::mutex> l(mu_);
    return managedNow().broken;
}

Rules Policy::managed() {
    std::lock_guard<std::mutex> l(mu_);
    return managedNow().rules;
}

}  // namespace netd
