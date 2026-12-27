#include "svc/net_usage.hpp"
#include "jsonw.hpp"
#include "util.hpp"
#include "wm_client.hpp"

#include "plugins/net_name.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace settingsd {

namespace {
constexpr int kKeepDays = 35;
constexpr int64_t kReresolveMs = 60000;
constexpr int64_t kSaveDelayMs = 60000;
constexpr int64_t kRetryMs = 10000;
constexpr double kListedRate = 1024;
}  // namespace

std::unique_ptr<Service> makeNetUsage(Daemon &d) { return std::make_unique<NetUsage>(d); }

void NetUsage::start() {
    sockPath_ = envOr("STILLWATER_NETMON_SOCKET",
                      envOr("MYSHELL_NETMON_SOCKET", "/run/stillwater-netmon.sock").c_str());
    jsonPath_ = telemetryDataDir() + "/netusage.json";
    base_ = load(jsonPath_);
    connect();
    retry_ = d_.loop.timer(kRetryMs, [this] {
        if (fd_ < 0) connect();
        else watchBroker();
    }, kRetryMs);
}

void NetUsage::stop() {
    save();
    disconnect();
}

void NetUsage::connect() {
    if (fd_ >= 0 || sockPath_.size() >= sizeof(sockaddr_un::sun_path)) return;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, sockPath_.c_str(), sockPath_.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return;
    }
    fd_ = fd;
    watch_ = d_.loop.watch(fd_, POLLIN, [this](short) { onReadable(); });
    watchBroker();
    changed();
}

void NetUsage::watchBroker() {
    if (broker_.fd() >= 0 || !broker_.open()) return;
    brokerWatch_ = d_.loop.watch(broker_.fd(), POLLIN, [this](short) {
        const int id = brokerWatch_;
        if (broker_.read(brokered_)) return;
        d_.loop.unwatch(id);  // it was restarted, say
        brokerWatch_ = -1;
        d_.loop.timer(1000, [this] { if (fd_ >= 0) watchBroker(); });  // then with retry_
    });
}

void NetUsage::unwatchBroker() {
    if (broker_.fd() >= 0) d_.loop.unwatch(brokerWatch_);
    brokerWatch_ = -1;
    broker_.close();
    brokered_.clear();
}

void NetUsage::disconnect() {
    if (fd_ < 0) return;
    unwatchBroker();
    d_.loop.unwatch(watch_);
    ::close(fd_);
    fd_ = -1;
    in_.clear();
    pending_.clear();
    active_.clear();
    rxRate_ = txRate_ = 0;
    changed();
}

void NetUsage::onReadable() {
    char buf[65536];
    for (;;) {
        const ssize_t n = ::recv(fd_, buf, sizeof buf, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
            disconnect();
            return;
        }
        if (n < 0) break;
        in_.append(buf, size_t(n));
    }
    size_t pos;
    while ((pos = in_.find('\n')) != std::string::npos) {
        const std::string line = trim(in_.substr(0, pos));
        in_.erase(0, pos + 1);
        if (!line.empty() && line[0] == '{') onLine(line);
    }
    if (in_.size() > (4u << 20)) in_.clear();
}

void NetUsage::onLine(const std::string &line) {
    const stillwater::json::Value o = stillwater::json::parse(line);
    if (!o.isObject()) return;
    if (o.get("tick")) {
        sweep(int(o.num("tick", 2000)));
        return;
    }
    if (!o.get("rx") || pending_.size() >= 16384) return;
    Delta d;
    d.pid = int(o.num("pid"));
    d.rx = o.num("rx");
    d.tx = o.num("tx");
    d.comm = o.str("comm");
    const auto *g = o.get("gone");
    d.gone = g && g->kind == stillwater::json::Value::Bool && g->b;
    if (d.pid > 0) pending_.push_back(std::move(d));
}

