// The settings timers as the popouts draw them: the clock popout's Timers
// column (shell_ui/popouts/calendar_timers.cpp) and the command palette's timer card. The
// plugin fills them from myshell-settingsd's "timers" state (ipc/timers.cpp,
// ui/topbar_glue.cpp). Plain data, no Skia.
#pragma once

#include <climits>
#include <cstdint>
#include <string>
#include <vector>

namespace stillwater::ui {

struct TimerOption {
    int value = 0;
    std::string label;
    bool operator==(const TimerOption &) const = default;
};
// What `current` is while the daemon doesn't know the value yet (the compositor's
// dark mode before it answered): matches no option.
constexpr int kTimerUnknown = INT_MIN;
struct TimerSetting {  // one timeable setting (the daemon's catalogue)
    std::string key, name, category, icon, description, currentLabel, timerId;
    std::vector<TimerOption> options;
    int current = 0, suggested = 0;
    bool operator==(const TimerSetting &) const = default;
};
struct PopoutTimer {   // one running timer
    std::string id, key, name, icon, valueLabel, restoreLabel, scheduleId;
    int value = 0;
    int64_t startMs = 0, endMs = 0;  // epoch ms
    bool operator==(const PopoutTimer &) const = default;
};
struct PopoutSchedule {  // one repeating window ("Light, every day 07:00 - 18:00")
    std::string id, key, name, icon, valueLabel, summary, nextLabel;
    int value = 0, days = 127, startMin = 0, durationMin = 60;  // days: bit 0 Monday .. bit 6 Sunday
    bool enabled = true, active = false, skipped = false;
    bool operator==(const PopoutSchedule &) const = default;
};

}  // namespace stillwater::ui
