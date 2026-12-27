// stillwater-netd: the network broker (docs/network.md). Stillwater's own parts and the plugins' hosts reach the internet
// through it alone; it has none itself (its unit: PrivateNetwork), the dialer connects for it.
//
// A client connects to /run/stillwater-net.sock and speaks as to an HTTP proxy:
//
//   CONNECT host:port HTTP/1.1
//   X-Stillwater-Endpoint: maps.tiles           one of our own parts (libs/net/net/endpoints.hpp), or
//   X-Stillwater-App: <package id>              a plugin's host, with
//   X-Stillwater-Rule: <the rule of its list>   (plugins/net_rule.hpp; checked again here, the address too)
//   X-Stillwater-Pass: <its storage pass>       proves it is stillwater-app, Files or the interface; without: "unverified"
//
//   200, then the bytes of the connection, both ways. They are TLS: this program can't read them.
//   403 not an address it may reach   451 turned off by the person   452 by the administrator   453 not on a metered connection
//   502 can't be reached              503 too many at once
//
// The connected socket is never handed on: with it a client could disconnect and connect it to somewhere else.
//
// Any other first line is a request about the broker, answered in JSON, about the asker's own account only:
//   ROUTE <key> <route or ->        which way it goes        UNMETERED <key> on|off        REPLACE <endpoint> <address or ->    (policy.hpp).
//                     What is open under the key ends, so that nothing goes on the old way
//   REPLACED <endpoint>            {"url"}: the server the person or the administrator put in its place, for our own parts ("" none)
//   STATUS | RECENT [<how many>] | OFF <key> | ON <key>      (keys: policy.hpp). OFF ends what is open under it.
//   USAGE <days>      the kept totals (usage.hpp)             CLEAR   forgets them, and RECENT's
//   WATCH             stays: {"pid":<this program's>} (the counter's rows of it are these), then every 2 s in which something moved, {"moved":{"maps.tiles":[up,down],...}}; without what stayed
//                     on this computer, as the traffic counter (system/netmon) does
//   RECORD            stays: each request our parts and plugins tell of (DETAIL), as long as this is open. Never kept
//   RECORDING         whether somebody is: only then do they tell
//   FIND <tab> <package id> <tab> pass <tab> <type> ...    servers on the local network that say they are there ("_mqtt._tcp"), for the
//                     host's card where the person picks one: {"name","host","address","port","type"} each, for a minute; or {"error"}.
//                     Kept in the log as a connection to that type; off with the plugin, or for all with lan.find
//   DETAIL <tab> who <tab> pass <tab> method <tab> address <tab> status <tab> bytes <tab> ms <tab> error
//
// Which way a connection goes: ways.hpp.
//
//   stillwater-netd [--socket P] [--dialer P] [--state DIR] [--managed FILE]     (tests; else systemd's and the installed)
#include "common.hpp"
#include "policy.hpp"
#include "usage.hpp"
#include "ways.hpp"

#include "net/endpoints.hpp"
#include "net/mdns.hpp"
#include "plugins/net_rule.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <fcntl.h>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <poll.h>
#include <sstream>
#include <thread>

