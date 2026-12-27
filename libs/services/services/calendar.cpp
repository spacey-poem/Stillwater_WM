// The calendar feeds' events (the Qt shell's CalendarManager, system/
// calendar.cpp, without Qt): the feeds are the shell's own list
// (~/.local/share/MyShell/TelemetryService/calendar_feeds.json, read only
// here), each an iCal URL fetched with libcurl on this thread every 30
// minutes and parsed: DTSTART/DTEND with TZID (the C++ time zone database),
// all-day dates, DURATION, RRULE (DAILY/WEEKLY/MONTHLY/YEARLY with INTERVAL,
// COUNT, UNTIL, BYDAY, BYMONTHDAY), EXDATE and RECURRENCE-ID overrides,
// kept from a week back to 90 days ahead. The union of the enabled feeds'
// events, by start, is Status::agenda.
//
// Without libcurl (MYSHELL_HAVE_CURL) nothing is fetched and the agenda is
// empty.
#include "services/backends.hpp"
#include "util/account.hpp"
#include "util/time_format.hpp"
#include "services/ui_service.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <poll.h>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

#ifdef MYSHELL_HAVE_CURL
#include <curl/curl.h>
#include "net/client.hpp"
#include "util/curl_compat.hpp"
#endif

namespace stillwater::svc {

namespace {

namespace ch = std::chrono;
using Ms = int64_t;

constexpr Ms kDayMs = 86400000;
constexpr Ms kBackMs = 7 * kDayMs, kAheadMs = 90 * kDayMs;
constexpr uint64_t kRefreshMs = 30 * 60 * 1000;

struct Feed {
    int id = 0;
    std::string name, url, color;
    bool enabled = true;
};

// ---- the feeds file: an array of flat objects ----------------------------------

class Json {
public:
    explicit Json(const std::string &s) : s_(s) {}
    std::vector<Feed> feeds() {
        std::vector<Feed> out;
        ws();
        if (!eat('[')) return out;
        for (;;) {
            ws();
            if (eat(']') || end()) break;
            Feed f;
            if (eat('{')) {
                for (;;) {
                    ws();
                    if (eat('}') || end()) break;
                    const std::string key = str();
                    ws();
                    eat(':');
                    ws();
                    value(key, f);
                    ws();
                    eat(',');
                }
                out.push_back(f);
            } else {
                ++i_;
            }
            ws();
            eat(',');
        }
        return out;
    }

private:
    bool end() const { return i_ >= s_.size(); }
    void ws() {
        while (!end() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
    }
    bool eat(char c) {
        if (!end() && s_[i_] == c) {
            ++i_;
            return true;
        }
        return false;
    }
    std::string str() {
        std::string out;
        if (!eat('"')) return out;
        while (!end() && s_[i_] != '"') {
            if (s_[i_] == '\\' && i_ + 1 < s_.size()) {
                ++i_;
                const char c = s_[i_];
                if (c == 'n') out += '\n';
                else if (c == 't') out += '\t';
                else if (c == 'u' && i_ + 4 < s_.size()) {
                    const unsigned cp = unsigned(std::strtoul(s_.substr(i_ + 1, 4).c_str(), nullptr, 16));
                    if (cp < 0x80) out += char(cp);
                    else if (cp < 0x800) out += char(0xC0 | cp >> 6), out += char(0x80 | (cp & 0x3F));
                    else out += char(0xE0 | cp >> 12), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
                    i_ += 4;
                } else out += c;
            } else {
                out += s_[i_];
            }
            ++i_;
        }
        eat('"');
        return out;
    }
    void value(const std::string &key, Feed &f) {
        if (!end() && s_[i_] == '"') {
            const std::string v = str();
            if (key == "name") f.name = v;
            else if (key == "url") f.url = v;
            else if (key == "color") f.color = v;
            return;
        }
        std::string tok;
        while (!end() && s_[i_] != ',' && s_[i_] != '}' && !std::isspace(static_cast<unsigned char>(s_[i_]))) tok += s_[i_++];
        if (key == "id") f.id = std::atoi(tok.c_str());
        else if (key == "enabled") f.enabled = tok != "false";
    }
    const std::string &s_;
    size_t i_ = 0;
};

// ---- dates ------------------------------------------------------------------------

const ch::time_zone *zoneNamed(const std::string &name) {
    if (name.empty()) {
        stillwater::timefmt::syncTimezone();
        try {
            return ch::current_zone();
        } catch (...) {
            return ch::locate_zone("UTC");
        }
    }
    static std::map<std::string, const ch::time_zone *> cache;
    if (auto it = cache.find(name); it != cache.end()) return it->second;
    const ch::time_zone *z = nullptr;
    try {
        z = ch::locate_zone(name);
    } catch (...) {
        try {
            z = ch::current_zone();
        } catch (...) {
            z = ch::locate_zone("UTC");
        }
    }
    return cache[name] = z;
}

// A wall-clock time in a zone, as epoch ms (a time the zone skips moves an hour on).
Ms wallMs(const ch::time_zone *z, ch::local_days d, ch::seconds tod) {
    ch::local_time<ch::seconds> lt = d + tod;
    try {
        return ch::duration_cast<ch::milliseconds>(z->to_sys(lt, ch::choose::earliest).time_since_epoch()).count();
    } catch (const ch::nonexistent_local_time &) {
        return ch::duration_cast<ch::milliseconds>(z->to_sys(lt + ch::hours{1}, ch::choose::earliest).time_since_epoch()).count();
    }
}

struct Wall {
    ch::local_days day;
    ch::seconds tod;
};
Wall wallOf(const ch::time_zone *z, Ms ms) {
    const ch::sys_time<ch::milliseconds> st{ch::milliseconds{ms}};
    const auto lt = z->to_local(ch::floor<ch::seconds>(st));
    const auto ld = ch::floor<ch::days>(lt);
    return {ch::local_days{ld.time_since_epoch()}, lt - ld};
}

int isoWeekday(ch::local_days d) { return int(ch::weekday{d}.iso_encoding()); }  // Monday = 1
ch::year_month_day ymd(ch::local_days d) { return ch::year_month_day{d}; }
int daysInMonth(int y, int m) {
    return int(unsigned((ch::year{y} / ch::month{unsigned(m)} / ch::last).day()));
}
ch::local_days dayOf(int y, int m, int d) { return ch::local_days{ch::year{y} / ch::month{unsigned(m)} / ch::day{unsigned(d)}}; }
bool validDate(int y, int m, int d) { return m >= 1 && m <= 12 && d >= 1 && d <= daysInMonth(y, m); }

struct Parsed {
    Ms ms = 0;
    bool allDay = false;
    const ch::time_zone *zone = nullptr;
};

// DTSTART/DTEND/EXDATE/RECURRENCE-ID: a DATE, or a DATE-TIME (UTC with a
// trailing Z, in its TZID when this machine knows it, else local time).
bool parseDate(std::string v, const std::string &params, Parsed &out) {
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.pop_back();
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.erase(v.begin());
    if (v.size() < 8) return false;
    const bool dateOnly = params.find("VALUE=DATE") != std::string::npos && params.find("VALUE=DATE-TIME") == std::string::npos;
    const bool utc = v.back() == 'Z';
    if (utc) v.pop_back();
    auto num = [&](size_t at, size_t n) { return std::atoi(v.substr(at, n).c_str()); };
    const int y = num(0, 4), mo = num(4, 2), d = num(6, 2);
    if (!validDate(y, mo, d)) return false;
    if (dateOnly || v.find('T') == std::string::npos) {
        out.allDay = true;
        out.zone = zoneNamed("");
        out.ms = wallMs(out.zone, dayOf(y, mo, d), ch::seconds{0});
        return true;
    }
    if (v.size() < 15) return false;
    const ch::seconds tod{num(9, 2) * 3600 + num(11, 2) * 60 + num(13, 2)};
    const ch::time_zone *z = zoneNamed("");
    if (utc) {
        z = zoneNamed("UTC");
    } else if (const size_t p = params.find("TZID="); p != std::string::npos) {
        size_t b = p + 5, e = params.find_first_of(";:", b);
        std::string name = params.substr(b, e == std::string::npos ? std::string::npos : e - b);
        name.erase(std::remove(name.begin(), name.end(), '"'), name.end());
        z = zoneNamed(name);
    }
    out.allDay = false;
    out.zone = z;
    out.ms = wallMs(z, dayOf(y, mo, d), tod);
    return true;
}

// P[nW][nD][T[nH][nM][nS]], signed.
Ms parseDuration(std::string v) {
    bool neg = false;
    size_t i = 0;
    if (i < v.size() && (v[i] == '+' || v[i] == '-')) neg = v[i++] == '-';
    if (i >= v.size() || v[i] != 'P') return 0;
    ++i;
    Ms secs = 0;
    bool inTime = false;
    std::string num;
    for (; i < v.size(); ++i) {
        const char c = v[i];
        if (c == 'T') { inTime = true; continue; }
        if (std::isdigit(static_cast<unsigned char>(c))) { num += c; continue; }
        const Ms n = std::atoll(num.c_str());
        num.clear();
        if (c == 'W') secs += n * 7 * 86400;
        else if (c == 'D') secs += n * 86400;
        else if (c == 'H' && inTime) secs += n * 3600;
        else if (c == 'M' && inTime) secs += n * 60;
        else if (c == 'S' && inTime) secs += n;
    }
    return (neg ? -secs : secs) * 1000;
}

std::string unescape(const std::string &s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char n = s[i + 1];
            if (n == 'n' || n == 'N') { out += '\n'; ++i; continue; }
            if (n == ',' || n == ';' || n == '\\') { out += n; ++i; continue; }
        }
        out += s[i];
    }
    return out;
}

std::string upper(std::string s) {
    for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

struct Raw {
    std::string uid, summary, rrule;
    Ms startMs = 0, endMs = -1, durationMs = -1;
    bool allDay = false, haveStart = false, cancelled = false;
    const ch::time_zone *zone = nullptr;
    std::vector<Ms> exdates;
    Ms recurrenceId = -1;
};

int weekdayOf(const std::string &code) {
    static const char *days[] = {"MO", "TU", "WE", "TH", "FR", "SA", "SU"};
    const std::string t = upper(code.size() >= 2 ? code.substr(code.size() - 2) : code);
    for (int i = 0; i < 7; ++i)
        if (t == days[i]) return i + 1;
    return 0;
}

// The nth weekday (1-based; negative from the end) of y/m, or an invalid day (0).
int nthWeekday(int y, int m, int weekday, int n) {
    const int dim = daysInMonth(y, m);
    if (n > 0) {
        const int offset = (weekday - isoWeekday(dayOf(y, m, 1)) + 7) % 7;
        const int d = 1 + offset + (n - 1) * 7;
        return d <= dim ? d : 0;
    }
    const int offset = (isoWeekday(dayOf(y, m, dim)) - weekday + 7) % 7;
    const int d = dim - offset + (n + 1) * 7;
    return d >= 1 ? d : 0;
}

// The series' start times in [from, to]: stepped in the event's own zone, so
// a weekly 09:00 stays 09:00 across DST. COUNT counts from the first
// occurrence, including those before the window.
std::vector<Ms> expand(const Raw &e, Ms from, Ms to) {
    std::map<std::string, std::string> rule;
    for (const std::string &part : split(e.rrule, ';')) {
        const size_t eq = part.find('=');
        if (eq != std::string::npos && eq > 0) rule[upper(part.substr(0, eq))] = part.substr(eq + 1);
    }
    const std::string freq = upper(rule["FREQ"]);
    const int interval = std::max(1, rule.count("INTERVAL") ? std::atoi(rule["INTERVAL"].c_str()) : 1);
    const int count = rule.count("COUNT") ? std::atoi(rule["COUNT"].c_str()) : 0;
    Ms until = INT64_MAX;
    if (rule.count("UNTIL")) {
        Parsed p;
        if (parseDate(rule["UNTIL"], "", p)) until = p.allDay ? p.ms + kDayMs - 1 : p.ms;
    }
    const std::vector<std::string> byDay = split(rule["BYDAY"], ',');
    std::vector<int> byMonthDay;
    for (const std::string &d : split(rule["BYMONTHDAY"], ',')) byMonthDay.push_back(std::atoi(d.c_str()));

    const ch::time_zone *z = e.zone;
    const Wall start = wallOf(z, e.startMs);
    const auto d0 = ymd(start.day);
    const int y0 = int(d0.year()), m0 = int(unsigned(d0.month())), day0 = int(unsigned(d0.day()));

    std::vector<Ms> out;
    int seen = 0;
    // One period's candidate days, in order; false once past the end.
    auto take = [&](std::vector<ch::local_days> days) {
        std::sort(days.begin(), days.end());
        for (const ch::local_days d : days) {
            const Ms ms = wallMs(z, d, start.tod);
            if (ms < e.startMs) continue;
            if (ms > until || ms > to || (count > 0 && seen >= count)) return false;
            ++seen;
            if (ms >= from) out.push_back(ms);
        }
        return true;
    };
    for (int k = 0; k < 20000; ++k) {
        std::vector<ch::local_days> days;
        if (freq == "DAILY") {
            days.push_back(start.day + ch::days{int64_t(k) * interval});
        } else if (freq == "WEEKLY") {
            const ch::local_days weekStart = start.day + ch::days{1 - isoWeekday(start.day) + int64_t(k) * 7 * interval};
            if (byDay.empty()) days.push_back(weekStart + ch::days{isoWeekday(start.day) - 1});
            for (const std::string &bd : byDay)
                if (const int wd = weekdayOf(bd); wd > 0) days.push_back(weekStart + ch::days{wd - 1});
        } else if (freq == "MONTHLY") {
            const int total = y0 * 12 + (m0 - 1) + k * interval;
            const int y = total / 12, m = total % 12 + 1, dim = daysInMonth(y, m);
            for (int md : byMonthDay) {
                const int day = md > 0 ? md : dim + md + 1;
                if (day >= 1 && day <= dim) days.push_back(dayOf(y, m, day));
            }
            for (const std::string &bd : byDay) {
                const int n = std::atoi(bd.substr(0, bd.size() >= 2 ? bd.size() - 2 : 0).c_str());
                const int wd = weekdayOf(bd);
                if (wd <= 0) continue;
                if (n != 0) {
                    if (const int d = nthWeekday(y, m, wd, n)) days.push_back(dayOf(y, m, d));
                } else {
                    for (int d = nthWeekday(y, m, wd, 1); d > 0 && d <= dim; d += 7) days.push_back(dayOf(y, m, d));
                }
            }
            if (byMonthDay.empty() && byDay.empty() && day0 <= dim) days.push_back(dayOf(y, m, day0));
        } else if (freq == "YEARLY") {
            const int y = y0 + k * interval;
            if (validDate(y, m0, day0)) days.push_back(dayOf(y, m0, day0));
        } else {
            break;  // HOURLY and finer: not for an agenda
        }
        if (!take(days)) break;
    }
    return out;
}

std::vector<std::string> unfold(const std::string &data) {
    std::vector<std::string> out;
    std::string line;
    std::istringstream in(data);
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && (line[0] == ' ' || line[0] == '\t') && !out.empty()) out.back() += line.substr(1);
        else out.push_back(line);
    }
    return out;
}

