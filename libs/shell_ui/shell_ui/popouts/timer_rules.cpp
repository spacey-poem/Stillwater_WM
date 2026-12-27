// The settings-timer editor's rules (TimerEditor.qml): what a typed end means,
// and how the summary says a time and a span. Shared by the calendar's Timers
// column (calendar_timers.cpp) and the command palette's timer card.
#include "shell_ui/popouts/timer_rules.hpp"
#include "util/time_format.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <regex>
#include <sstream>
#include <vector>

namespace stillwater::ui::timerrules {

int64_t epochMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// "HH:mm" or "H:MM AM/PM" of an epoch ms, local time.
std::string hhmm(int64_t ms) {
    return stillwater::timefmt::formatTime(ms);
}

// The end as the editor's summary says it: "18:30", "tomorrow 07:00", "Tue 07:00"
// (or 12-hour equivalents when configured).
std::string endPhrase(int64_t ms) {
    const std::time_t t = std::time_t(ms / 1000), n = std::time(nullptr);
    std::tm a{}, b{};
    stillwater::timefmt::localTimeOf(t, a);
    stillwater::timefmt::localTimeOf(n, b);
    std::tm tomorrow = b;
    tomorrow.tm_mday += 1;
    tomorrow.tm_isdst = -1;
    std::mktime(&tomorrow);
    if (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) return hhmm(ms);
    if (a.tm_yday == tomorrow.tm_yday && a.tm_year == tomorrow.tm_year) return "tomorrow " + hhmm(ms);
    return stillwater::timefmt::formatWeekdayTime(ms);
}

// A span as the summary says it: "45m", "2h", "1h 30m".
std::string spanText(int64_t ms) {
    const int64_t mins = std::max<int64_t>(0, (ms + 30000) / 60000);
    const int64_t h = mins / 60, m = mins % 60;
    if (h == 0) return std::to_string(m) + "m";
    return m == 0 ? std::to_string(h) + "h" : std::to_string(h) + "h " + std::to_string(m) + "m";
}

std::string optionLabel(const TimerSetting &s, int value) {
    for (const TimerOption &o : s.options)
        if (o.value == value) return o.label;
    return std::to_string(value);
}

// Epoch ms for a typed end, or -1 (TimerEditor.parseEnd): a duration first ("45m",
// "1h30", "in 2 hours"), then a clock time ("18:00", "6pm", "1830", "at 7"). A clock
// time without am/pm and an hour of 1-11 picks whichever of the morning or evening
// comes next, so "6" at 14:00 is 18:00. 12 is always noon. Empty is one hour.
int64_t parseEnd(std::string s, int64_t now) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (s.empty()) return now + 3600000;
    static const std::regex hours(R"(^(?:\+|in\s+)?(\d+)\s*h(?:ours?|rs?)?\s*(?:(\d+)\s*(?:m(?:in(?:ute)?s?)?)?)?$)");
    static const std::regex minutes(R"(^(?:\+|in\s+)?(\d+)\s*m(?:in(?:ute)?s?)?$)");
    static const std::regex lead(R"(^(?:until|till|til|at)\s+)");
    static const std::regex clock(R"(^(\d{1,2})(?:[:.]?(\d{2}))?\s*(am|pm|a|p)?$)");
    std::smatch m;
    if (std::regex_match(s, m, hours)) {
        const int64_t total = std::stoll(m[1]) * 60 + (m[2].matched ? std::stoll(m[2]) : 0);
        return total > 0 ? now + total * 60000 : -1;
    }
    if (std::regex_match(s, m, minutes)) {
        const int64_t n = std::stoll(m[1]);
        return n > 0 ? now + n * 60000 : -1;
    }
    s = std::regex_replace(s, lead, "");
    if (s == "noon") s = "12:00";
    if (s == "midnight") s = "0:00";
    if (!std::regex_match(s, m, clock)) return -1;
    int h = std::stoi(m[1]);
    const int min = m[2].matched ? std::stoi(m[2]) : 0;
    const char mer = m[3].matched ? char(std::tolower(static_cast<unsigned char>(m[3].str()[0]))) : 0;
    if (min > 59) return -1;
    if (mer) {
        if (h < 1 || h > 12) return -1;
        h = h % 12 + (mer == 'p' ? 12 : 0);
    } else if (h > 23) {
        return -1;
    }
    std::vector<int> candidates{h};
    if (!mer && h >= 1 && h <= 11) candidates.push_back(h + 12);
    const std::time_t nowT = std::time_t(now / 1000);
    std::tm base{};
    stillwater::timefmt::localTimeOf(nowT, base);
    int64_t best = -1;
    for (int c : candidates) {
        std::tm t = base;
        t.tm_hour = c, t.tm_min = min, t.tm_sec = 0, t.tm_isdst = -1;
        int64_t ms = int64_t(std::mktime(&t)) * 1000;
        if (ms <= now) {
            t.tm_mday += 1;
            t.tm_isdst = -1;
            ms = int64_t(std::mktime(&t)) * 1000;
        }
        if (best < 0 || ms < best) best = ms;
    }
    return best;
}