namespace {

using namespace netd;
namespace plugins = stillwater::plugins;
namespace net = stillwater::net;

struct Config {
    std::string socket, dialer = "/run/stillwater-net/dialer.sock", state = "/var/lib/stillwater-net", managed = "/etc/stillwater/network.json";
    std::string storaged = "/run/stillwater-storaged.sock", metered;  // metered: a file that is there while it is (tests)
} cfg;

constexpr size_t kPerUid = 128, kTotal = 512, kKeep = 500;
constexpr size_t kMaxHead = 8192;

std::unique_ptr<Policy> policy;
std::unique_ptr<Usage> usage;

// ---- what is open and what was ----

struct Conn {
    uint64_t id = 0;
    uid_t uid = 0;
    std::string who, host, ip, via, result = "open";  // open | closed | cut | why it was refused
    int port = 0;
    bool verified = false;
    long long startMs = 0, endMs = 0;  // wall clock
    std::atomic<uint64_t> up{0}, down{0};
    std::atomic<bool> cut{false};
    uint64_t upKept = 0, downKept = 0;  // of those, what usage has
    int wake[2] = {-1, -1};  // cut(): the relay's poll ends
};
using ConnRef = std::shared_ptr<Conn>;

std::mutex mu;
std::list<ConnRef> open_;
std::map<uid_t, std::deque<ConnRef>> past;
std::map<uid_t, size_t> perUid;
size_t total = 0;
uint64_t nextId = 1;
std::condition_variable news;  // a connection was opened, or something is to be saved

// What each asker moved since the start, over the connections that have ended (WATCH). Not what stayed on this computer.
using Moved = std::map<std::string, std::pair<uint64_t, uint64_t>>;
std::map<uid_t, Moved> movedBefore;
std::map<uid_t, std::vector<int>> viewers;  // RECORD's

long long wallMs() {
    timespec t{};
    clock_gettime(CLOCK_REALTIME, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

// Into the kept totals, what it moved since the last time. (mu held)
void keep(Conn &c) {
    const uint64_t up = c.up, down = c.down;
    usage->bytes(c.uid, c.who, c.host, up - c.upKept, down - c.downKept);
    c.upKept = up, c.downKept = down;
}

bool stayedHere(const Conn &c) { return !c.ip.empty() && plugins::addressKind(c.ip) == plugins::AddressKind::Machine; }

Moved movedBy(uid_t uid) {  // (mu held)
    Moved m = movedBefore[uid];
    for (const auto &c : open_)
        if (c->uid == uid && !stayedHere(*c)) m[c->who].first += c->up, m[c->who].second += c->down;
    return m;
}

void ended(const ConnRef &c, const std::string &how) {
    std::lock_guard<std::mutex> l(mu);
    c->result = how, c->endMs = wallMs();
    keep(*c);
    if (how != "closed" && how != "cut") usage->refused(c->uid, c->who, c->host, how);
    if ((c->up || c->down) && !stayedHere(*c)) {
        Moved &m = movedBefore[c->uid];
        auto &n = m.size() < Usage::kPairs ? m[c->who] : m["other"];
        n.first += c->up, n.second += c->down;
    }
    news.notify_all();
    open_.remove(c);
    auto &p = past[c->uid];
    p.push_back(c);
    if (p.size() > kKeep) p.pop_front();
}

std::string row(const Conn &c) {
    return "{\"id\":" + std::to_string(c.id) + ",\"who\":" + quoted(c.who) + ",\"verified\":" + (c.verified ? "true" : "false") + ",\"host\":" + quoted(c.host) +
           ",\"port\":" + std::to_string(c.port) + ",\"address\":" + quoted(c.ip) + ",\"via\":" + quoted(c.via) + ",\"start\":" + std::to_string(c.startMs) + ",\"end\":" + std::to_string(c.endMs) +
           ",\"up\":" + std::to_string(c.up) + ",\"down\":" + std::to_string(c.down) + ",\"result\":" + quoted(c.result) + "}";
}

std::string map(const std::map<std::string, std::string> &m) {
    std::string o = "{";
    for (const auto &[k, v] : m) o += (o.size() > 1 ? "," : "") + quoted(k) + ":" + quoted(v);
    return o + "}";
}

template <class T> std::string list(const T &v) {
    std::string o = "[";
    for (const auto &s : v) o += (o.size() > 1 ? "," : "") + quoted(s);
    return o + "]";
}

// ---- who asks ----

// The storage daemon knows whether that pass is this process's (docs/storage.md). Asked once a process: it may be busy.
bool passHolds(const ucred &who, const std::string &pass) {
    if (pass.empty() || pass.size() > 200) return false;
    static std::mutex m;
    static std::deque<std::string> known;
    const std::string key = std::to_string(who.uid) + " " + std::to_string(who.pid) + " " + pass;
    {
        std::lock_guard<std::mutex> l(m);
        if (std::find(known.begin(), known.end(), key) != known.end()) return true;
    }
    const int c = connectTo(cfg.storaged);
    if (c < 0) return false;
    timeouts(c, 10);
    char buf[64] = "";
    const bool ok = sendAll(c, "CHECK-PASS " + std::to_string(who.uid) + " " + std::to_string(who.pid) + "\n" + pass) && ::shutdown(c, SHUT_WR) == 0 &&
                    ::read(c, buf, sizeof buf - 1) >= 2 && std::strncmp(buf, "OK", 2) == 0;
    ::close(c);
    if (ok) {
        std::lock_guard<std::mutex> l(m);
        known.push_back(key);
        if (known.size() > 256) known.pop_front();
    }
    return ok;
}

struct Request {
    std::string host, endpoint, app, rule, pass;
    int port = 0;
};

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}

bool parse(const std::string &head, Request &r) {
    std::istringstream in(head);
    std::string line, target;
    std::getline(in, line);
    if (line.compare(0, 8, "CONNECT ") != 0) return false;
    target = line.substr(8, line.find(' ', 8) - 8);
    const size_t colon = target.rfind(':');
    if (colon == std::string::npos || colon == 0 || target.size() - colon > 6) return false;
    for (size_t i = colon + 1; i < target.size(); ++i) {
        if (target[i] < '0' || target[i] > '9') return false;
        r.port = r.port * 10 + (target[i] - '0');
    }
    r.host = lower(target.substr(0, colon));
    if (r.host.size() > 2 && r.host.front() == '[' && r.host.back() == ']') r.host = r.host.substr(1, r.host.size() - 2);
    if (r.host.size() > 1 && r.host.back() == '.') r.host.pop_back();  // the root's dot: the same name, past no switch
    const bool v6 = r.host.find(':') != std::string::npos;
    if (r.host.empty() || r.host.size() > 253 || r.port <= 0 || r.port > 65535) return false;
    for (const char c : r.host)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || (v6 && c == ':'))) return false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t c = line.find(':');
        if (c == std::string::npos) continue;
        const std::string name = lower(line.substr(0, c));
        const size_t at = line.find_first_not_of(' ', c + 1);
        const std::string value = at == std::string::npos ? "" : line.substr(at);
        if (name == "x-stillwater-endpoint") r.endpoint = value;
        else if (name == "x-stillwater-app") r.app = value;
        else if (name == "x-stillwater-rule") r.rule = value;
        else if (name == "x-stillwater-pass") r.pass = value;
    }
    return true;
}

