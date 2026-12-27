#include "util/time_format.hpp"

#include "util/account.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <sys/stat.h>

namespace stillwater::timefmt {

namespace {

std::mutex g_tzMutex;
int64_t g_lastTzCheckMs = 0;
bool g_haveLocaltimeStat = false;
struct timespec g_localtimeMtim {};
ino_t g_localtimeIno = 0;

std::mutex g_fmtMutex;
int64_t g_lastFmtCheckMs = 0;
bool g_cached12h = false;
bool g_haveConfStat = false;
struct timespec g_confMtim {};
std::string g_confPathCached;
std::optional<bool> g_override12h;

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool parse12HourValue(std::string v) {
    for (char &c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    return v == "12h" || v == "12" || v == "true" || v == "1" || v == "ampm";
}

}  // namespace

void syncTimezone(bool force) {
    std::lock_guard<std::mutex> lock(g_tzMutex);
    const int64_t nowMs = steadyNowMs();
    if (!force && g_lastTzCheckMs != 0 && (nowMs - g_lastTzCheckMs) < 1000) return;
    g_lastTzCheckMs = nowMs;

    struct stat st {};
    if (::lstat("/etc/localtime", &st) != 0) return;
    const bool changed = !g_haveLocaltimeStat ||
                         st.st_mtim.tv_sec != g_localtimeMtim.tv_sec ||
                         st.st_mtim.tv_nsec != g_localtimeMtim.tv_nsec ||
                         st.st_ino != g_localtimeIno;
    if (changed) {
        g_haveLocaltimeStat = true;
        g_localtimeMtim = st.st_mtim;
        g_localtimeIno = st.st_ino;
        ::tzset();
    }
}

void localTimeOf(std::time_t t, std::tm &out) {
    syncTimezone(false);
    out = {};
    ::localtime_r(&t, &out);
}

bool is12Hour() {
    std::lock_guard<std::mutex> lock(g_fmtMutex);
    if (g_override12h.has_value()) return *g_override12h;

    // (Another account's, all of a sudden: the login screen, util/account.hpp.)
    static uint64_t account = 0;
    const uint64_t accountNow = stillwater::account::generation();
    const int64_t nowMs = steadyNowMs();
    if (account == accountNow && g_lastFmtCheckMs != 0 && (nowMs - g_lastFmtCheckMs) < 1000) return g_cached12h;
    account = accountNow;
    g_lastFmtCheckMs = nowMs;

    const std::string path = stillwater::qs::shellConfPath();
    if (path.empty()) return g_cached12h;

    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        g_haveConfStat = false;
        g_cached12h = false;
        return g_cached12h;
    }

    const bool changed = !g_haveConfStat ||
                         path != g_confPathCached ||
                         st.st_mtim.tv_sec != g_confMtim.tv_sec ||
                         st.st_mtim.tv_nsec != g_confMtim.tv_nsec;
    if (changed) {
        g_haveConfStat = true;
        g_confPathCached = path;
        g_confMtim = st.st_mtim;
        const std::string val = stillwater::qs::textValue(path, "Time", "format");
        g_cached12h = parse12HourValue(val);
    }
    return g_cached12h;
}

bool set12Hour(bool use12h) {
    const std::string path = stillwater::qs::shellConfPath();
    if (path.empty()) return false;
    const bool ok = stillwater::qs::setRaw(path, "Time", "format", use12h ? "12h" : "24h");
    if (ok) {
        std::lock_guard<std::mutex> lock(g_fmtMutex);
        g_cached12h = use12h;
        g_lastFmtCheckMs = steadyNowMs();
        struct stat st {};
        if (::stat(path.c_str(), &st) == 0) {
            g_haveConfStat = true;
            g_confPathCached = path;
            g_confMtim = st.st_mtim;
        }
    }
    return ok;
}

void setOverride12Hour(std::optional<bool> overrideValue) {
    std::lock_guard<std::mutex> lock(g_fmtMutex);
    g_override12h = overrideValue;
}

std::string formatTm(const std::tm &tm, bool use12h) {
    char buf[16];
    if (!use12h) {
        std::snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
        return buf;
    }
    int h = tm.tm_hour % 12;
    if (h == 0) h = 12;
    const char *mer = tm.tm_hour >= 12 ? "PM" : "AM";
    std::snprintf(buf, sizeof(buf), "%d:%02d %s", h, tm.tm_min, mer);
    return buf;
}

std::string formatTime(int64_t epochMs, bool use12h) {
    std::tm tm{};
    localTimeOf(std::time_t(epochMs / 1000), tm);
    return formatTm(tm, use12h);
}

std::string formatTime(int64_t epochMs) {
    return formatTime(epochMs, is12Hour());
}

std::string formatTimeNow() {
    std::tm tm{};
    localTimeOf(std::time(nullptr), tm);
    return formatTm(tm, is12Hour());
}

std::string formatMinutes(int minutes, bool use12h) {
    minutes = ((minutes % 1440) + 1440) % 1440;
    std::tm tm{};
    tm.tm_hour = minutes / 60;
    tm.tm_min = minutes % 60;
    return formatTm(tm, use12h);
}

std::string formatMinutes(int minutes) {
    return formatMinutes(minutes, is12Hour());
}

std::string formatWeekdayTime(int64_t epochMs) {
    std::tm tm{};
    localTimeOf(std::time_t(epochMs / 1000), tm);
    char day[16];
    std::strftime(day, sizeof(day), "%a", &tm);
    return std::string(day) + " " + formatTm(tm, is12Hour());
}

}  // namespace stillwater::timefmt
