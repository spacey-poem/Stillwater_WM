// The daemon's connection to the compositor's myshell-wm.sock (the plugin's
// line protocol): HELLO component <pid> so the supervisor watches it,
// PONG to every EVENT:PING, GET_WINDOWS for the window list (pid → app_id,
// for charging energy and data to apps) and SCREENSAVER_INHIBIT 0|1 for the
// D-Bus screensaver inhibitors, GET_DARK / SET_DARK and
// SET_ADAPTIVE_BRIGHTNESS for the settings timers. Reconnects every 2 s while the socket is
// away (nested runs, a compositor restart); what it should hold (the
// inhibit) is sent again on every connect.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace settingsd {

class Loop;

class WmClient {
public:
    explicit WmClient(Loop &loop);
    ~WmClient();

    void start();
    bool connected() const { return fd_ >= 0; }

    // pid → app_ids, from the last window list (refreshed every 5 s while
    // anyone asked within the last minute).
    const std::map<int, std::vector<std::string>> &windowApps();

    // The compositor's share of the GPU (0..1) and its pid (0: not known), as it counts it itself:
    // its /proc/<pid>/fdinfo is closed to us. Asked with the window list.
    struct CoreGpu {
        int pid = 0;
        double busy = 0;
    };
    CoreGpu coreGpu() const { return coreGpu_; }

    // A window list has arrived since connecting (an owner looked up before
    // that is only a guess).
    bool hasWindows() const { return haveWindows_; }

    void setScreensaverInhibited(bool on);

    // Light/dark, owned by the compositor (SET_DARK / EVENT:DARK): -1 until
    // it has said. A set while disconnected is sent on the next connect.
    int dark() const { return dark_; }
    void setDark(bool on);
    void onDarkChanged(std::function<void()> fn) { darkListeners_.push_back(std::move(fn)); }
    // SET_ADAPTIVE_BRIGHTNESS <key> <value>; false when not connected.
    bool setAdaptivePref(const std::string &key, const std::string &value);

private:
    void connect();
    void disconnect();
    void onReadable();
    void send(const std::string &line);
    void onLine(const std::string &line);
    void parseWindows(const std::string &json);

    Loop &loop_;
    std::string path_;
    int fd_ = -1, watch_ = -1;
    uint64_t retry_ = 0, poll_ = 0;
    std::string in_;
    std::map<int, std::vector<std::string>> apps_;
    int64_t askedMs_ = 0;
    CoreGpu coreGpu_;
    long long coreGpuMs_ = 0, coreGpuNs_ = 0;
    bool inhibit_ = false;
    bool haveWindows_ = false;
    int dark_ = -1, pendingDark_ = -1;
    std::vector<std::function<void()>> darkListeners_;
};

}  // namespace settingsd