// The rule the host goes by: the plugin's own, or what the endpoint is for. False and why not.
bool ruleFor(const Request &r, const std::string &replaced, plugins::NetRule &rule, std::string &why) {
    if (!r.app.empty()) {
        if (r.app.size() > 128 || !validKey(r.app) || r.app.find_first_of("/:") != std::string::npos) return why = "a bad plugin id", false;
        if (!plugins::parseNetRule(r.rule, rule, why)) return false;
        if (!plugins::netAllowed({rule}, rule.https ? "https" : rule.tcp ? "tcp" : "http", r.host, uint16_t(r.port))) return why = "not on the plugin's list", false;
        return true;
    }
    const net::Endpoint *e = net::endpoint(r.endpoint);
    if (!e) return why = "no such endpoint", false;
    if (!replaced.empty()) {
        Place p;
        if (!parseReplacement(r.endpoint, replaced, p, why)) return false;
        if (r.host != p.host || r.port != p.port) return why = "not the server put in the place of " + r.endpoint + "'s", false;
        rule = {};
        rule.host = rule.text = p.host, rule.port = uint16_t(p.port), rule.local = p.local;
        return true;
    }
    const std::string_view hosts = e->hosts;
    if (hosts != "*" && (" " + std::string(hosts) + " ").find(" " + r.host + " ") == std::string::npos) return why = "not an address of " + r.endpoint, false;
    rule = {};
    rule.host = rule.text = r.host;
    rule.port = uint16_t(r.port);
    rule.local = e->lan;  // the person's own choice of an address: this computer and the local network too
    if (!e->lan && r.port != 443) return why = "only https", false;
    return true;
}

// ---- the bytes ----

void nonblocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

struct Way {
    int from, to;
    std::atomic<uint64_t> &count;
    char buf[65536];
    size_t at = 0, have = 0;
    bool eof = false, done = false;  // read to its end; and said so to the other side

    Way(int f, int t, std::atomic<uint64_t> &c) : from(f), to(t), count(c) {}
    // false: the connection is broken.
    bool step() {
        for (int round = 0; round < 16; ++round) {
            if (have) {
                const ssize_t n = ::send(to, buf + at, have, MSG_NOSIGNAL);
                if (n < 0) return errno == EAGAIN || errno == EINTR;
                at += size_t(n), have -= size_t(n), count += uint64_t(n);
                if (have) return true;
            }
            if (eof) {
                if (!done) ::shutdown(to, SHUT_WR), done = true;
                return true;
            }
            at = 0;
            const ssize_t n = ::read(from, buf, sizeof buf);
            if (n < 0) return errno == EAGAIN || errno == EINTR;
            if (n == 0) eof = true;
            else have = size_t(n);
        }
        return true;
    }
};