namespace {

std::string trimLower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

// A day's name or its start, two letters at least ("mo", "tues", "thursday"): 0 Monday ..
// 6 Sunday, or -1. Two letters already tell every day apart.
int dayIndex(const std::string &w) {
    static const char *names[] = {"monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"};
    if (w.size() < 2) return -1;
    for (int i = 0; i < 7; ++i)
        if (std::string(names[i]).compare(0, w.size(), w) == 0) return i;
    return -1;
}

// A clock time of a range: minutes from midnight, *mer = whether am/pm was said; -1 if none.
int clockOf(const std::string &s, bool *mer) {
    static const std::regex clock(R"(^(\d{1,2})(?:[:.]?(\d{2}))?\s*(am|pm|a|p)?$)");
    std::smatch m;
    std::string t = s;
    if (t == "noon") t = "12:00";
    if (t == "midnight") t = "0:00";
    if (!std::regex_match(t, m, clock)) return -1;
    int h = std::stoi(m[1]);
    const int min = m[2].matched ? std::stoi(m[2]) : 0;
    if (min > 59) return -1;
    *mer = m[3].matched;
    if (m[3].matched) {
        if (h < 1 || h > 12) return -1;
        h = h % 12 + (m[3].str()[0] == 'p' ? 12 : 0);
    } else if (h > 24) {
        return -1;
    }
    return (h % 24) * 60 + min;
}

}  // namespace

std::string clockText(int minutes) {
    return stillwater::timefmt::formatMinutes(minutes);
}

