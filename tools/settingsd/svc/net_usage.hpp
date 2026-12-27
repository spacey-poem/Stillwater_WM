// "net": network data use per app (the shell's NetUsage), from
// stillwater-netmon.service's per-process byte counts on /run/stillwater-netmon.sock
// (one JSON line per process that moved data, then {"tick":ms} every sweep).
//
// Two views: what each app moves now (rates smoothed over a few sweeps; the
// transfer hold watches them) and per-day totals kept for 35 days in
// netusage.json, the shell's file (the Settings app's Data usage page reads
// it). The file is written at most once a minute: what was counted since the
// last write is added to the file as it is then, so another writer's change
// (the Settings app's "reset") is kept.
//
// What went through Stillwater's own network (docs/network.md) the counter knows only as the broker's: the broker says whose
// it was (net::Watch), and the counter's rows of the broker are left out.
//
// State: { available, rxRate, txRate, now: [{key,name,appId,iconName,rxRate,txRate}] }
// DO net usage <days>   [{key,name,appId,iconName,rx,tx}] busiest first
// DO net daily <days>   [{day,rx,tx}] oldest first
// DO net reset          clears the totals
#pragma once

#include "daemon.hpp"
#include "owners.hpp"

#include "net/client.hpp"

#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace settingsd {

class NetUsage : public Service {
public:
    struct Active {
        Owner owner;
        double rxRate = 0, txRate = 0;
    };

    explicit NetUsage(Daemon &d) : Service(d) {}
    const char *name() const override { return "net"; }
    void start() override;
    void stop() override;
    std::string state() const override;
    bool command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) override;

    const std::map<std::string, Active> &active() const { return active_; }
    bool available() const { return fd_ >= 0; }
    // After every sweep (the transfer hold).
    void onSwept(std::function<void()> fn) { swept_.push_back(std::move(fn)); }

private:
    struct Total {
        std::string name, appId, icon;
        double rx = 0, tx = 0;
    };
    struct Delta {
        int pid = 0;
        double rx = 0, tx = 0;
        std::string comm;
        bool gone = false;
    };
    struct PidInfo {
        Owner owner;
        int64_t resolvedMs = 0;
    };
    using Days = std::map<std::string, std::map<std::string, Total>>;

    void connect();
    void watchBroker();
    void unwatchBroker();
    void count(const Owner &o, double rx, double tx, std::map<std::string, std::pair<double, double>> &moved);
    void disconnect();
    void onReadable();
    void onLine(const std::string &line);
    void sweep(int intervalMs);
    Owner ownerFor(const Delta &d);
    static Days load(const std::string &path);
    void save();
    Days merged() const;

    std::string sockPath_, jsonPath_;
    int fd_ = -1, watch_ = -1;
    uint64_t retry_ = 0, saveTimer_ = 0;
    std::string in_;
    std::vector<Delta> pending_;
    stillwater::net::Watch broker_;
    int brokerWatch_ = -1;
    std::vector<stillwater::net::Watch::Moved> brokered_;  // since the last sweep
    std::map<std::string, std::pair<Owner, int64_t>> brokeredBy_;
    Days base_, unsaved_;
    std::map<std::string, Active> active_;
    std::unordered_map<int, PidInfo> pids_;
    Owners owners_;
    double rxRate_ = 0, txRate_ = 0;
    std::vector<std::function<void()>> swept_;
    std::string lastState_;
};

}  // namespace settingsd