void relay(int client, int server, Conn &c) {
    nonblocking(client), nonblocking(server);
    const auto up = std::make_unique<Way>(client, server, c.up), down = std::make_unique<Way>(server, client, c.down);
    while (!c.cut && !(up->done && down->done)) {
        pollfd p[3] = {{client, 0, 0}, {server, 0, 0}, {c.wake[0], POLLIN, 0}};
        for (Way *w : {up.get(), down.get()}) {
            if (w->done) continue;
            if (w->have) p[w->to == client ? 0 : 1].events |= POLLOUT;
            else p[w->from == client ? 0 : 1].events |= POLLIN;
        }
        // Nothing wanted of one: poll would say again and again that it has hung up.
        bool gone[2];
        for (int i = 0; i < 2; ++i)
            if (!p[i].events) p[i].fd = -1;
        if (::poll(p, 3, 60000) < 0 && errno != EINTR) break;
        for (int i = 0; i < 2; ++i) gone[i] = p[i].fd >= 0 && (p[i].revents & POLLERR);
        if (c.cut || gone[0] || gone[1]) break;
        if (!up->step() || !down->step()) break;
        // The client has let go of it: nobody is left to read.
        pollfd q{client, 0, 0};
        if (::poll(&q, 1, 0) > 0 && (q.revents & POLLHUP) && !up->have) break;
    }
}

// ---- one connection ----

void answer(int fd, int code, const char *text) {
    sendAll(fd, "HTTP/1.1 " + std::to_string(code) + " " + text + "\r\n" + (code == 200 ? "" : "Content-Length: 0\r\nConnection: close\r\n") + "\r\n");
}

void tunnel(int fd, const ucred &who, const std::string &head) {
    Request r;
    if (!parse(head, r)) return answer(fd, 400, "Bad request");
    auto c = std::make_shared<Conn>();
    c->uid = who.uid, c->host = r.host, c->port = r.port, c->startMs = wallMs();
    c->who = r.app.empty() ? r.endpoint.substr(0, 64) : "app:" + r.app.substr(0, 128);
    c->verified = !r.app.empty() && passHolds(who, r.pass);
    {
        std::lock_guard<std::mutex> l(mu);
        c->id = nextId++;
        open_.push_back(c);
    }
    const auto refuse = [&](int code, const char *text, const std::string &why) {
        ended(c, why);
        answer(fd, code, text);
    };
    plugins::NetRule rule;
    std::string why;
    if (!ruleFor(r, r.app.empty() ? policy->replaced(who.uid, r.endpoint) : "", rule, why)) return refuse(403, "Not allowed", why);
    const auto allowed = [&] {
        switch (policy->ask(who.uid, c->who, r.host)) {
        case Policy::Says::Yes: return true;
        case Policy::Says::Off: return refuse(451, "Turned off", "turned off"), false;
        case Policy::Says::Managed: return refuse(452, "Turned off by the administrator", "turned off by the administrator"), false;
        }
        return false;
    };
    if (!allowed()) return;
    if (policy->unmetered(who.uid, c->who) && metered()) return refuse(453, "Metered", "not on a metered connection");
    const auto to = [&](const std::string &ip, const std::string &via) {
        std::lock_guard<std::mutex> l(mu);  // RECENT reads it
        c->ip = ip, c->via = via;
    };
    Reached at;
    const int server = reach(rule, r.host, r.port, policy->route(who.uid, c->who), to, at);
    if (server < 0) return refuse(at.code, at.code == 403 ? "Not allowed" : "Can't be reached", at.why);
    // Switched off while it was being connected: OFF found nothing to end then.
    bool piped;
    {
        std::lock_guard<std::mutex> l(mu);
        piped = ::pipe2(c->wake, O_CLOEXEC | O_NONBLOCK) == 0;
    }
    if (!piped || c->cut) {
        refuse(piped ? 451 : 503, piped ? "Turned off" : "Too many", piped ? "turned off" : "too many open");
        ::close(server);
    } else if (!allowed()) {
        ::close(server);
    } else {
        {
            std::lock_guard<std::mutex> l(mu);
            usage->connected(c->uid, c->who, c->host);
            news.notify_all();
        }
        answer(fd, 200, "OK");
        relay(fd, server, *c);
        ::close(server);
        ended(c, c->cut ? "cut" : "closed");
    }
    std::lock_guard<std::mutex> l(mu);
    for (int &w : c->wake)
        if (w >= 0) ::close(w), w = -1;
}