std::string daysLabel(int mask) {
    mask &= 127;
    if (mask == 127) return "Every day";
    if (mask == 31) return "Weekdays";
    if (mask == 96) return "Weekends";
    static const char *shortNames[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    std::string o;
    for (int i = 0; i < 7; ++i)
        if (mask & (1 << i)) o += (o.empty() ? "" : ", ") + std::string(shortNames[i]);
    return o.empty() ? "No days" : o;
}

bool parseRepeat(std::string s, Repeat &out, std::string *why) {
    s = trimLower(s);
    if (s.empty()) return false;
    // The range: "9-17", "22:00 – 7:00", "7am to 9am", "from 10 to 14".
    static const std::regex range(
        R"((?:^|\s)(?:from\s+|between\s+)?(\d{1,2}(?:[:.]?\d{2})?\s*(?:am|pm|a|p)?|noon|midnight)\s*(?:-|–|—|to|until|till|and)\s*(\d{1,2}(?:[:.]?\d{2})?\s*(?:am|pm|a|p)?|noon|midnight)\s*$|^(?:from\s+|between\s+)?(\d{1,2}(?:[:.]?\d{2})?\s*(?:am|pm|a|p)?|noon|midnight)\s*(?:-|–|—|to|until|till|and)\s*(\d{1,2}(?:[:.]?\d{2})?\s*(?:am|pm|a|p)?|noon|midnight)(?:\s|$))");
    std::smatch m;
    std::string daysPart = s;
    int start = -1, end = -1;
    bool startMer = false, endMer = false;
    if (std::regex_search(s, m, range)) {
        const bool tail = m[1].matched;
        start = clockOf(trimLower(m[tail ? 1 : 3]), &startMer);
        end = clockOf(trimLower(m[tail ? 2 : 4]), &endMer);
        daysPart = s.substr(0, size_t(m.position(0))) + " " + s.substr(size_t(m.position(0) + m.length(0)));
    }
    // The days: "daily", "every day", "weekdays", "weekends", "mon wed fri", "mon-fri", "on tue,thu".
    int days = 0;
    bool sawDays = false, junk = false;
    std::string d;
    for (char c : daysPart) d += c == ',' || c == '/' || c == '&' ? ' ' : c;
    std::istringstream words(d);
    std::vector<std::string> ws;
    for (std::string w; words >> w;) ws.push_back(w);
    for (size_t i = 0; i < ws.size(); ++i) {
        std::string w = ws[i];
        if (w == "every" || w == "on" || w == "and" || w == "each") continue;
        if (w == "daily" || w == "everyday" || (w == "day" && i > 0 && ws[i - 1] == "every")) {
            days = 127, sawDays = true;
            continue;
        }
        if (w == "weekdays" || w == "weekday" || w == "workdays") {
            days |= 31, sawDays = true;
            continue;
        }
        if (w == "weekends" || w == "weekend") {
            days |= 96, sawDays = true;
            continue;
        }
        // "mon-fri", "fri–sun" (a range that wraps the week too).
        for (const char *dash : {"-", "–", "—"}) {
            const size_t p = w.find(dash);
            if (p == std::string::npos) continue;
            const int a = dayIndex(w.substr(0, p)), b = dayIndex(w.substr(p + std::string(dash).size()));
            if (a < 0 || b < 0) break;
            for (int k = a;; k = (k + 1) % 7) {
                days |= 1 << k;
                if (k == b) break;
            }
            sawDays = true;
            w.clear();
            break;
        }
        if (w.empty()) continue;
        // "mon to fri" / "mon through fri"
        if ((w == "to" || w == "through" || w == "thru") && i > 0 && i + 1 < ws.size() && dayIndex(ws[i - 1]) >= 0 && dayIndex(ws[i + 1]) >= 0) {
            const int a = dayIndex(ws[i - 1]), b = dayIndex(ws[i + 1]);
            for (int k = a;; k = (k + 1) % 7) {
                days |= 1 << k;
                if (k == b) break;
            }
            ++i;
            continue;
        }
        std::string one = w;
        if (one.size() > 3 && one.back() == 's') one.pop_back();  // "mondays"
        if (const int k = dayIndex(one); k >= 0) {
            days |= 1 << k, sawDays = true;
            continue;
        }
        junk = true;
    }
    if (junk) return false;  // words that aren't days: not a window (maybe a Once end, "in 2 hours")
    if (start < 0 || end < 0) {
        if (sawDays && why) *why = "Add the hours too: " + daysLabel(days) + " 9-17, or 22:00-7:00";
        return false;
    }
    // "9-5": an end without am/pm that's earlier, but later by 12 hours, is the afternoon.
    if (!endMer && end < start && end + 720 > start && end <= 720) end += 720;
    if (end == start) {
        if (why) *why = "The window starts and ends at the same time";
        return false;
    }
    out.days = sawDays ? days : 127;
    out.startMin = start;
    out.endMin = end % 1440;
    return true;
}

}  // namespace stillwater::ui::timerrules
