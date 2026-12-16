#include "screen_usage.hpp"

#include "util/icons.hpp"
#include "util/time_format.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace settings {
namespace {

std::array<double, 24> parseHours(const std::string &field) {
    std::array<double, 24> out{};
    std::istringstream in(field);
    std::string tok;
    for (int i = 0; i < 24 && std::getline(in, tok, ','); ++i) {
        try {
            out[size_t(i)] = std::stod(tok);
        } catch (...) {
        }
    }
    return out;
}

double sumHours(const std::array<double, 24> &h) {
    double s = 0.0;
    for (double v : h) s += v;
    return s;
}

bool parseIsoDate(const std::string &iso, std::tm &out) {
    if (iso.size() != 10 || iso[4] != '-' || iso[7] != '-') return false;
    int y = 0, m = 0, d = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return false;
    if (m < 1 || m > 12 || d < 1 || d > 31) return false;
    out = {};
    out.tm_year = y - 1900;
    out.tm_mon = m - 1;
    out.tm_mday = d;
    out.tm_hour = 12;
    out.tm_isdst = -1;
    return std::mktime(&out) != time_t(-1);
}

std::string formatIsoDate(const std::tm &tm) {
    char buf[16];
    std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
    return buf;
}

std::string lowerAscii(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool flushUsageOverWmSocket() {
    std::string path;
    if (const char *env = std::getenv("MYSHELL_WM_SOCKET"); env && *env) path = env;
    else if (const char *rt = std::getenv("XDG_RUNTIME_DIR"); rt && *rt) path = std::string(rt) + "/myshell-wm.sock";
    else return false;

    if (path.size() >= sizeof(sockaddr_un::sun_path)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    timeval tv{0, 250000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return false;
    }

    static constexpr const char kCmd[] = "FLUSH_USAGE\n";
    const ssize_t sent = ::send(fd, kCmd, sizeof(kCmd) - 1, MSG_NOSIGNAL);
    if (sent != ssize_t(sizeof(kCmd) - 1)) {
        ::close(fd);
        return false;
    }

    std::string buf;
    char chunk[1024];
    bool flushed = false;
    for (int i = 0; i < 64; ++i) {
        const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
        if (n <= 0) break;
        buf.append(chunk, size_t(n));
        if (buf.find("USAGE_FLUSHED") != std::string::npos) {
            flushed = true;
            break;
        }
    }
    ::close(fd);
    return flushed;
}

}  // namespace

std::string ScreenUsage::usageDir() {
    if (const char *env = std::getenv("MYSHELL_USAGE_DIR"); env && *env) return env;
    std::string state;
    if (const char *s = std::getenv("XDG_STATE_HOME"); s && *s) state = s;
    else if (const char *h = std::getenv("HOME"); h && *h) state = std::string(h) + "/.local/state";
    if (state.empty()) return {};
    const std::string sw = state + "/stillwater/usage";
    std::error_code ec;
    if (std::filesystem::exists(sw, ec)) return sw;
    const std::string ms = state + "/myshell/usage";
    if (std::filesystem::exists(ms, ec)) return ms;
    return sw;
}

std::string ScreenUsage::todayIso() {
    const time_t now = std::time(nullptr);
    std::tm lt{};
    stillwater::timefmt::localTimeOf(now, lt);
    return formatIsoDate(lt);
}

std::string ScreenUsage::shiftIsoDate(const std::string &iso, int deltaDays) {
    std::tm tm{};
    if (!parseIsoDate(iso, tm)) return {};
    tm.tm_mday += deltaDays;
    tm.tm_isdst = -1;
    if (std::mktime(&tm) == time_t(-1)) return {};
    return formatIsoDate(tm);
}

std::string ScreenUsage::formatPeriodLabel(const std::string &range, const std::string &endIso, int offset) {
    if (range == "day") {
        if (offset == 0) return "Today";
        if (offset == 1) return "Yesterday";
        std::tm tm{};
        if (!parseIsoDate(endIso, tm)) return endIso;
        char buf[32];
        std::strftime(buf, sizeof buf, "%a %e %b", &tm);
        // Collapse double space from %e on single-digit days.
        std::string s = buf;
        const size_t dbl = s.find("  ");
        if (dbl != std::string::npos) s.erase(dbl, 1);
        return s;
    }
    if (offset == 0) return "Last 7 days";
    const std::string startIso = shiftIsoDate(endIso, -6);
    std::tm sTm{}, eTm{};
    if (!parseIsoDate(startIso, sTm) || !parseIsoDate(endIso, eTm)) return startIso + " – " + endIso;
    char sBuf[24], eBuf[24];
    std::strftime(sBuf, sizeof sBuf, "%e %b", &sTm);
    std::strftime(eBuf, sizeof eBuf, "%e %b", &eTm);
    auto trimLead = [](std::string str) {
        if (!str.empty() && str[0] == ' ') str.erase(0, 1);
        return str;
    };
    return trimLead(sBuf) + " – " + trimLead(eBuf);
}

std::string ScreenUsage::formatDuration(double seconds) {
    if (seconds < 1.0) return "0 min";
    if (seconds < 30.0) return "Under 1 min";
    const int mins = int(std::llround(seconds / 60.0));
    if (mins < 60) return std::to_string(mins) + " min";
    const int hrs = mins / 60;
    const int rem = mins % 60;
    if (rem == 0) return std::to_string(hrs) + " h";
    return std::to_string(hrs) + " h " + std::to_string(rem) + " min";
}

std::string ScreenUsage::formatWhen(int64_t epochSecs, int64_t nowSecs, bool use12h) {
    if (epochSecs <= 0) return "Never";
    const int64_t diff = nowSecs - epochSecs;
    if (diff < 120) return "Just now";
    if (diff < 3600) return std::to_string(std::max<int64_t>(1, (diff + 30) / 60)) + " min ago";

    std::tm dTm{}, nowTm{};
    stillwater::timefmt::localTimeOf(time_t(epochSecs), dTm);
    stillwater::timefmt::localTimeOf(time_t(nowSecs), nowTm);

    std::tm day0Tm = nowTm;
    day0Tm.tm_hour = 0;
    day0Tm.tm_min = 0;
    day0Tm.tm_sec = 0;
    day0Tm.tm_isdst = -1;
    const time_t day0 = std::mktime(&day0Tm);

    const std::string timeStr = stillwater::timefmt::formatTm(dTm, use12h);
    if (epochSecs >= int64_t(day0)) return "Today, " + timeStr;

    const int days = int(std::ceil(double(int64_t(day0) - epochSecs) / 86400.0));
    if (days <= 1) return "Yesterday, " + timeStr;
    if (days < 7) {
        char buf[24];
        std::strftime(buf, sizeof buf, "%A", &dTm);
        return buf;
    }
    char buf[32];
    std::strftime(buf, sizeof buf, dTm.tm_year == nowTm.tm_year ? "%e %b" : "%e %b %Y", &dTm);
    std::string out = buf;
    if (!out.empty() && out[0] == ' ') out.erase(0, 1);
    return out;
}

bool ScreenUsage::refresh(bool flushCompositor) {
    const bool flushed = flushCompositor ? flushUsageOverWmSocket() : false;
    cache_.erase(todayIso());
    ++revision_;
    return flushed;
}

const ScreenUsage::DayMap &ScreenUsage::readDay(const std::string &dateIso, const std::string &today) const {
    const bool past = dateIso < today;
    if (past) {
        auto it = cache_.find(dateIso);
        if (it != cache_.end()) return it->second;
    }
    DayMap day;
    const std::string dir = usageDir();
    if (!dir.empty()) {
        std::ifstream in(dir + "/" + dateIso + ".tsv");
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ss(line);
            std::string id, opens, used, screen, run;
            if (!std::getline(ss, id, '\t') || !std::getline(ss, opens, '\t') ||
                !std::getline(ss, used, '\t') || !std::getline(ss, screen, '\t') ||
                !std::getline(ss, run, '\t')) {
                continue;
            }
            AppDay a;
            try {
                a.opens = std::stoi(opens);
                a.lastUsed = std::stoll(used);
            } catch (...) {
            }
            a.screen = parseHours(screen);
            a.run = parseHours(run);
            day.emplace(std::move(id), std::move(a));
        }
    }
    if (past) {
        return cache_.emplace(dateIso, std::move(day)).first->second;
    }
    static thread_local DayMap todayScratch;
    todayScratch = std::move(day);
    return todayScratch;
}

ScreenUsage::AppMeta ScreenUsage::resolveApp(const std::string &id, const stillwater::svc::AppCatalog *catalog) const {
    if (id == "myshell-settings" || id == "stillwater-settings") {
        std::string icon = stillwater::iface::iconPathFor("stillwater-settings");
        if (icon.empty()) icon = stillwater::iface::iconPathFor("preferences-system");
        return {"Settings", icon, {}};
    }
    if (catalog) {
        if (const auto *entry = catalog->findLoose(id)) {
            std::string icon = stillwater::iface::iconPathFor(entry->key());
            if (icon.empty() && !entry->iconName.empty()) icon = stillwater::iface::iconPathFor(entry->iconName);
            return {entry->name.empty() ? id : entry->name, icon, entry->id};
        }
    }
    return {id, stillwater::iface::iconPathFor(id), {}};
}

ScreenPeriodStats ScreenUsage::period(const std::string &endIso, int days, const stillwater::svc::AppCatalog *catalog) const {
    ScreenPeriodStats out;
    std::tm endTm{};
    if (days < 1 || !parseIsoDate(endIso, endTm)) return out;

    const std::string today = todayIso();
    const std::string firstIso = shiftIsoDate(endIso, 1 - days);

    struct Total {
        double screen = 0.0;
        double run = 0.0;
        int opens = 0;
        int64_t lastUsed = 0;
        std::array<double, 24> hours{};
        std::vector<double> perDay;
    };
    std::map<std::string, Total> totals;

    for (int i = 0; i < days; ++i) {
        const std::string dateIso = shiftIsoDate(firstIso, i);
        const DayMap &day = readDay(dateIso, today);
        double dayScreen = 0.0;
        for (const auto &[appId, ad] : day) {
            Total &t = totals[appId];
            if (t.perDay.empty()) t.perDay.assign(size_t(days), 0.0);
            const double s = sumHours(ad.screen);
            const double r = sumHours(ad.run);
            t.screen += s;
            t.run += r;
            t.opens += ad.opens;
            t.lastUsed = std::max(t.lastUsed, ad.lastUsed);
            t.perDay[size_t(i)] += s;
            for (int h = 0; h < 24; ++h) {
                t.hours[size_t(h)] += ad.screen[size_t(h)];
                out.hours[size_t(h)] += ad.screen[size_t(h)];
            }
            dayScreen += s;
            out.run += r;
        }
        out.screen += dayScreen;

        ScreenDayBucket bucket;
        bucket.dateIso = dateIso;
        std::tm dTm{};
        if (parseIsoDate(dateIso, dTm)) {
            char sBuf[16], tBuf[24];
            std::strftime(sBuf, sizeof sBuf, "%a", &dTm);
            std::strftime(tBuf, sizeof tBuf, "%a %e %b", &dTm);
            bucket.shortLabel = sBuf;
            bucket.tipLabel = tBuf;
            if (const size_t dbl = bucket.tipLabel.find("  "); dbl != std::string::npos) bucket.tipLabel.erase(dbl, 1);
        }
        bucket.screen = dayScreen;
        out.days.push_back(std::move(bucket));
    }

    for (int i = 1; i <= days; ++i) {
        const DayMap &day = readDay(shiftIsoDate(firstIso, -i), today);
        for (const auto &[_, ad] : day) out.previous += sumHours(ad.screen);
    }

    for (auto &[appId, t] : totals) {
        if (t.screen < 1.0 && t.run < 1.0) continue;
        AppMeta meta = resolveApp(appId, catalog);
        ScreenAppUsage row;
        row.id = appId;
        row.name = std::move(meta.name);
        row.iconPath = std::move(meta.iconPath);
        row.desktopId = std::move(meta.desktopId);
        row.screen = t.screen;
        row.run = t.run;
        row.opens = t.opens;
        row.lastUsed = t.lastUsed;
        row.hours = t.hours;
        row.days = std::move(t.perDay);
        out.apps.push_back(std::move(row));
    }

    std::sort(out.apps.begin(), out.apps.end(), [](const ScreenAppUsage &a, const ScreenAppUsage &b) {
        if (a.screen != b.screen) return a.screen > b.screen;
        return a.run > b.run;
    });

    return out;
}

std::vector<ScreenLastUsedRow> ScreenUsage::lastUsed(const stillwater::svc::AppCatalog *catalog) const {
    std::map<std::string, ScreenLastUsedRow> rows;
    const std::string dir = usageDir();
    if (!dir.empty()) {
        std::ifstream in(dir + "/last-used.tsv");
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t tab = line.find('\t');
            if (tab == std::string::npos || tab == 0) continue;
            const std::string id = line.substr(0, tab);
            int64_t t = 0;
            try {
                t = std::stoll(line.substr(tab + 1));
            } catch (...) {
                continue;
            }
            AppMeta meta = resolveApp(id, catalog);
            const std::string key = meta.desktopId.empty() ? id : meta.desktopId;
            auto it = rows.find(key);
            if (it != rows.end() && it->second.lastUsed >= t) continue;
            rows[key] = ScreenLastUsedRow{id, std::move(meta.name), std::move(meta.iconPath), std::move(meta.desktopId), t};
        }
    }

    if (catalog) {
        for (const auto &app : catalog->apps) {
            if (rows.count(app.id)) continue;
            std::string icon = stillwater::iface::iconPathFor(app.key());
            if (icon.empty() && !app.iconName.empty()) icon = stillwater::iface::iconPathFor(app.iconName);
            rows[app.id] = ScreenLastUsedRow{app.id, app.name, std::move(icon), app.id, 0};
        }
    }

    std::vector<ScreenLastUsedRow> out;
    out.reserve(rows.size());
    for (auto &[_, r] : rows) out.push_back(std::move(r));
    std::sort(out.begin(), out.end(), [](const ScreenLastUsedRow &a, const ScreenLastUsedRow &b) {
        if (a.lastUsed != b.lastUsed) return a.lastUsed > b.lastUsed;
        return lowerAscii(a.name) < lowerAscii(b.name);
    });
    return out;
}

}  // namespace settings