bool under(const std::string &key, const Conn &c) { return key == "*" || (key == "lan.find" && c.port == 5353 && c.host[0] == '_') || key == c.who || key == c.who + "/" + c.host || key == "host:" + c.host; }

// Ends what is open of that person's and `which`.
void cutAll(uid_t uid, const std::function<bool(const Conn &)> &which) {
    std::lock_guard<std::mutex> l(mu);
    for (const auto &c : open_)
        if (c->uid == uid && which(*c)) {
            c->cut = true;
            if (c->wake[1] >= 0) [[maybe_unused]] const ssize_t n = ::write(c->wake[1], "x", 1);
        }
}

// The connection became a metered one: what isn't to go on there ends.
void meter() {
    for (;;) {
        ::sleep(cfg.metered.empty() ? 10 : 1);
        std::vector<ConnRef> all;
        {
            std::unique_lock<std::mutex> l(mu);
            news.wait(l, [] { return !open_.empty(); });
            all.assign(open_.begin(), open_.end());
        }
        all.erase(std::remove_if(all.begin(), all.end(), [](const ConnRef &c) { return !policy->unmetered(c->uid, c->who); }), all.end());
        if (all.empty() || !metered()) continue;
        for (const ConnRef &x : all) cutAll(x->uid, [&](const Conn &c) { return &c == x.get(); });
    }
}

// Until its client goes: nobody has more to say.
bool gone(int fd, int ms) {
    pollfd p{fd, POLLIN, 0};
    char b[64];
    return ::poll(&p, 1, ms) > 0 && ::read(fd, b, sizeof b) <= 0;
}

void watch(int fd, uid_t uid) {
    Moved last;
    {
        std::lock_guard<std::mutex> l(mu);
        last = movedBy(uid);
    }
    bool here = sendAll(fd, "{\"pid\":" + std::to_string(::getpid()) + "}\n");
    while (here) {
        Moved now;
        {
            // Nothing open: nothing to look at every 2 s.
            std::unique_lock<std::mutex> l(mu);
            news.wait_for(l, std::chrono::seconds(30), [&] {
                return movedBefore[uid] != last || std::any_of(open_.begin(), open_.end(), [&](const ConnRef &c) { return c->uid == uid; });
            });
        }
        if (gone(fd, 2000)) break;
        {
            std::lock_guard<std::mutex> l(mu);
            now = movedBy(uid);
        }
        std::string out;
        for (const auto &[k, n] : now) {
            const auto &was = last[k];
            if (n == was) continue;
            out += (out.empty() ? "" : ",") + quoted(k) + ":[" + std::to_string(n.first - was.first) + "," + std::to_string(n.second - was.second) + "]";
        }
        last = std::move(now);
        if (!out.empty()) here = sendAll(fd, "{\"moved\":{" + out + "}}\n");
    }
}

void record(int fd, uid_t uid) {
    {
        std::lock_guard<std::mutex> l(mu);
        if (!sendAll(fd, "{\"ok\":true}\n")) return;
        viewers[uid].push_back(fd);
    }
    while (!gone(fd, -1)) {
    }
    std::lock_guard<std::mutex> l(mu);
    auto &v = viewers[uid];
    v.erase(std::remove(v.begin(), v.end(), fd), v.end());
    if (v.empty()) viewers.erase(uid);
}

std::vector<std::string> tabs(const std::string &line) {
    std::vector<std::string> f;
    for (size_t at = 0; at <= line.size();) {
        const size_t t = std::min(line.find('\t', at), line.size());
        f.push_back(line.substr(at, t - at));
        at = t + 1;
    }
    return f;
}

