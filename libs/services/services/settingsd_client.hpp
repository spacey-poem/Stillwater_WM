// A link to myshell-settingsd (tools/settingsd, docs/settingsd.md), shared by
// the Settings app (tools/settings) and the plugin (the command palette's and
// the clock popout's settings timers, ipc/timers.cpp): one non-blocking
// connection to
// $XDG_RUNTIME_DIR/myshell-settings.sock, SUBSCRIBE timers, and the
// settings timers' state parsed for the pages. Commands (DO timers ...) go
// out on the same connection; their answers come back in order, an ERR as
// an error for the app to show.
//
// Reconnects every 2 s while the daemon is away (the wlroots session runs
// none: the timers then show as unavailable). No threads: the owner polls
// fd() (the Settings app's poll, the plugin's fd_watch) and calls service().
#pragma once

#include "services/disk_cleanup.hpp"

#include <cstdint>
#include <deque>
#include <optional>
#include <functional>
#include <string>
#include <vector>

namespace stillwater::settingsd {

struct TimerOption {
    int value = 0;
    std::string label;
    bool operator==(const TimerOption &) const = default;
};

// A setting a timer may change (the daemon's catalogue).
struct TimerSetting {
    std::string key, name, category, icon, description, currentLabel, timerId;
    std::vector<TimerOption> options;
    std::optional<int> current;
    int suggested = 0;
    std::string label(int value) const;  // the option's label, else a duration
    bool operator==(const TimerSetting &) const = default;
};

struct TimerRun {
    std::string id, key, name, icon, valueLabel, restoreLabel, endLabel, scheduleId;
    int value = 0;
    int64_t startMs = 0, endMs = 0;
    bool operator==(const TimerRun &) const = default;
};

struct TimerSchedule {
    std::string id, key, name, icon, valueLabel, summary, nextLabel;
    int value = 0, days = 127, startMin = 0, durationMin = 60;
    bool enabled = true, active = false, skipped = false;
    bool operator==(const TimerSchedule &) const = default;
};

struct SoundState {
    bool connected = false;
    bool enabled = true;
    bool volumeFeedback = true;
    bool notificationSounds = true;
    std::string notificationSound = "message-new-instant";
    std::string theme = "ocean";
    std::string player;
    int headsetSinglePressAction = 0;
    int headsetDoubleClickAction = 1;
    int headsetLongPressAction = 3;
    bool operator==(const SoundState &) const = default;
};

struct StartupEntry {
    std::string id, title, description, icon;
    bool available = false, enabled = false;
    bool operator==(const StartupEntry &) const = default;
};

struct StartupState {
    bool connected = false;
    std::vector<StartupEntry> entries;
    bool operator==(const StartupState &) const = default;
};

struct FanCurveStep {
    int temp = 0;
    int rpm = 0;
    int watts = 0;
    bool operator==(const FanCurveStep &) const = default;
};

struct FanState {
    bool connected = false;
    bool available = false;
    std::string lastError;
    bool live = false;
    std::string mode, savedMode;
    int fanStep = 0, cpuStep = 0;
    double temperature = -1, rpm = 0, power = -1, pl1 = 0, pl1Default = 0, targetRpm = 0, duty = 0, temperatureLimit = 0;
    bool turboEnabled = true, clampBursts = false, cpuReleased = false, tachOk = true, onAc = true, lockedOut = false;
    int hysteresis = 4;
    bool release = false;
    std::string thermald, cpuLimitError;  // the daemon's Thermald ("running", "stopped", "error", ...) and PL1 write error
    std::string curveJson;                // the steps, as the daemon's JSON text
    double learnUntil = 0;
    bool operator==(const FanState &) const = default;
};

// The "energy" service (svc/energy.cpp): the battery drain split by
// Scaphandre's counters, per app.
struct EnergyApp {
    std::string key, name, iconName;  // key "_screen", "_devices", "_cpu_idle", "_kernel": a bucket, not an app
    double watts = 0, cpuWatts = 0, gpuWatts = 0;  // "apps" (right now)
    int processCount = 0;
    double energyWh = 0, share = 0;                // "sessionApps" (since unplugged)
    bool operator==(const EnergyApp &) const = default;
};
// The battery model (svc/energy_model.cpp): battery ≈ regulator × package
// + (panel + screenPerPercent × brightness while lit) + baseline.
struct EnergyModel {
    std::string mode = "learn";  // learn | manual
    double learnedRegulator = 0, learnedScreenPerPercent = 0, learnedPanel = 0, learnedBaseline = 0;
    double regulatorSd = 0, screenSd = 0, panelSd = 0, baselineSd = 0;
    double manualRegulator = 1, manualScreenPerPercent = 0, manualPanel = 0, manualBaseline = 0;
    int samples = 0;
    double rmsError = 0;
    bool screenModelled = false;
    std::string configPath;
    bool operator==(const EnergyModel &) const = default;
};
struct EnergyState {
    bool connected = false;
    bool available = false;
    std::string status;
    bool trackingEnabled = false, trackingActive = false, powerSaver = false, onBattery = false, screenOn = true;
    double batteryWatts = 0, appsWatts = 0, unattributedCpuWatts = 0, screenWatts = 0, devicesWatts = 0;
    double remainingHours = 0, projectedHours = 0, averageWatts = 0, sessionHours = 0;
    bool screenModelled = false;  // model.screenModelled
    EnergyModel model;
    std::vector<EnergyApp> apps, sessionApps;
    bool operator==(const EnergyState &) const = default;
};
// One bin of "DO energy history <hours> <binMinutes>", in watts.
struct EnergyBin {
    double t = 0;  // bin start, ms since the epoch
    int minutes = 0;  // logged minutes on battery in it (0: nothing to draw)
    double battery = 0, apps = 0, unattributed = 0, screen = 0, devices = 0;
    bool operator==(const EnergyBin &) const = default;
};

struct TimersState {
    bool connected = false;
    std::vector<TimerSetting> catalog;
    std::vector<TimerRun> timers;
    std::vector<TimerSchedule> schedules;
    const TimerSetting *setting(const std::string &key) const;
    const TimerRun *timerFor(const std::string &key) const;
    bool operator==(const TimersState &) const = default;
};

// What a page's "Timer" button shows for one setting.
struct TimerSlot {
    std::string key, label;
    bool available = false;  // the daemon is there
    bool active = false;     // a timer runs on it
    std::string badgeText;   // "Until 18:00" while one runs
    std::string note;        // the tooltip
};
TimerSlot timerSlot(const TimersState &s, const std::string &key);

// Parses the "timers" service's state JSON (exposed for the tests).
bool parseTimersState(const std::string &json, TimersState &out);
bool parseStartupState(const std::string &json, StartupState &out);
bool parseFanState(const std::string &json, FanState &out);
bool parseSoundState(const std::string &json, SoundState &out);
bool parseEnergyState(const std::string &json, EnergyState &out);
bool parseEnergyHistory(const std::string &json, std::vector<EnergyBin> &out);

class SettingsdClient {
public:
    // `client` is the HELLO name the daemon logs.
    explicit SettingsdClient(std::string client = "settings");
    // How to get a connected socket instead of the path (the plugin, for another account's
    // daemon: the switch helper hands one over). -1: not now (retried); -2: use the path.
    using Connector = std::function<int()>;
    SettingsdClient(std::string client, Connector connector);
    ~SettingsdClient();
    SettingsdClient(const SettingsdClient &) = delete;
    SettingsdClient &operator=(const SettingsdClient &) = delete;

