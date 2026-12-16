#include "util/usage.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace {
std::array<double, 24> parseHours(const std::string &field) {
    std::array<double, 24> out{};
    std::istringstream in(field);
    std::string v;
    for (int i = 0; i < 24 && std::getline(in, v, ','); ++i) {
        try { out[i] = std::stod(v); } catch (...) {}
    }
    return out;
}

void writeHours(std::ostream &out, const std::array<double, 24> &h) {
    char buf[32];
    for (int i = 0; i < 24; ++i) {
        snprintf(buf, sizeof buf, "%s%.1f", i ? "," : "", h[i]);
        out << buf;
    }
}

// Written beside and renamed over: a reader never sees half a file.
bool writeAtomically(const std::string &path, const std::string &text) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << text;
        if (!out.flush()) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

double wallNow() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// For tests: MYSHELL_USAGE_IDLE_GRACE shortens the five minutes.
int graceSeconds() {
    static const int g = [] {
        const char *s = std::getenv("MYSHELL_USAGE_IDLE_GRACE");
        int v = s ? std::atoi(s) : 0;
        return v > 0 ? v : UsageTracker::kIdleGraceSeconds;
    }();
    return g;
}
} // namespace

UsageTracker::UsageTracker() {
    lastSettle_ = lastActivity_ = lastFlush_ = std::chrono::steady_clock::now();
    loadLastUsed();
}

UsageTracker::~UsageTracker() { flush(); }

bool UsageTracker::flushDue() const {
    return std::chrono::steady_clock::now() - lastFlush_ >= std::chrono::seconds(60);
}

std::string UsageTracker::appKey(const std::string &appId, const std::string &title) {
    std::string id = appId, lower = appId;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    if (lower.find("telemetry") != std::string::npos) return title == "Settings" ? "myshell-settings" : std::string();
    constexpr std::string_view kDesktop = ".desktop";
    if (lower.size() > kDesktop.size() && lower.compare(lower.size() - kDesktop.size(), kDesktop.size(), kDesktop) == 0)
        id.resize(id.size() - kDesktop.size());
    return id;
}

void UsageTracker::settle(State now) {
    const auto t = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(t - lastSettle_).count();
    const double end = wallNow();
    const double start = end - dt;

    if (dt > 0) {
        for (const std::string &app : state_.running) book(app, false, start, dt);
        const std::string &app = state_.focused;
        if (!app.empty() && !state_.locked) {
            double active = dt;
            if (!state_.inhibited) {
                const auto present = lastActivity_ + std::chrono::seconds(graceSeconds());
                active = std::clamp(std::chrono::duration<double>(present - lastSettle_).count(), 0.0, dt);
            }
            if (active > 0) {
                book(app, true, start, active);
                const long long used = static_cast<long long>(start + active);
                day(dateOf(static_cast<time_t>(start + active))).apps[app].lastUsed = used;
                lastUsed_[app] = used;
                lastUsedDirty_ = true;
            }
        }
    }
    lastSettle_ = t;

    for (const std::string &app : now.running) {
        if (state_.running.count(app)) continue;
        Day &d = day(dateOf(static_cast<time_t>(end)));
        d.apps[app].opens++;
        d.dirty = true;
    }
    state_ = std::move(now);
}

void UsageTracker::book(const std::string &app, bool screen, double start, double secs) {
    double t = start;
    const double end = start + secs;
    while (t < end) {
        int hour = 0;
        const time_t whole = static_cast<time_t>(std::floor(t));
        const std::string date = dateOf(whole, &hour);
        struct tm lt;
        localtime_r(&whole, &lt);
        const double hourEnd = static_cast<double>(whole - lt.tm_min * 60 - lt.tm_sec) + 3600.0;
        const double chunk = std::min(end, hourEnd) - t;
        if (chunk <= 0) break;
        Day &d = day(date);
        (screen ? d.apps[app].screen : d.apps[app].run)[hour] += chunk;
        d.dirty = true;
        t += chunk;
    }
}

std::string UsageTracker::dateOf(time_t t, int *hour) {
    struct tm lt;
    localtime_r(&t, &lt);
    if (hour) *hour = lt.tm_hour;
    char buf[16];
    strftime(buf, sizeof buf, "%Y-%m-%d", &lt);
    return buf;
}

std::string UsageTracker::dir() {
    std::string base;
    if (const char *s = std::getenv("XDG_STATE_HOME"); s && *s) base = s;
    else if (const char *h = std::getenv("HOME"); h && *h) base = std::string(h) + "/.local/state";
    else return {};
    const std::string sw = base + "/stillwater/usage";
    migrateDirOnce(base + "/myshell/usage", sw);
    return sw;
}

UsageTracker::Day &UsageTracker::day(const std::string &date) {
    auto it = days_.find(date);
    if (it != days_.end()) return it->second;
    Day &d = days_[date];
    load(date, d);
    return d;
}

void UsageTracker::load(const std::string &date, Day &d) {
    const std::string base = dir();
    if (base.empty()) return;
    std::ifstream in(base + "/" + date + ".tsv");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream fields(line);
        std::string id, opens, used, screen, run;
        if (!std::getline(fields, id, '\t') || !std::getline(fields, opens, '\t') ||
            !std::getline(fields, used, '\t') || !std::getline(fields, screen, '\t') ||
            !std::getline(fields, run, '\t'))
            continue;
        AppDay &a = d.apps[id];
        try {
            a.opens = std::stoi(opens);
            a.lastUsed = std::stoll(used);
        } catch (...) {}
        a.screen = parseHours(screen);
        a.run = parseHours(run);
    }
}

void UsageTracker::loadLastUsed() {
    const std::string base = dir();
    if (base.empty()) return;
    std::ifstream in(base + "/last-used.tsv");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        try { lastUsed_[line.substr(0, tab)] = std::stoll(line.substr(tab + 1)); } catch (...) {}
    }
}

void UsageTracker::flush() {
    lastFlush_ = std::chrono::steady_clock::now();
    const std::string base = dir();
    if (base.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(base, ec);

    for (auto &[date, d] : days_) {
        if (!d.dirty) continue;
        std::ostringstream out;
        out << "# myshell-usage 1: app, opens, last used, screen seconds by hour, run seconds by hour\n";
        for (const auto &[id, a] : d.apps) {
            out << id << '\t' << a.opens << '\t' << a.lastUsed << '\t';
            writeHours(out, a.screen);
            out << '\t';
            writeHours(out, a.run);
            out << '\n';
        }
        if (writeAtomically(base + "/" + date + ".tsv", out.str())) d.dirty = false;
    }
    const std::string today = dateOf(time(nullptr));
    for (auto it = days_.begin(); it != days_.end();) {
        if (it->first != today && !it->second.dirty) it = days_.erase(it);
        else ++it;
    }

    if (lastUsedDirty_) {
        std::ostringstream out;
        out << "# myshell-usage 1: app, last used\n";
        for (const auto &[id, t] : lastUsed_) out << id << '\t' << t << '\n';
        if (writeAtomically(base + "/last-used.tsv", out.str())) lastUsedDirty_ = false;
    }
}

} // namespace stillwater::iface