void find(int fd, const ucred &who, const std::string &line) {
    const auto f = tabs(line);
    const auto fail = [&](const std::string &why) { sendAll(fd, "{\"error\":" + quoted(why) + "}\n"); };
    if (f.size() != 4 || f[1].size() > 128 || !validKey(f[1]) || f[1].find_first_of("/:") != std::string::npos) return fail("bad request");
    std::istringstream in(f[3]);
    std::vector<std::string> types;
    for (std::string t; in >> t; types.push_back(t))
        if (!net::mdnsType(t) || types.size() == 8) return fail("bad request");
    if (types.empty()) return fail("bad request");
    auto c = std::make_shared<Conn>();
    c->uid = who.uid, c->host = types[0], c->port = 5353, c->startMs = wallMs(), c->who = "app:" + f[1], c->verified = passHolds(who, f[2]);
    {
        std::lock_guard<std::mutex> l(mu);
        c->id = nextId++;
        open_.push_back(c);
        // (Ended by OFF as any other.)
        if (::pipe2(c->wake, O_CLOEXEC | O_NONBLOCK) != 0) c->cut = true;
    }
    std::string how = "closed";
    for (const std::string &w : {c->who, std::string("lan.find")}) {
        const auto says = policy->ask(who.uid, w, types[0]);
        if (says != Policy::Says::Yes && how == "closed") how = says == Policy::Says::Off ? "turned off" : "turned off by the administrator";
    }
    const int d = how == "closed" ? connectTo(cfg.dialer) : -1;
    if (how == "closed" && (d < 0 || !sendAll(d, "FIND " + f[3] + "\n"))) how = "the dialer isn't there";
    if (how != "closed") fail(how);
    else sendAll(fd, "{\"ok\":true}\n");
    std::string got;
    while (how == "closed" && !c->cut) {
        pollfd p[3] = {{fd, POLLIN, 0}, {d, POLLIN, 0}, {c->wake[0], POLLIN, 0}};
        if (::poll(p, 3, -1) < 0 && errno != EINTR) break;
        if (p[0].revents || p[2].revents) break;  // it goes, or is ended
        char buf[4096];
        const ssize_t n = p[1].revents ? ::read(d, buf, sizeof buf) : -1;
        if (p[1].revents && n <= 0) break;
        if (n > 0) got.append(buf, size_t(n));
        for (size_t nl; (nl = got.find('\n')) != std::string::npos; got.erase(0, nl + 1)) {
            std::istringstream l(got.substr(0, nl));
            std::string ip, host, type, name;
            int port = 0;
            l >> ip >> port >> host >> type;
            std::getline(l >> std::ws, name);
            // Only what is in the local network: not this computer by another's word, nor a server on the internet.
            if (plugins::addressKind(ip) != plugins::AddressKind::Network || port <= 0) continue;
            sendAll(fd, "{\"name\":" + stillwater::json::quote(name) + ",\"host\":" + quoted(host) + ",\"address\":" + quoted(ip) + ",\"port\":" + std::to_string(port) + ",\"type\":" + quoted(type) + "}\n");
        }
        if (got.size() > 65536) break;
    }
    if (d >= 0) ::close(d);
    ended(c, c->cut ? "cut" : how);
    std::lock_guard<std::mutex> l(mu);
    for (int &w : c->wake)
        if (w >= 0) ::close(w), w = -1;
}

// "DETAIL\twho\tpass\tmethod\taddress\tstatus\tbytes\tms\terror": to who records, or nowhere.
void detail(const ucred &who, const std::string &line) {
    const std::vector<std::string> f = tabs(line);
    if (f.size() != 9 || f[1].size() > 140) return;
    {
        std::lock_guard<std::mutex> l(mu);
        if (!viewers.count(who.uid)) return;
    }
    const auto number = [](const std::string &s) { return !s.empty() && s.size() < 16 && s.find_first_not_of("0123456789") == std::string::npos ? s : std::string("0"); };
    const std::string out = "{\"time\":" + std::to_string(wallMs()) + ",\"who\":" + quoted(f[1]) + ",\"verified\":" + (f[1].rfind("app:", 0) == 0 && passHolds(who, f[2]) ? "true" : "false") +
                            ",\"method\":" + quoted(f[3]) + ",\"url\":" + quoted(f[4]) + ",\"status\":" + number(f[5]) + ",\"bytes\":" + number(f[6]) + ",\"ms\":" + number(f[7]) +
                            ",\"error\":" + quoted(f[8]) + "}\n";
    std::lock_guard<std::mutex> l(mu);
    const auto v = viewers.find(who.uid);
    if (v == viewers.end()) return;
    for (const int fd : v->second) {
        // One that doesn't read misses some; half a line ends it.
        const ssize_t n = ::send(fd, out.data(), out.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0 && size_t(n) < out.size()) ::shutdown(fd, SHUT_RDWR);
    }
}