std::vector<CalEvent> parseIcs(const std::string &data, const Feed &feed, Ms windowStart, Ms windowEnd) {
    std::vector<Raw> raw;
    Raw cur;
    bool inEvent = false;
    for (std::string line : unfold(data)) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        if (line.empty()) continue;
        const std::string up = upper(line);
        if (up == "BEGIN:VEVENT") {
            inEvent = true;
            cur = Raw{};
            cur.zone = zoneNamed("");
            continue;
        }
        if (up == "END:VEVENT") {
            if (inEvent && cur.haveStart && !cur.cancelled) raw.push_back(cur);
            inEvent = false;
            continue;
        }
        if (!inEvent) continue;
        const size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string prop = line.substr(0, colon), val = line.substr(colon + 1);
        const size_t semi = prop.find(';');
        const std::string name = upper(prop.substr(0, semi)), params = semi == std::string::npos ? "" : prop.substr(semi + 1);
        Parsed p;
        if (name == "SUMMARY") cur.summary = unescape(val);
        else if (name == "UID") cur.uid = val;
        else if (name == "STATUS") cur.cancelled = upper(val).find("CANCELLED") != std::string::npos;
        else if (name == "DTSTART") {
            if (parseDate(val, params, p)) cur.startMs = p.ms, cur.allDay = p.allDay, cur.zone = p.zone, cur.haveStart = true;
        } else if (name == "DTEND") {
            if (parseDate(val, params, p)) cur.endMs = p.ms;
        } else if (name == "DURATION") {
            cur.durationMs = parseDuration(val);
        } else if (name == "RRULE") {
            cur.rrule = val;
        } else if (name == "EXDATE") {
            for (const std::string &v : split(val, ','))
                if (parseDate(v, params, p)) cur.exdates.push_back(p.ms);
        } else if (name == "RECURRENCE-ID") {
            if (parseDate(val, params, p)) cur.recurrenceId = p.ms;
        }
    }
    std::map<std::string, std::set<Ms>> overridden;
    for (const Raw &e : raw)
        if (e.recurrenceId >= 0) overridden[e.uid].insert(e.recurrenceId);

    std::vector<CalEvent> events;
    auto emitAt = [&](const Raw &e, Ms startMs) {
        const Ms length = e.endMs >= 0 ? e.endMs - e.startMs : e.durationMs >= 0 ? e.durationMs : (e.allDay ? kDayMs : 0);
        const Ms endMs = startMs + std::max<Ms>(0, length);
        if (endMs < windowStart || startMs > windowEnd) return;
        CalEvent ev;
        ev.feed = feed.id;
        ev.calendar = feed.name;
        ev.color = feed.color;
        ev.summary = e.summary.empty() ? "(No title)" : e.summary;
        ev.startMs = startMs, ev.endMs = endMs, ev.allDay = e.allDay;
        events.push_back(std::move(ev));
    };
    for (const Raw &e : raw) {
        if (e.rrule.empty() || e.recurrenceId >= 0) {
            emitAt(e, e.startMs);
            continue;
        }
        const auto skip = overridden.find(e.uid);
        for (Ms ms : expand(e, windowStart - kDayMs, windowEnd)) {
            if (std::find(e.exdates.begin(), e.exdates.end(), ms) != e.exdates.end()) continue;
            if (skip != overridden.end() && skip->second.count(ms)) continue;
            emitAt(e, ms);
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const CalEvent &a, const CalEvent &b) { return a.startMs < b.startMs; });
    return events;
}

