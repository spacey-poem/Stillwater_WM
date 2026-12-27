#pragma once
#include "net/client.hpp"

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace settings {

struct NetAppTotal {
    std::string key, name, appId, iconName, iconPath;
    double rx = 0, tx = 0;
    bool operator==(const NetAppTotal &) const = default;
};

struct NetActiveApp {
    std::string key, name, appId, iconName;
    double rxRate = 0, txRate = 0;
    bool operator==(const NetActiveApp &) const = default;
};

struct NetDayTotal {
    std::string day, shortLabel, tipLabel;
    double rx = 0, tx = 0;
    bool operator==(const NetDayTotal &) const = default;
};

struct NetSnapshot {
    bool available = false;
    double rxRate = 0, txRate = 0;
    std::vector<NetActiveApp> now;
    std::string transferHolders;
    std::map<std::string, std::map<std::string, NetAppTotal>> days;
    bool operator==(const NetSnapshot &) const = default;
};

// Reads live process deltas from stillwater-netmon.service (/run/stillwater-netmon.sock),
// historical per-day totals from $XDG_DATA_HOME/MyShell/TelemetryService/netusage.json,
// and idle suspend holds from $XDG_RUNTIME_DIR/myshell/suspend-hold on a worker thread.
class NetUsage {
public:
    NetUsage() = default;
    ~NetUsage();
    NetUsage(const NetUsage &) = delete;
    NetUsage &operator=(const NetUsage &) = delete;

    bool start();
    void stop();
    int fd() const { return outFd_; }
    bool take(NetSnapshot &out);
    void clear();

    static std::vector<NetAppTotal> usage(const NetSnapshot &s, int days);
    static std::vector<NetDayTotal> daily(const NetSnapshot &s, int days);
    static std::string formatBytes(double bytes);
    static std::string formatRate(double bytesPerSec) { return formatBytes(bytesPerSec) + "/s"; }

private:
    struct Owner {
        std::string key, name, appId, iconName;
    };
    struct PidCache {
        Owner owner;
        uint64_t resolvedMs = 0;
    };
    struct Delta {
        int pid = 0;
        uint64_t rx = 0, tx = 0;
        std::string comm;
        bool gone = false;
    };
    struct DesktopHint {
        std::string id, name, icon;
    };

    void run();
    void wake();
    void notify();
    void publish();
    int connectSocket();
    void readSocket(int &sock, std::string &buf, std::vector<Delta> &pending);
    void onSwept(const std::vector<Delta> &deltas, int intervalMs);
    void count(const Owner &o, double rx, double tx, std::map<std::string, std::pair<double, double>> &moved);
    void loadJsonIfChanged(bool force = false);
    void writeClearedJson();
    void indexDesktops();
    std::string resolveIconPath(const std::string &appId, const std::string &iconName);
    bool resolveSomeIcons(int maxCount);
    Owner ownerFor(const Delta &d);
    const DesktopHint *matchExe(const std::string &exeBase) const;

    int wakeFd_ = -1, outFd_ = -1;
    std::atomic<bool> stop_{false};
    std::atomic<bool> clearReq_{false};
    std::thread worker_;

    std::mutex mu_;
    NetSnapshot snapshot_;
    bool pendingOut_ = false;

    std::string jsonPath_, holdPath_, sockPath_;
    int64_t jsonMtimeNs_ = -1;
    bool available_ = false;
    double rxRate_ = 0, txRate_ = 0;
    std::map<std::string, std::map<std::string, NetAppTotal>> baseDays_;
    std::map<std::string, NetAppTotal> sessionToday_;
    std::string sessionDay_;
    std::map<std::string, NetActiveApp> active_;
    std::unordered_map<int, PidCache> pids_;
    // What went through Stillwater's own network: the broker says whose it was; to the counter it is all the broker's.
    stillwater::net::Watch broker_;
    std::vector<stillwater::net::Watch::Moved> brokered_;
    std::map<std::string, Owner> brokeredBy_;
    std::unordered_map<std::string, DesktopHint> desktopByExe_;
    std::unordered_map<std::string, std::string> iconPathCache_;
    bool desktopsIndexed_ = false;
};

}  // namespace settings
