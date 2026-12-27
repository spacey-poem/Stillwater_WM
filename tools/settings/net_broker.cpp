#include "net_broker.hpp"
#include "net/client.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <map>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

namespace settings {

namespace json = stillwater::json;
namespace net = stillwater::net;

namespace {

constexpr int kRecent = 60;
constexpr size_t kRequests = 200;

std::string today() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char b[16];
    std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
    return b;
}

bool truth(const json::Value &v, const char *key) {
    const auto *b = v.get(key);
    return b && b->kind == json::Value::Bool && b->b;
}

void pairs(const json::Value &v, const char *key, std::map<std::string, std::string> &out) {
    out.clear();
    if (const auto *o = v.get(key); o && o->isObject())
        for (const auto &[k, to] : o->o)
            if (to.kind == json::Value::String) out[k] = to.s;
}

void keys(const json::Value &v, const char *key, std::set<std::string> &out) {
    out.clear();
    if (const auto *a = v.get(key); a && a->isArray())
        for (const auto &k : a->a)
            if (k.kind == json::Value::String) out.insert(k.s);
}

void drain(int fd) {
    uint64_t n;
    while (::read(fd, &n, sizeof n) > 0) {
    }
}

}  // namespace

bool NetBroker::start() {
    wakeFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), outFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wakeFd_ < 0 || outFd_ < 0) return false;
    worker_ = std::thread([this] { run(); });
    return true;
}

void NetBroker::stop() {
    {
        std::lock_guard l(mu_);
        stop_ = true;
    }
    wake();
    if (worker_.joinable()) worker_.join();
    for (int *fd : {&wakeFd_, &outFd_})
        if (*fd >= 0) ::close(*fd), *fd = -1;
}

void NetBroker::wake() {
    const uint64_t one = 1;
    if (wakeFd_ >= 0) [[maybe_unused]] const ssize_t n = ::write(wakeFd_, &one, sizeof one);
}

bool NetBroker::take(NetBrokerView &out) {
    if (outFd_ >= 0) drain(outFd_);
    std::lock_guard l(mu_);
    if (!fresh_) return false;
    fresh_ = false;
    out = view_;
    return true;
}

void NetBroker::show(bool on) {
    {
        std::lock_guard l(mu_);
        if (shown_ == on) return;
        shown_ = on;
        if (!on) record_ = false;
    }
    wake();
}

void NetBroker::days(int n) {
    {
        std::lock_guard l(mu_);
        days_ = n;
    }
    wake();
}

void NetBroker::record(bool on) {
    {
        std::lock_guard l(mu_);
        record_ = on && shown_;
    }
    wake();
}

void NetBroker::send(std::string line) {
    {
        std::lock_guard l(mu_);
        lines_.push_back(std::move(line));
    }
    wake();
}

void NetBroker::parse(const std::string &status, const std::string &recent, const std::string &usage, NetBrokerView &out) {
    const json::Value s = json::parse(status);
    if (!s.isObject()) {
        out = {};
        out.state = NetBrokerView::Down;
        return;
    }
    out.state = s.get("kept") ? NetBrokerView::Here : NetBrokerView::Old;
    out.open = int(s.num("open"));
    out.managedBroken = truth(s, "broken");
    keys(s, "off", out.off), keys(s, "managed", out.managed);
    out.locked = truth(s, "locked"), out.ways = s.get("route") != nullptr;
    pairs(s, "route", out.route), pairs(s, "managedRoute", out.managedRoute), pairs(s, "replace", out.replace), pairs(s, "managedReplace", out.managedReplace);
    keys(s, "unmetered", out.unmetered), keys(s, "managedUnmetered", out.managedUnmetered);
    out.links.clear();
    if (const auto *l = s.get("links"); l && l->isArray())
        for (const auto &n : l->a) out.links.push_back(n.s);
    if (const auto *a = s.get("adapter"); a && a->isObject()) out.adapter = a->str("state"), out.adapterWhy = a->str("why");
    out.recent.clear(), out.usage.clear();
    if (const json::Value v = json::parse(recent); v.isArray())
        for (const auto &r : v.a) {
            if (!r.isObject() || out.recent.size() >= size_t(kRecent)) continue;
            out.recent.push_back({uint64_t(r.num("id")), r.str("who"), r.str("host"), r.str("address"), r.str("via"), r.str("result"), int(r.num("port")), truth(r, "verified"), r.num("start"),
                                  r.num("end"), r.num("up"), r.num("down")});
        }
    out.upToday = out.downToday = 0, out.refusedToday = 0;
    std::map<std::pair<std::string, std::string>, NetBrokerView::Row> sum;
    const std::string now = today();
    if (const json::Value v = json::parse(usage); v.isArray())
        for (const auto &r : v.a) {
            if (!r.isObject()) continue;
            auto &o = sum[{r.str("who"), r.str("host")}];
            o.who = r.str("who"), o.host = r.str("host");
            o.up += r.num("up"), o.down += r.num("down"), o.times += int(r.num("times")), o.refused += int(r.num("refused"));
            if (r.num("last") >= o.last) o.last = r.num("last"), o.why = r.str("why").empty() ? o.why : r.str("why");
            if (r.str("day") == now) out.upToday += r.num("up"), out.downToday += r.num("down"), out.refusedToday += int(r.num("refused"));
        }
    for (auto &[k, r] : sum) out.usage.push_back(std::move(r));
    std::stable_sort(out.usage.begin(), out.usage.end(), [](const auto &a, const auto &b) { return a.up + a.down > b.up + b.down; });
}