// ---- fetching ----------------------------------------------------------------------

#ifdef MYSHELL_HAVE_CURL
struct Body {
    std::string data;
    const std::atomic<bool> *quit;
};
size_t onBody(char *p, size_t sz, size_t n, void *ud) {
    auto *b = static_cast<Body *>(ud);
    if (b->data.size() + sz * n > (24u << 20)) return 0;
    b->data.append(p, sz * n);
    return sz * n;
}
int onProgress(void *ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<Body *>(ud)->quit->load() ? 1 : 0;
}
#endif

bool fetch(const std::string &url, const std::atomic<bool> &quit, std::string &out) {
#ifdef MYSHELL_HAVE_CURL
    CURL *c = curl_easy_init();
    if (!c) return false;
    Body body{{}, &quit};
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_FAILONERROR, 1L);
    stillwater::curl::httpOnly(c);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "myshell-calendar/1");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, onProgress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &body);
    const stillwater::net::Via via(c, "calendar.feeds");
    const CURLcode rc = curl_easy_perform(c);
    via.done(rc);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) return false;
    out = std::move(body.data);
    return true;
#else
    (void)url, (void)quit, (void)out;
    return false;
#endif
}

std::string feedsPath() {
    return stillwater::account::dataHome() + "/MyShell/TelemetryService/calendar_feeds.json";
}

