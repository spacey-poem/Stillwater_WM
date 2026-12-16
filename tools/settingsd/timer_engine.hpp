// Settings timers: "autocorrect off for the next hour", "dark mode until
// 18:00", and schedules that repeat one ("light from 07:00 for 11 hours,
// every day"). A timer applies a value to one setting now and puts the
// previous value back when it runs out. Ported from the Qt shell's
// SettingsTimerManager (MyShell repo, system/settingstimer.cpp); same rules,
// same file.
//
// Not an alarm. Timers are kept as wall-clock end times, so they survive a
// restart or a suspend: the owner calls tick() at nextWakeMs() (never more
// than kMaxCheckMs away, since the loop's clock stops during suspend) and on
// every wake.
//
// A timer that ends restores the old value only if the setting still holds
// the timed one: a change by hand meanwhile wins. A setting whose value is
// unknown right now (dark mode while the compositor is away) keeps its timer
// until it is known again.
//
// Schedules start an ordinary one-shot timer when due, the same path as a
// hand-made one. A window that is open now (at start, on wake) is joined for
// its remaining time; one that passed while nothing ran is skipped. A
// schedule never overrides a timer already running on its setting. Days: a
// bitmask, bit 0 = Monday ... bit 6 = Sunday (127 = every day).
//
// The file: QSettings INI, ~/.config/MyShell/SettingsTimers.conf, arrays
// [Timers] and [Schedules] as QSettings writes them (`1\key=...`, `size=`).
// lastRunDay / skipDay are Julian day numbers (QDate::toJulianDay).
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace settingsd {

// What a timer puts back: one value, or several (Stay awake's four steps).
struct TimerRestore {
    bool isMap = false;
    int value = 0;
    std::map<std::string, int> parts;
};

struct TimerSetting {
    std::string key, name, category, icon, description;
    std::vector<std::pair<int, std::string>> options;
    std::function<std::optional<int>()> get;  // nullopt: not known right now
    std::function<void(int)> set;
    // Default: get()/set() of one value, restored only when it still holds
    // the timed one. A composite (Stay awake) snapshots and judges its parts.
    std::function<TimerRestore()> snapshot;
    std::function<void(const TimerRestore &, int timed)> restore;
};

class TimerEngine {
public:
    static constexpr int64_t kMaxCheckMs = 15000;

    struct Timer {
        std::string id, key;
        int value = 0;
        TimerRestore restore;
        int64_t startMs = 0, endMs = 0;
        std::string scheduleId;
    };
    struct Schedule {
        std::string id, key;
        int value = 0;
        int days = 127;
        int startMin = 0;
        int durationMin = 60;
        bool enabled = true;
        int64_t lastRunDay = 0, skipDay = 0;
    };

    explicit TimerEngine(std::string path) : path_(std::move(path)) {}

    void addSetting(TimerSetting s);
    const TimerSetting *setting(const std::string &key) const;
    const std::vector<TimerSetting> &settings() const { return settings_; }

    // Tests replace the clock (epoch ms).
    void setClock(std::function<int64_t()> now) { clock_ = std::move(now); }
    int64_t now() const;
    // Timers or schedules changed (saved already): push the state.
    void onChanged(std::function<void()> fn) { changed_ = std::move(fn); }
    // A handover from Stay awake to the steps under it (see handOver()).
    void setHandOver(std::function<void(const Timer &ending, std::vector<Timer> &others)> fn) { handOver_ = std::move(fn); }

    void load();
    bool save() const;

    // Applies `value` now, restores the current value at endMs. A timer
    // already on that setting is replaced but keeps its restore value.
    // Returns the id, "" for an unknown key or an end not in the future.
    std::string start(const std::string &key, int value, int64_t endMs) { return startTimer(key, value, endMs, {}); }
    bool update(const std::string &id, int value, int64_t endMs);
    bool cancel(const std::string &idOrKey);  // ends now, restores
    bool keep(const std::string &idOrKey);    // ends now, keeps the timed value

    std::string addSchedule(const std::string &key, int value, int days, int startMin, int durationMin);
    bool updateSchedule(const std::string &id, int value, int days, int startMin, int durationMin);
    bool removeSchedule(const std::string &id);
    bool setScheduleEnabled(const std::string &id, bool on);
    bool skipNext(const std::string &id);  // toggles
    bool runNow(const std::string &id);
    int64_t nextStart(const Schedule &sc, int64_t fromMs) const;

    // Expires due timers, starts due schedules.
    void tick();
    // Puts each running timer's value in place again (all, or the one on `key`)
    // where the setting doesn't hold it or isn't known: at the start, and when an
    // owner comes back (the compositor reconnected). A timer in the file is the
    // state the session should have.
    void enforce(const std::string &key = {});
    // When tick() is next needed: ms from now, capped at kMaxCheckMs; -1 none.
    int64_t nextWakeInMs() const;

    const std::vector<Timer> &timers() const { return timers_; }
    const std::vector<Schedule> &schedules() const { return schedules_; }
    const Timer *timerForKey(const std::string &key) const;

    std::string valueLabel(const std::string &key, int value) const;
    std::string restoreLabel(const Timer &t) const;
    // { timers:[...], schedules:[...], catalog:[...] }
    std::string stateJson() const;

    // Local-time helpers (public for the tests).
    static int64_t julianDay(int64_t epochMs);
    static std::string daysLabel(int mask);
    static std::string clockLabel(int minutes);
    std::string formatEnd(int64_t ms) const;

private:
    std::string startTimer(const std::string &key, int value, int64_t endMs, const std::string &scheduleId);
    void finish(size_t index, bool restore);
    void doRestore(const Timer &t);
    void runSchedules();
    void timersChanged();
    int indexOfTimer(const std::string &idOrKey) const;
    int indexOfSchedule(const std::string &id) const;
    int64_t occurrenceStart(const Schedule &sc, int64_t julian) const;
    int64_t occurrenceEnd(const Schedule &sc, int64_t julian) const;
    std::string newId() const;

    std::string path_;
    std::vector<TimerSetting> settings_;
    std::vector<Timer> timers_;
    std::vector<Schedule> schedules_;
    std::function<int64_t()> clock_;
    std::function<void()> changed_;
    std::function<void(const Timer &, std::vector<Timer> &)> handOver_;
};

}  // namespace settingsd
