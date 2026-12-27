// The settings-timer editor's rules (TimerEditor.qml), shared by the calendar's
// Timers column and the command palette's timer card.
#pragma once

#include "shell_ui/popouts/timer_types.hpp"

#include <cstdint>
#include <string>

namespace stillwater::ui::timerrules {

int64_t epochMs();
// "HH:mm" of an epoch ms, local time.
std::string hhmm(int64_t ms);
// The end as the summary says it: "18:30", "tomorrow 07:00", "Tue 07:00".
std::string endPhrase(int64_t ms);
// A span as the summary says it: "45m", "2h", "1h 30m".
std::string spanText(int64_t ms);
std::string optionLabel(const TimerSetting &s, int value);
// Epoch ms for a typed end, or -1 (TimerEditor.parseEnd): a duration first
// ("45m", "1h30", "in 2 hours"), then a clock time ("18:00", "6pm", "1830").
// Empty is one hour.
int64_t parseEnd(std::string s, int64_t now);

// A repeating window (a schedule, as myshell-settingsd keeps it): days are a
// mask, bit 0 Monday .. bit 6 Sunday; minutes from midnight; the end may be
// past midnight (22:00 - 07:00).
struct Repeat {
    int days = 127, startMin = 0, endMin = 0;
    int durationMin() const { return ((endMin - startMin) % 1440 + 1440) % 1440; }
};
// Reads a typed window: days, then a time range, either order, either part
// optional but the range ("weekdays 9-17", "daily 22:00-7:00", "mon wed fri
// 7am to 9am", "7:00-18:00" is every day, "sat-sun from 10 to 14"). False
// when it isn't one (a lone "18:00" is a Once end); *why says what's
// missing when it looks like a try ("days but no hours").
bool parseRepeat(std::string s, Repeat &out, std::string *why = nullptr);
// "Every day", "Weekdays", "Weekends", "Mon, Wed, Fri".
std::string daysLabel(int mask);
// "HH:MM" of minutes from midnight.
std::string clockText(int minutes);

}  // namespace stillwater::ui::timerrules