void command(int fd, const ucred &who, std::string line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    const size_t sp = line.find(' ');
    const std::string verb = line.substr(0, sp), arg = sp == std::string::npos ? "" : line.substr(sp + 1);
    if (line.compare(0, 7, "DETAIL\t") == 0) return detail(who, line);
    if (line.compare(0, 5, "FIND\t") == 0) return find(fd, who, line);
    if (verb == "WATCH") return watch(fd, who.uid);
    if (verb == "RECORD") return record(fd, who.uid);
    std::string out;
    if (verb == "STATUS") {
        size_t n = 0;
        {
            std::lock_guard<std::mutex> l(mu);
            for (const auto &c : open_) n += c->uid == who.uid;
        }
const Rules mine = policy->person(who.uid), theirs = policy->managed();
        const auto routes = [](std::map<std::string, std::string> m) {
            for (auto &[k, r] : m) r = shownRoute(r);
            return m;
        };
        out = "{\"kept\":" + std::to_string(Usage::kDays) + ",\"open\":" + std::to_string(n) + ",\"off\":" + list(mine.off) + ",\"managed\":" + list(theirs.off) +
              ",\"broken\":" + (policy->managedBroken() ? "true" : "false") + ",\"locked\":" + (theirs.locked ? "true" : "false") + ",\"route\":" + map(routes(mine.route)) +
              ",\"managedRoute\":" + map(routes(theirs.route)) + ",\"unmetered\":" + list(mine.unmetered) + ",\"managedUnmetered\":" + list(theirs.unmetered) +
              ",\"replace\":" + map(mine.replace) + ",\"managedReplace\":" + map(theirs.replace) + ",\"links\":" + list(links()) + ",\"adapter\":" + adapterJson() + "}";
    } else if (verb == "RECENT") {
        std::lock_guard<std::mutex> l(mu);
        size_t room = arg.empty() ? SIZE_MAX : size_t(std::clamp(std::atoi(arg.c_str()), 1, 1000));
        out = "[";
        for (const auto &c : open_)
            if (c->uid == who.uid && room && room--) out += (out.size() > 1 ? "," : "") + row(*c);
        const auto &p = past[who.uid];
        for (auto i = p.rbegin(); i != p.rend() && room; ++i, --room) out += (out.size() > 1 ? "," : "") + row(**i);
        out += "]";
    } else if (verb == "RECORDING") {
        std::lock_guard<std::mutex> l(mu);
        out = viewers.count(who.uid) ? "{\"on\":true}" : "{\"on\":false}";
    } else if (verb == "USAGE") {
        {
            std::lock_guard<std::mutex> l(mu);
            for (const auto &c : open_)
                if (c->uid == who.uid) keep(*c);
        }
        out = usage->json(who.uid, std::atoi(arg.c_str()));
    } else if (verb == "CLEAR") {
        std::lock_guard<std::mutex> l(mu);
        for (const auto &c : open_)
            if (c->uid == who.uid) keep(*c);
        past.erase(who.uid);
        usage->clear(who.uid);
        news.notify_all();
        out = "{\"ok\":true}";
    } else if (verb == "REPLACED") {
        out = "{\"url\":" + quoted(policy->replaced(who.uid, arg)) + "}";
    } else if (verb == "ROUTE" || verb == "UNMETERED" || verb == "REPLACE") {
        const size_t gap = arg.find(' ');
        const std::string key = arg.substr(0, gap), value = gap == std::string::npos ? "" : arg.substr(gap + 1), given = value == "-" ? "" : value;
        std::string why;
        const bool ok = value.empty()          ? (why = "bad request", false)
                        : verb == "ROUTE"      ? policy->setRoute(who.uid, key, given, why)
                        : verb == "REPLACE"    ? policy->setReplacement(who.uid, key, given, why)
                        : value == "on" || value == "off" ? policy->setUnmetered(who.uid, key, value == "on", why)
                                               : (why = "bad request", false);
        if (ok && verb != "UNMETERED") cutAll(who.uid, [&](const Conn &c) { return under(key, c); });
        out = ok ? "{\"ok\":true}" : "{\"error\":" + quoted(why) + "}";
    } else if (verb == "OFF" || verb == "ON") {
        std::string why;
        if (!policy->set(who.uid, arg, verb == "OFF", why)) {
            out = "{\"error\":" + quoted(why) + "}";
        } else {
            if (verb == "OFF") cutAll(who.uid, [&](const Conn &c) { return under(arg, c); });
            out = "{\"ok\":true}";
        }
    } else {
        out = "{\"error\":\"unknown request\"}";
    }
    sendAll(fd, out + "\n");
}