Owner NetUsage::ownerFor(const Delta &d) {
    const int64_t now = monoMs();
    auto it = pids_.find(d.pid);
    if (it != pids_.end() && now - it->second.resolvedMs < kReresolveMs) return it->second.owner;
    Owner o;
    const std::string exe = procExe(d.pid);
    if (!exe.empty()) {
        std::map<int, int> ppids;
        o = owners_.forPid(d.pid, exe, d_.wm->windowApps(), ppids);
    } else if (it != pids_.end()) {
        return it->second.owner;  // gone before it could be looked at again
    } else {
        const std::string comm = d.comm.empty() ? "unknown" : d.comm;
        o.key = "proc:" + comm;
        o.name = Owners::friendlyName(comm);
        o.iconName = comm;
        if (comm == "stillwater-netd") {  // not watched just now: at least not a stranger's name
            const auto n = stillwater::plugins::netName({});
            o.key = n.key, o.name = n.name, o.iconName = n.icon;
        }
    }
    // Looked up before the compositor's window list came: try again soon.
    const bool guess = d_.wm->connected() && !d_.wm->hasWindows();
    pids_[d.pid] = {o, guess ? now - kReresolveMs + 2000 : now};
    return o;
}

void NetUsage::count(const Owner &o, double rx, double tx, std::map<std::string, std::pair<double, double>> &moved) {
    auto &m = moved[o.key];
    m.first += rx;
    m.second += tx;
    Total &t = unsaved_[dayKey()][o.key];
    t.name = o.name;
    t.appId = o.appId;
    t.icon = o.iconName;
    t.rx += rx;
    t.tx += tx;
    if (!active_.count(o.key)) active_[o.key].owner = o;
}

void NetUsage::sweep(int intervalMs) {
    const double seconds = std::max(intervalMs, 1) / 1000.0;
    std::map<std::string, std::pair<double, double>> moved;
    const auto deltas = std::move(pending_);
    pending_.clear();
    for (const Delta &d : deltas) {
        if (d.pid == broker_.pid()) continue;  // brokered_ has it, by name
        const Owner o = ownerFor(d);
        if (d.gone) pids_.erase(d.pid);
        count(o, d.rx, d.tx, moved);
    }
    const auto through = std::move(brokered_);
    brokered_.clear();
    for (const auto &b : through) {
        auto &[o, at] = brokeredBy_[b.who];
        if (o.key.empty() || monoMs() - at >= kReresolveMs) {
            const auto n = stillwater::plugins::netName(b.who);
            o.key = n.key, o.name = n.name, o.appId = n.appId, o.iconName = n.icon;
            at = monoMs();
        }
        count(o, double(b.down), double(b.up), moved);
    }
    if (!moved.empty() && !saveTimer_) saveTimer_ = d_.loop.timer(kSaveDelayMs, [this] {
        saveTimer_ = 0;
        save();
    });

    rxRate_ = txRate_ = 0;
    for (auto it = active_.begin(); it != active_.end();) {
        const auto m = moved.count(it->first) ? moved[it->first] : std::pair<double, double>{0, 0};
        it->second.rxRate = 0.5 * it->second.rxRate + 0.5 * (m.first / seconds);
        it->second.txRate = 0.5 * it->second.txRate + 0.5 * (m.second / seconds);
        if (it->second.rxRate < 1 && it->second.txRate < 1) {
            it = active_.erase(it);
            continue;
        }
        rxRate_ += it->second.rxRate;
        txRate_ += it->second.txRate;
        ++it;
    }
    for (auto &fn : swept_) fn();
    const std::string s = state();
    if (s != lastState_) {
        lastState_ = s;
        changed();
    }
}

std::string NetUsage::state() const {
    std::vector<const Active *> list;
    for (const auto &[k, a] : active_)
        if (a.rxRate + a.txRate >= kListedRate) list.push_back(&a);
    std::sort(list.begin(), list.end(), [](auto *a, auto *b) { return a->rxRate + a->txRate > b->rxRate + b->txRate; });
    JsonW j;
    j.beginObj().boolean("available", fd_ >= 0).num("rxRate", std::round(rxRate_)).num("txRate", std::round(txRate_));
    j.beginArr("now");
    for (const Active *a : list) {
        j.beginObj().str("key", a->owner.key).str("name", a->owner.name).str("appId", a->owner.appId)
            .str("iconName", a->owner.iconName).num("rxRate", std::round(a->rxRate)).num("txRate", std::round(a->txRate)).endObj();
    }
    j.endArr().endObj();
    return j.done();
}