    int fd() const { return fd_; }  // -1 while disconnected
    // The fd is readable (or the reconnect is due): reads, parses. True when
    // the state changed (the page should repaint).
    bool service();
    // When the app's poll should wake for a reconnect (monotonic ms), 0: no need.
    uint64_t nextRetryMs() const { return fd_ < 0 ? retryAt_ : 0; }

    const TimersState &timers() const { return state_; }
    const StartupState &startup() const { return startupState_; }
    const FanState &fan() const { return fanState_; }
    const SoundState &sound() const { return soundState_; }
    // Energy is opt-in (its state comes every 5 s): subscribed while wanted.
    void wantEnergy(bool on);
    const EnergyState &energy() const { return energyState_; }
    const stillwater::svc::CleanupSnapshot &cleanup() const { return cleanupState_; }
    // The last "energy history" answer; historySeq() counts answers.
    const std::vector<EnergyBin> &energyHistory() const { return energyHistory_; }
    uint64_t historySeq() const { return historySeq_; }

    // "DO timers <args>". `what` names it in an error. False when not connected.
    bool timersDo(const std::string &args, const std::string &what);
    // "SET <domain> <key> <value>": one key of a settings file (the store's; docs/settingsd.md).
    // Key and value as the file has them, no spaces in the key. False when not connected.
    bool set(const std::string &domain, const std::string &key, const std::string &value, const std::string &what);
    bool startupDo(const std::string &args, const std::string &what);
    bool fanDo(const std::string &args, const std::string &what);
    bool soundDo(const std::string &args, const std::string &what);
    bool energyDo(const std::string &args, const std::string &what);
    bool cleanupDo(const std::string &args, const std::string &what = {});
    // "DO energy history <hours> <binMinutes>"; the answer lands in energyHistory().
    bool requestEnergyHistory(int hours, int binMinutes);
    // The ERR answers since the last call ("<what>: <why>").
    std::vector<std::string> takeErrors();

private:
    void connect();
    void disconnect();
    void handle(const std::string &line);
    bool sendLine(const std::string &line, const std::string &what, bool history = false);
    struct Pending {
        std::string what;      // names it in an error ("" for HELLO/SUBSCRIBE)
        bool history = false;  // its OK carries the energy history
    };

    std::string client_;
    Connector connector_;
    int fd_ = -1;
    uint64_t retryAt_ = 0;
    std::string in_;
    std::deque<Pending> pending_;  // each sent command, in order
    std::vector<std::string> errors_;
    TimersState state_;
    StartupState startupState_;
    FanState fanState_;
    SoundState soundState_;
    bool wantEnergy_ = false;
    EnergyState energyState_;
    stillwater::svc::CleanupSnapshot cleanupState_;
    std::vector<EnergyBin> energyHistory_;
    uint64_t historySeq_ = 0;
};

}  // namespace stillwater::settingsd
