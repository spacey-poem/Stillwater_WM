#pragma once
// How long each app is used, per day, for the Applications app's Screen time
// page (applications/usagestore.cpp reads what this writes). A port of the
// wlroots compositor's UsageTracker, the same files:
//
//   screen time  the app's window has the focus and someone is there: input
//                within kIdleGraceSeconds, or an idle inhibitor is held (a
//                video playing). Not while locked.
//   runtime      the app has at least one mapped window.
//   opens        times it went from no windows to one.
//   last used    the last moment it had screen time.
//
// $XDG_STATE_HOME/myshell/usage/YYYY-MM-DD.tsv: one line per app (id, opens,
// last used, 24 screen and 24 run hour buckets, local time), and all-time
// last-used times in last-used.tsv. Time is the monotonic clock, which stops
// across a suspend. settle() books the time since the previous call to the
// state that call saw, so call it right after anything it looks at changes.
// The tracker holds no state the plugin must keep across a reload: it
// flushes in the destructor and reads the day back.

#include <array>
#include <chrono>
#include <map>
#include <set>
#include <string>

namespace stillwater::iface {

class UsageTracker {
public:
    static constexpr int kIdleGraceSeconds = 300;

    struct State {
        std::set<std::string> running;  // app keys with a mapped window
        std::string focused;            // app key of the focused window, or empty
        bool locked = false;
        bool inhibited = false;
    };

    UsageTracker();
    ~UsageTracker();

    // Books the time since the last call to the state it saw, then takes `now`.
    void settle(State now);
    // Input happened. The caller settles first when idleSeconds() is past the
    // grace, so that pause stays idle.
    void activity() { lastActivity_ = std::chrono::steady_clock::now(); }
    double idleSeconds() const {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - lastActivity_).count();
    }
    void flush();
    // True when a flush is due (a minute since the last).
    bool flushDue() const;

    // The app a window counts under: app_id lowercased with ".desktop"
    // dropped; Settings (the shell's app_id, title "Settings") as
    // "myshell-settings"; empty for the shell's other windows.
    static std::string appKey(const std::string &appId, const std::string &title);

private:
    struct AppDay {
        int opens = 0;
        long long lastUsed = 0;
        std::array<double, 24> screen{}, run{};
    };
    struct Day {
        std::map<std::string, AppDay> apps;
        bool dirty = false;
    };
    Day &day(const std::string &date);
    void load(const std::string &date, Day &d);
    void loadLastUsed();
    void book(const std::string &app, bool screen, double start, double secs);
    static std::string dir();
    static std::string dateOf(time_t t, int *hour = nullptr);

    State state_;
    std::chrono::steady_clock::time_point lastSettle_, lastActivity_, lastFlush_;
    std::map<std::string, Day> days_;
    std::map<std::string, long long> lastUsed_;
    bool lastUsedDirty_ = false;
};

} // namespace stillwater::iface