NetUsage::Days NetUsage::load(const std::string &path) {
    Days days;
    std::string text;
    if (!readFile(path, text)) return days;
    const stillwater::json::Value root = stillwater::json::parse(text);
    const stillwater::json::Value *d = root.get("days");
    if (!d || !d->isObject()) return days;
    for (const auto &[day, apps] : d->o) {
        if (!apps.isObject()) continue;
        auto &m = days[day];
        for (const auto &[key, a] : apps.o)
            m[key] = Total{a.str("name"), a.str("appId"), a.str("icon"), a.num("rx"), a.num("tx")};
    }
    return days;
}

NetUsage::Days NetUsage::merged() const {
    Days out = base_;
    for (const auto &[day, apps] : unsaved_) {
        auto &m = out[day];
        for (const auto &[k, t] : apps) {
            Total &dst = m[k];
            dst.name = t.name;
            dst.appId = t.appId;
            dst.icon = t.icon;
            dst.rx += t.rx;
            dst.tx += t.tx;
        }
    }
    return out;
}

void NetUsage::save() {
    if (unsaved_.empty() || jsonPath_.empty()) return;
    base_ = load(jsonPath_);  // as it is now: another writer's reset stays
    Days days = merged();
    const std::string oldest = dayKey(-(kKeepDays - 1));
    JsonW j;
    j.beginObj().num("version", 1).beginObj("days");
    for (auto it = days.begin(); it != days.end();) {
        if (it->first < oldest) {  // ISO dates sort as strings
            it = days.erase(it);
            continue;
        }
        j.beginObj(it->first);
        for (const auto &[k, t] : it->second)
            j.beginObj(k).str("name", t.name).str("appId", t.appId).str("icon", t.icon).num("rx", t.rx).num("tx", t.tx).endObj();
        j.endObj();
        ++it;
    }
    j.endObj().endObj();
    if (writeAtomic(jsonPath_, j.done())) {
        base_ = std::move(days);
        unsaved_.clear();
    }
}

bool NetUsage::command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) {
    const int days = std::max(1, std::atoi(args.c_str()));
    if (verb == "usage") {
        const Days all = merged();
        std::map<std::string, Total> sum;
        for (int i = 0; i < days; ++i) {  // newest first: its name wins
            auto day = all.find(dayKey(-i));
            if (day == all.end()) continue;
            for (const auto &[k, t] : day->second) {
                Total &s = sum[k];
                if (s.name.empty()) s.name = t.name, s.appId = t.appId, s.icon = t.icon;
                s.rx += t.rx;
                s.tx += t.tx;
            }
        }
        std::vector<std::pair<std::string, Total>> rows(sum.begin(), sum.end());
        std::sort(rows.begin(), rows.end(), [](auto &a, auto &b) { return a.second.rx + a.second.tx > b.second.rx + b.second.tx; });
        JsonW j;
        j.beginArr();
        for (const auto &[k, t] : rows)
            j.beginObj().str("key", k).str("name", t.name).str("appId", t.appId).str("iconName", t.icon).num("rx", t.rx).num("tx", t.tx).endObj();
        j.endArr();
        reply = j.done();
        return true;
    }
    if (verb == "daily") {
        const Days all = merged();
        JsonW j;
        j.beginArr();
        for (int i = days - 1; i >= 0; --i) {
            const std::string key = dayKey(-i);
            double rx = 0, tx = 0;
            if (auto day = all.find(key); day != all.end())
                for (const auto &[k, t] : day->second) rx += t.rx, tx += t.tx;
            j.beginObj().str("day", key).num("rx", rx).num("tx", tx).endObj();
        }
        j.endArr();
        reply = j.done();
        return true;
    }
    if (verb == "reset") {
        base_.clear();
        unsaved_.clear();
        if (!writeAtomic(jsonPath_, "{\"version\":1,\"days\":{}}")) return err = "cannot write " + jsonPath_, false;
        return true;
    }
    err = "unknown verb (usage|daily|reset)";
    return false;
}

}  // namespace settingsd