void serve(int fd, ucred who) {
    timeouts(fd, 5);
    std::string head;
    char buf[2048];
    const long long until = nowMs() + 5000;
    bool whole = false, proxy = false;
    // Up to the blank line and no further: what follows is the connection's. (A client says nothing after it before the 200.)
    while (!whole && head.size() < kMaxHead && nowMs() < until) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        head.append(buf, size_t(n));
        proxy = head.compare(0, std::min<size_t>(head.size(), 8), "CONNECT ", std::min<size_t>(head.size(), 8)) == 0;
        whole = proxy ? head.find("\r\n\r\n") != std::string::npos : head.find('\n') != std::string::npos;
    }
    if (whole) {
        if (proxy) tunnel(fd, who, head.substr(0, head.find("\r\n\r\n") + 2));
        else command(fd, who, head.substr(0, head.find('\n')));
    }
    ::close(fd);
    std::lock_guard<std::mutex> l(mu);
    --total;
    if (--perUid[who.uid] == 0) perUid.erase(who.uid);
}

// The kept totals, a minute after something changed.
void saver() {
    for (;;) {
        {
            std::unique_lock<std::mutex> l(mu);
            news.wait(l, [] { return !open_.empty() || usage->dirty(); });
        }
        ::sleep(60);
        {
            std::lock_guard<std::mutex> l(mu);
            for (const auto &c : open_) keep(*c);
        }
        usage->save();
    }
}

}  // namespace

int main(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i], v = argv[i + 1];
        if (a == "--socket") cfg.socket = v;
        else if (a == "--dialer") cfg.dialer = v;
        else if (a == "--state") cfg.state = v;
        else if (a == "--managed") cfg.managed = v;
        else if (a == "--storaged") cfg.storaged = v;
        else if (a == "--adapter") waysCfg.adapter = v, waysCfg.adapterState = v + ".state";
        else if (a == "--metered") cfg.metered = v;
        else return logf("unknown option %s", a.c_str()), 2;
    }
    std::signal(SIGPIPE, SIG_IGN);
    waysCfg.dialer = cfg.dialer, waysCfg.metered = cfg.metered;
    policy = std::make_unique<Policy>(cfg.state, cfg.managed);
    usage = std::make_unique<Usage>(cfg.state);
    // Told to end: what was counted is written first. (Blocked before any thread is there, so that it is this one's.)
    sigset_t end;
    sigemptyset(&end), sigaddset(&end, SIGTERM), sigaddset(&end, SIGINT);
    pthread_sigmask(SIG_BLOCK, &end, nullptr);
    std::thread([end] {
        int sig;
        while (sigwait(&end, &sig) != 0) {
        }
        {
            std::lock_guard<std::mutex> l(mu);
            for (const auto &c : open_) keep(*c);
        }
        usage->save();
        ::_exit(0);
    }).detach();
    std::thread(saver).detach();
    std::thread(meter).detach();
    const int l = listenOn(cfg.socket, 0666);
    if (l < 0) return logf("no socket: %s", std::strerror(errno)), 1;
    for (;;) {
        const int fd = ::accept4(l, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno != EINTR && errno != ECONNABORTED) ::usleep(50000);
            continue;
        }
        ucred who{};
        socklen_t len = sizeof who;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &len) != 0) {
            ::close(fd);
            continue;
        }
        bool room;
        {
            std::lock_guard<std::mutex> g(mu);
            const auto it = perUid.find(who.uid);
            room = total < kTotal && (it == perUid.end() || it->second < kPerUid);
            if (room) ++total, ++perUid[who.uid];
        }
        if (room) {
            try {
                std::thread(serve, fd, who).detach();
                continue;
            } catch (...) {
                std::lock_guard<std::mutex> g(mu);
                --total, --perUid[who.uid];
            }
        }
        // (Never waits: this is the thread that takes everybody's calls.)
        static const char no[] = "HTTP/1.1 503 Too many\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        ::send(fd, no, sizeof no - 1, MSG_NOSIGNAL | MSG_DONTWAIT);
        ::close(fd);
    }
}