Ms nowMs() {
    return ch::duration_cast<ch::milliseconds>(ch::system_clock::now().time_since_epoch()).count();
}

}  // namespace

void calendarMain(UiService &svc, const std::atomic<bool> &quit, int wake) {
    struct State {
        Feed feed;
        std::vector<CalEvent> events;
        uint64_t fetchedAt = 0;
        bool fetched = false;
    };
    std::map<int, State> states;
    time_t feedsMtime = 0;
    const std::string path = feedsPath();
#ifdef MYSHELL_HAVE_CURL
    curl_global_init(CURL_GLOBAL_DEFAULT);
#endif
    while (!quit.load()) {
        // The feeds, when their file changed.
        struct stat st{};
        if (stat(path.c_str(), &st) == 0 ? st.st_mtime != feedsMtime : feedsMtime != 0) {
            feedsMtime = stat(path.c_str(), &st) == 0 ? st.st_mtime : 0;
            std::string text;
            if (std::ifstream in(path); in) text.assign(std::istreambuf_iterator<char>(in), {});
            std::map<int, State> next;
            for (Feed &f : Json(text).feeds()) {
                State s;
                if (auto it = states.find(f.id); it != states.end() && it->second.feed.url == f.url) s = it->second;
                s.feed = f;
                next[f.id] = std::move(s);
            }
            states = std::move(next);
        }
        // Each enabled feed, when it's due.
        bool changed = false;
        for (auto &[id, s] : states) {
            if (!s.feed.enabled || quit.load()) continue;
            const uint64_t now = monoMs();
            if (s.fetched && now < s.fetchedAt + kRefreshMs) continue;
            s.fetched = true;  // a failure waits for the next period too
            s.fetchedAt = now;
            std::string body;
            if (!fetch(s.feed.url, quit, body)) continue;
            const Ms t = nowMs();
            s.events = parseIcs(body, s.feed, t - kBackMs, t + kAheadMs);
            changed = true;
        }
        (void)changed;
        Agenda agenda;
        for (const auto &[id, s] : states)
            if (s.feed.enabled) agenda.events.insert(agenda.events.end(), s.events.begin(), s.events.end());
        std::stable_sort(agenda.events.begin(), agenda.events.end(),
                         [](const CalEvent &a, const CalEvent &b) { return a.startMs < b.startMs; });
        svc.publish(&Status::agenda, agenda);
        // Asleep until the next due fetch, a feeds change (30 s) or a stop.
        uint64_t wait = 30000;
        const uint64_t now = monoMs();
        for (const auto &[id, s] : states)
            if (s.feed.enabled && s.fetched) wait = std::min<uint64_t>(wait, s.fetchedAt + kRefreshMs > now ? s.fetchedAt + kRefreshMs - now : 0);
        pollfd p{wake, POLLIN, 0};
        while (poll(&p, 1, int(std::max<uint64_t>(wait, 100))) < 0 && errno == EINTR) {}
        if (p.revents & POLLIN) {
            uint64_t n;
            while (read(wake, &n, sizeof n) > 0) {}
        }
    }
#ifdef MYSHELL_HAVE_CURL
    curl_global_cleanup();
#endif
}

}  // namespace stillwater::svc