bool NetBroker::parseRequest(const std::string &line, NetBrokerView::Request &out) {
    const json::Value r = json::parse(line);
    if (!r.isObject() || r.str("url").empty()) return false;
    out = {r.num("time"), r.num("bytes"), r.num("ms"), r.str("who"), r.str("method"), r.str("url"), r.str("error"), int(r.num("status"))};
    return true;
}

void NetBroker::run() {
    int rec = -1;
    std::string in;
    NetBrokerView v;
    const auto drop = [&] {
        if (rec >= 0) ::close(rec);
        rec = -1;
        in.clear();
    };
    for (;;) {
        bool shown, record;
        int days;
        std::vector<std::string> lines;
        {
            std::lock_guard l(mu_);
            if (stop_) break;
            shown = shown_, record = record_, days = days_;
            lines.swap(lines_);
        }
        for (const auto &l : lines) {
            const json::Value a = json::parse(net::control(l));
            v.sent = l, v.refused = a.isObject() ? a.str("error") : "the network service doesn't answer";
        }
        if (!record) {
            drop();
            v.recording = false, v.requests.clear();
        } else if (rec < 0 && net::brokered() && (rec = net::dialBroker()) >= 0 && ::send(rec, "RECORD\n", 7, MSG_NOSIGNAL) != 7) {
            drop();
        }
        if (shown) {
            if (!net::brokered()) {
                v = {};
                v.state = NetBrokerView::None;
            } else {
                const std::string s = net::control("STATUS", 2000);
                parse(s, s.empty() ? "" : net::control("RECENT " + std::to_string(kRecent), 2000), s.empty() ? "" : net::control("USAGE " + std::to_string(days), 2000), v);
                v.recording = rec >= 0;
            }
        }
        const auto publish = [&] {
            std::lock_guard l(mu_);
            if (view_ == v) return;
            view_ = v, fresh_ = true;
            const uint64_t one = 1;
            [[maybe_unused]] const ssize_t n = ::write(outFd_, &one, sizeof one);
        };
        publish();
        // Until the next second (or for good, with the page away), or somebody wants something. What is recorded comes in between.
        for (int left = shown ? 1000 : -1;;) {
            timespec a{}, b{};
            clock_gettime(CLOCK_MONOTONIC, &a);
            pollfd p[2] = {{wakeFd_, POLLIN, 0}, {rec, POLLIN, 0}};
            const int r = ::poll(p, 2, left);
            if (r < 0 && errno != EINTR) break;
            if (r == 0) break;
            if (p[0].revents) {
                drain(wakeFd_);
                break;
            }
            if (p[1].revents) {
                char buf[16384];
                const ssize_t n = ::recv(rec, buf, sizeof buf, MSG_DONTWAIT);
                if (n > 0) in.append(buf, size_t(n));
                for (size_t nl; (nl = in.find('\n')) != std::string::npos; in.erase(0, nl + 1)) {
                    NetBrokerView::Request q;
                    if (parseRequest(in.substr(0, nl), q)) v.requests.insert(v.requests.begin(), std::move(q));
                }
                if (v.requests.size() > kRequests) v.requests.resize(kRequests);
                if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) drop();  // again with the next second
                publish();
            }
            if (left > 0) {
                clock_gettime(CLOCK_MONOTONIC, &b);
                left -= int((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
                if (left <= 0) break;
            }
        }
    }
    drop();
}

}  // namespace settings
