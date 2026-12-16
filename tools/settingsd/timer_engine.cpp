#include "timer_engine.hpp"
#include "conf_file.hpp"
#include "jsonw.hpp"
#include "qvariant.hpp"
#include "util.hpp"
#include "util/time_format.hpp"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <ctime>
#include <random>

namespace settingsd {

namespace {

constexpr int64_t kEpochJulian = 2440588;  // QDate(1970, 1, 1).toJulianDay()
constexpr int64_t kRetryMs = 2000;         // an overdue timer whose setting isn't known yet

// Howard Hinnant's civil-date algorithms (days since 1970-01-01).
int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + int64_t(doe) - 719468;
}

void civilFromDays(int64_t z, int &y, unsigned &m, unsigned &d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = unsigned(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = int(int64_t(yoe) + era * 400 + (m <= 2));
}

// Local wall-clock time on Julian day `jd` at `minutes` past midnight.
int64_t localMs(int64_t jd, int minutes) {
    stillwater::timefmt::syncTimezone();
    int y;
    unsigned m, d;
    civilFromDays(jd - kEpochJulian, y, m, d);
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = int(m) - 1;
    tm.tm_mday = int(d);
    tm.tm_hour = minutes / 60;
    tm.tm_min = minutes % 60;
    tm.tm_isdst = -1;
    return int64_t(std::mktime(&tm)) * 1000;
}

std::string strftimeLocal(int64_t ms, const char *fmt) {
    const std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    stillwater::timefmt::localTimeOf(t, tm);
    char buf[64];
    std::strftime(buf, sizeof buf, fmt, &tm);
    return buf;
}

std::string formatSeconds(int s) {
    if (s <= 0) return "Never";
    if (s < 60) return std::to_string(s) + " sec";
    if (s % 3600 == 0) return std::to_string(s / 3600) + " h";
    if (s % 60 == 0) return std::to_string(s / 60) + " min";
    return std::to_string(s / 60) + "m " + std::to_string(s % 60) + "s";
}

int64_t toInt64(const std::string *v, int64_t fallback = 0) {
    if (!v || v->empty()) return fallback;
    char *end = nullptr;
    const long long n = std::strtoll(v->c_str(), &end, 10);
    return end && end != v->c_str() ? int64_t(n) : fallback;
}

}  // namespace

// ---- settings ----------------------------------------------------------------

void TimerEngine::addSetting(TimerSetting s) {
    if (!s.snapshot) {
        auto get = s.get;
        s.snapshot = [get] {
            TimerRestore r;
            r.value = get().value_or(0);
            return r;
        };
    }
    if (!s.restore) {
        auto get = s.get;
        auto set = s.set;
        s.restore = [get, set](const TimerRestore &r, int timed) {
            if (get() == timed) set(r.value);
        };
    }
    settings_.push_back(std::move(s));
}

const TimerSetting *TimerEngine::setting(const std::string &key) const {
    for (const auto &s : settings_)
        if (s.key == key) return &s;
    return nullptr;
}

int64_t TimerEngine::now() const { return clock_ ? clock_() : wallMs(); }

std::string TimerEngine::newId() const {
    static std::mt19937 rng{std::random_device{}()};
    char buf[9];
    for (;;) {
        std::snprintf(buf, sizeof buf, "%08x", unsigned(rng()));
        if (indexOfTimer(buf) < 0 && indexOfSchedule(buf) < 0) return buf;
    }
}

int TimerEngine::indexOfTimer(const std::string &idOrKey) const {
    for (size_t i = 0; i < timers_.size(); ++i)
        if (timers_[i].id == idOrKey || timers_[i].key == idOrKey) return int(i);
    return -1;
}

int TimerEngine::indexOfSchedule(const std::string &id) const {
    for (size_t i = 0; i < schedules_.size(); ++i)
        if (schedules_[i].id == id) return int(i);
    return -1;
}

const TimerEngine::Timer *TimerEngine::timerForKey(const std::string &key) const {
    for (const auto &t : timers_)
        if (t.key == key) return &t;
    return nullptr;
}

// ---- labels ------------------------------------------------------------------

std::string TimerEngine::valueLabel(const std::string &key, int value) const {
    const TimerSetting *s = setting(key);
    if (!s) return {};
    for (const auto &[v, label] : s->options)
        if (v == value) return label;
    return formatSeconds(value);  // a timeout off the preset list
}

std::string TimerEngine::restoreLabel(const Timer &t) const {
    if (t.restore.isMap) return valueLabel(t.key, t.value ? 0 : 1);
    return valueLabel(t.key, t.restore.value);
}

int64_t TimerEngine::julianDay(int64_t epochMs) {
    const std::time_t t = std::time_t(epochMs / 1000);
    std::tm tm{};
    stillwater::timefmt::localTimeOf(t, tm);
    return daysFromCivil(tm.tm_year + 1900, unsigned(tm.tm_mon + 1), unsigned(tm.tm_mday)) + kEpochJulian;
}

std::string TimerEngine::daysLabel(int mask) {
    mask &= 127;
    if (mask == 127) return "Every day";
    if (mask == 31) return "Weekdays";
    if (mask == 96) return "Weekends";
    static const char *const names[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    std::string out;
    for (int i = 0; i < 7; ++i) {
        if (!(mask & (1 << i))) continue;
        if (!out.empty()) out += ", ";
        out += names[i];
    }
    return out;
}

std::string TimerEngine::clockLabel(int minutes) {
    return stillwater::timefmt::formatMinutes(minutes);
}

std::string TimerEngine::formatEnd(int64_t ms) const {
    const int64_t day = julianDay(ms), today = julianDay(now());
    if (day == today) return stillwater::timefmt::formatTime(ms);
    if (day == today + 1) return "tomorrow " + stillwater::timefmt::formatTime(ms);
    return stillwater::timefmt::formatWeekdayTime(ms);
}

// ---- timers ------------------------------------------------------------------

std::string TimerEngine::startTimer(const std::string &key, int value, int64_t endMs, const std::string &scheduleId) {
    const TimerSetting *s = setting(key);
    const int64_t t0 = now();
    if (!s || endMs <= t0) return {};

    if (const int i = indexOfTimer(key); i >= 0) {
        const std::string id = timers_[size_t(i)].id;
        update(id, value, endMs);
        timers_[size_t(i)].scheduleId = scheduleId;
        save();
        return id;
    }
    Timer t;
    t.id = newId();
    t.key = key;
    t.value = value;
    t.restore = s->snapshot();
    t.startMs = t0;
    t.endMs = endMs;
    t.scheduleId = scheduleId;
    timers_.push_back(t);
    if (s->get() != value) s->set(value);
    timersChanged();
    return t.id;
}

bool TimerEngine::update(const std::string &id, int value, int64_t endMs) {
    const int i = indexOfTimer(id);
    const int64_t t0 = now();
    if (i < 0 || endMs <= t0) return false;
    Timer &t = timers_[size_t(i)];
    const TimerSetting *s = setting(t.key);
    if (!s) return false;
    // The progress restarts only when the end moves.
    if (t.endMs != endMs) t.startMs = t0;
    t.value = value;
    t.endMs = endMs;
    t.scheduleId.clear();
    if (s->get() != value) s->set(value);
    timersChanged();
    return true;
}

bool TimerEngine::cancel(const std::string &idOrKey) {
    const int i = indexOfTimer(idOrKey);
    if (i < 0) return false;
    finish(size_t(i), true);
    return true;
}

bool TimerEngine::keep(const std::string &idOrKey) {
    const int i = indexOfTimer(idOrKey);
    if (i < 0) return false;
    finish(size_t(i), false);
    return true;
}

void TimerEngine::doRestore(const Timer &t) {
    if (handOver_) handOver_(t, timers_);
    if (const TimerSetting *s = setting(t.key)) s->restore(t.restore, t.value);
}

void TimerEngine::finish(size_t index, bool restore) {
    const Timer t = timers_[index];
    timers_.erase(timers_.begin() + long(index));
    if (restore) doRestore(t);
    timersChanged();
}

void TimerEngine::tick() {
    const int64_t t0 = now();
    bool any = false;
    for (size_t i = timers_.size(); i-- > 0;) {
        if (timers_[i].endMs > t0) continue;
        const TimerSetting *s = setting(timers_[i].key);
        if (s && !s->get()) continue;  // not known right now: wait, don't guess
        const Timer t = timers_[i];
        timers_.erase(timers_.begin() + long(i));
        doRestore(t);
        any = true;
    }
    if (any) timersChanged();
    runSchedules();
}

void TimerEngine::enforce(const std::string &key) {
    for (const Timer &t : timers_) {
        if (!key.empty() && t.key != key) continue;
        const TimerSetting *s = setting(t.key);
        if (!s) continue;
        const std::optional<int> cur = s->get();
        if (!cur || *cur != t.value) s->set(t.value);  // unknown: the owner takes it when it's there
    }
}

int64_t TimerEngine::nextWakeInMs() const {
    const int64_t t0 = now();
    int64_t next = INT64_MAX;
    for (const Timer &t : timers_) next = std::min(next, t.endMs > t0 ? t.endMs : t0 + kRetryMs);
    for (const Schedule &sc : schedules_) {
        if (!sc.enabled) continue;
        if (const int64_t n = nextStart(sc, t0); n > 0) next = std::min(next, n);
    }
    if (next == INT64_MAX) return -1;
    return std::clamp<int64_t>(next - t0, 0, kMaxCheckMs);
}

void TimerEngine::timersChanged() {
    save();
    if (changed_) changed_();
}

// ---- schedules ---------------------------------------------------------------

int64_t TimerEngine::occurrenceStart(const Schedule &sc, int64_t jd) const {
    if (!(sc.days & (1 << int(jd % 7)))) return -1;  // Julian day 0 was a Monday
    return localMs(jd, sc.startMin);
}

int64_t TimerEngine::occurrenceEnd(const Schedule &sc, int64_t jd) const {
    // Wall-clock end: "until 07:00" stays 07:00 across a daylight-saving change.
    const int endMin = sc.startMin + sc.durationMin;
    return localMs(jd + endMin / 1440, endMin % 1440);
}

int64_t TimerEngine::nextStart(const Schedule &sc, int64_t fromMs) const {
    if (!sc.enabled || (sc.days & 127) == 0) return 0;
    const int64_t first = julianDay(fromMs);
    for (int off = 0; off <= 8; ++off) {
        const int64_t jd = first + off;
        const int64_t st = occurrenceStart(sc, jd);
        if (st > fromMs && jd != sc.skipDay) return st;
    }
    return 0;
}

namespace {
bool saneSchedule(int days, int startMin, int durationMin) {
    return (days & 127) != 0 && startMin >= 0 && startMin < 1440 && durationMin >= 1 && durationMin < 1440;
}
}  // namespace

std::string TimerEngine::addSchedule(const std::string &key, int value, int days, int startMin, int durationMin) {
    if (!setting(key) || !saneSchedule(days, startMin, durationMin)) return {};
    Schedule sc;
    sc.id = newId();
    sc.key = key;
    sc.value = value;
    sc.days = days & 127;
    sc.startMin = startMin;
    sc.durationMin = durationMin;
    schedules_.push_back(sc);
    timersChanged();
    runSchedules();  // a window open right now starts at once
    return sc.id;
}

bool TimerEngine::updateSchedule(const std::string &id, int value, int days, int startMin, int durationMin) {
    const int i = indexOfSchedule(id);
    if (i < 0 || !saneSchedule(days, startMin, durationMin)) return false;
    Schedule &sc = schedules_[size_t(i)];
    sc.value = value;
    sc.days = days & 127;
    sc.startMin = startMin;
    sc.durationMin = durationMin;
    // A changed window may be open now though today's run already happened.
    sc.lastRunDay = 0;
    sc.skipDay = 0;
    timersChanged();
    runSchedules();
    return true;
}

bool TimerEngine::removeSchedule(const std::string &id) {
    const int i = indexOfSchedule(id);
    if (i < 0) return false;
    schedules_.erase(schedules_.begin() + i);
    // A run in progress becomes an ordinary timer.
    for (Timer &t : timers_)
        if (t.scheduleId == id) t.scheduleId.clear();
    timersChanged();
    return true;
}

bool TimerEngine::setScheduleEnabled(const std::string &id, bool on) {
    const int i = indexOfSchedule(id);
    if (i < 0) return false;
    if (schedules_[size_t(i)].enabled == on) return true;
    schedules_[size_t(i)].enabled = on;
    if (on) {
        schedules_[size_t(i)].lastRunDay = 0;  // resuming inside an open window joins it
    } else {
        // Pausing ends the run it started, as if cancelled.
        for (size_t t = timers_.size(); t-- > 0;)
            if (timers_[t].scheduleId == id) {
                const Timer ended = timers_[t];
                timers_.erase(timers_.begin() + long(t));
                doRestore(ended);
            }
    }
    timersChanged();
    if (on) runSchedules();
    return true;
}

bool TimerEngine::skipNext(const std::string &id) {
    const int i = indexOfSchedule(id);
    if (i < 0) return false;
    Schedule &sc = schedules_[size_t(i)];
    const int64_t t0 = now();
    if (sc.skipDay >= julianDay(t0)) {
        sc.skipDay = 0;
    } else {
        sc.skipDay = 0;
        if (const int64_t next = nextStart(sc, t0); next > 0) sc.skipDay = julianDay(next);
    }
    timersChanged();
    return true;
}

bool TimerEngine::runNow(const std::string &id) {
    const int i = indexOfSchedule(id);
    if (i < 0) return false;
    const Schedule sc = schedules_[size_t(i)];
    return !startTimer(sc.key, sc.value, now() + int64_t(sc.durationMin) * 60000, sc.id).empty();
}

void TimerEngine::runSchedules() {
    const int64_t t0 = now();
    const int64_t today = julianDay(t0);
    bool dirty = false, started = false;
    for (Schedule &sc : schedules_) {
        if (sc.skipDay != 0 && sc.skipDay < today - 1) {
            sc.skipDay = 0;
            dirty = true;
        }
        if (!sc.enabled) continue;
        // Yesterday's window can still be open when it runs past midnight.
        for (int64_t jd = today - 1; jd <= today; ++jd) {
            const int64_t st = occurrenceStart(sc, jd);
            if (st < 0) continue;
            const int64_t en = occurrenceEnd(sc, jd);
            if (t0 < st || t0 >= en || sc.lastRunDay == jd) continue;
            const TimerSetting *s = setting(sc.key);
            if (!s) continue;
            const std::optional<int> cur = s->get();
            if (!cur) continue;  // not known yet: try again on a later pass
            // Whatever happens below, this occurrence has had its turn.
            sc.lastRunDay = jd;
            dirty = true;
            if (sc.skipDay == jd) continue;
            if (*cur == sc.value) continue;           // nothing to change
            if (timerForKey(sc.key)) continue;        // don't override a running timer
            const std::string schedId = sc.id;        // startTimer may not touch `sc`, but be safe
            started = !startTimer(sc.key, sc.value, en, schedId).empty() || started;
        }
    }
    if (dirty && !started) timersChanged();
}

// ---- the file ----------------------------------------------------------------

void TimerEngine::load() {
    std::string text;
    if (path_.empty() || !readFile(path_, text)) return;
    ConfFile f(ConfFile::Ini);
    f.parse(text);
    const auto &v = f.values();
    auto get = [&](const std::string &k) -> const std::string * {
        const auto it = v.find(k);
        return it == v.end() ? nullptr : &it->second;
    };
    auto str = [&](const std::string &k) {
        const std::string *p = get(k);
        std::string out;
        return p && qv::unescape(*p, out) ? out : std::string();
    };

    timers_.clear();
    const int64_t nt = toInt64(get("Timers/size"));
    for (int64_t i = 1; i <= nt && i <= 1000; ++i) {
        const std::string p = "Timers/" + std::to_string(i) + "/";
        Timer t;
        t.id = str(p + "id");
        t.key = str(p + "key");
        t.value = int(toInt64(get(p + "value")));
        if (const std::string *r = get(p + "restore")) {
            if (qv::decodeIntMap(*r, t.restore.parts)) t.restore.isMap = true;
            else t.restore.value = int(toInt64(r));
        }
        t.startMs = toInt64(get(p + "startMs"));
        t.endMs = toInt64(get(p + "endMs"));
        t.scheduleId = str(p + "scheduleId");
        if (!t.id.empty() && setting(t.key)) timers_.push_back(t);
    }

    schedules_.clear();
    const int64_t ns = toInt64(get("Schedules/size"));
    for (int64_t i = 1; i <= ns && i <= 1000; ++i) {
        const std::string p = "Schedules/" + std::to_string(i) + "/";
        Schedule sc;
        sc.id = str(p + "id");
        sc.key = str(p + "key");
        sc.value = int(toInt64(get(p + "value")));
        sc.days = int(toInt64(get(p + "days"), 127)) & 127;
        sc.startMin = int(toInt64(get(p + "startMin")));
        sc.durationMin = int(toInt64(get(p + "durationMin"), 60));
        const std::string *en = get(p + "enabled");
        sc.enabled = en ? parseBool(*en, true) : true;
        sc.lastRunDay = toInt64(get(p + "lastRunDay"));
        sc.skipDay = toInt64(get(p + "skipDay"));
        if (!sc.id.empty() && saneSchedule(sc.days, sc.startMin, sc.durationMin) && setting(sc.key))
            schedules_.push_back(sc);
    }
}

bool TimerEngine::save() const {
    if (path_.empty()) return false;
    // The layout QSettings writes (keys sorted within a group), so the
    // wlroots session's SettingsTimerManager reads it back unchanged.
    std::string o = "[Schedules]\n";
    for (size_t i = 0; i < schedules_.size(); ++i) {
        const Schedule &sc = schedules_[i];
        const std::string p = std::to_string(i + 1) + "\\";
        o += p + "days=" + std::to_string(sc.days) + "\n";
        o += p + "durationMin=" + std::to_string(sc.durationMin) + "\n";
        o += p + "enabled=" + (sc.enabled ? "true" : "false") + "\n";
        o += p + "id=" + qv::escape(sc.id) + "\n";
        o += p + "key=" + qv::escape(sc.key) + "\n";
        o += p + "lastRunDay=" + std::to_string(sc.lastRunDay) + "\n";
        o += p + "skipDay=" + std::to_string(sc.skipDay) + "\n";
        o += p + "startMin=" + std::to_string(sc.startMin) + "\n";
        o += p + "value=" + std::to_string(sc.value) + "\n";
    }
    o += "size=" + std::to_string(schedules_.size()) + "\n\n[Timers]\n";
    for (size_t i = 0; i < timers_.size(); ++i) {
        const Timer &t = timers_[i];
        const std::string p = std::to_string(i + 1) + "\\";
        o += p + "endMs=" + std::to_string(t.endMs) + "\n";
        o += p + "id=" + qv::escape(t.id) + "\n";
        o += p + "key=" + qv::escape(t.key) + "\n";
        o += p + "restore=" + (t.restore.isMap ? qv::encodeIntMap(t.restore.parts) : std::to_string(t.restore.value)) + "\n";
        o += p + "scheduleId=" + qv::escape(t.scheduleId) + "\n";
        o += p + "startMs=" + std::to_string(t.startMs) + "\n";
        o += p + "value=" + std::to_string(t.value) + "\n";
    }
    o += "size=" + std::to_string(timers_.size()) + "\n";
    std::string cur;
    if (readFile(path_, cur) && cur == o) return true;
    mkdirs(dirName(path_));
    return writeAtomic(path_, o);
}

// ---- state -------------------------------------------------------------------

std::string TimerEngine::stateJson() const {
    const int64_t t0 = now();
    const int64_t today = julianDay(t0);
    JsonW j;
    j.beginObj();

    std::vector<const Timer *> sorted;
    for (const Timer &t : timers_) sorted.push_back(&t);
    std::sort(sorted.begin(), sorted.end(), [](auto *a, auto *b) { return a->endMs < b->endMs; });
    j.beginArr("timers");
    for (const Timer *t : sorted) {
        const TimerSetting *s = setting(t->key);
        if (!s) continue;
        j.beginObj().str("id", t->id).str("key", t->key).str("name", s->name).str("icon", s->icon)
            .str("category", s->category).num("value", t->value).str("valueLabel", valueLabel(t->key, t->value))
            .str("restoreLabel", restoreLabel(*t)).num("startMs", double(t->startMs)).num("endMs", double(t->endMs))
            .str("endLabel", formatEnd(t->endMs)).str("scheduleId", t->scheduleId).endObj();
    }
    j.endArr();

    j.beginArr("schedules");
    for (const Schedule &sc : schedules_) {
        const TimerSetting *s = setting(sc.key);
        bool active = false;
        for (const Timer &t : timers_) active = active || t.scheduleId == sc.id;
        const int64_t next = nextStart(sc, t0);
        std::string nextLabel;
        if (!sc.enabled) nextLabel = "Paused";
        else if (next > 0) nextLabel = "Next " + formatEnd(next);
        j.beginObj().str("id", sc.id).str("key", sc.key).str("name", s ? s->name : sc.key).str("icon", s ? s->icon : "")
            .num("value", sc.value).str("valueLabel", valueLabel(sc.key, sc.value)).num("days", sc.days)
            .num("startMin", sc.startMin).num("durationMin", sc.durationMin).boolean("enabled", sc.enabled)
            .boolean("active", active).boolean("skipped", sc.skipDay >= today).num("nextMs", double(next))
            .num("lastRunDay", double(sc.lastRunDay)).num("skipDay", double(sc.skipDay))
            .str("nextLabel", nextLabel)
            .str("summary", daysLabel(sc.days) + " " + clockLabel(sc.startMin) + " – " + clockLabel(sc.startMin + sc.durationMin))
            .endObj();
    }
    j.endArr();

    j.beginArr("catalog");
    for (const TimerSetting &s : settings_) {
        const std::optional<int> cur = s.get();
        // What a new timer offers first: the other state of an on/off
        // setting; "Never" for a timeout, or an hour if it's Never already.
        int suggested = cur.value_or(0);
        if (s.options.size() == 2) suggested = s.options[0].first == suggested ? s.options[1].first : s.options[0].first;
        else suggested = suggested == 0 ? 3600 : 0;
        const Timer *t = timerForKey(s.key);
        j.beginObj().str("key", s.key).str("name", s.name).str("category", s.category).str("icon", s.icon)
            .str("description", s.description);
        j.beginArr("options");
        for (const auto &[v, label] : s.options) j.beginObj().num("value", v).str("label", label).endObj();
        j.endArr();
        if (cur) j.num("current", *cur).str("currentLabel", valueLabel(s.key, *cur));
        else j.null("current").str("currentLabel", "");
        j.num("suggested", suggested).str("timerId", t ? t->id : "").endObj();
    }
    j.endArr();

    j.endObj();
    return j.done();
}

}  // namespace settingsd
