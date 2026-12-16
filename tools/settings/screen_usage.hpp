#pragma once

#include "services/apps.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace settings {

struct ScreenAppUsage {
    std::string id;
    std::string name;
    std::string iconPath;
    std::string desktopId;
    double screen = 0.0;
    double run = 0.0;
    int opens = 0;
    int64_t lastUsed = 0;
    std::array<double, 24> hours{};
    std::vector<double> days;
};

struct ScreenDayBucket {
    std::string dateIso;
    std::string shortLabel;
    std::string tipLabel;
    double screen = 0.0;
};

struct ScreenPeriodStats {
    double screen = 0.0;
    double run = 0.0;
    double previous = 0.0;
    std::array<double, 24> hours{};
    std::vector<ScreenDayBucket> days;
    std::vector<ScreenAppUsage> apps;
};

struct ScreenLastUsedRow {
    std::string id;
    std::string name;
    std::string iconPath;
    std::string desktopId;
    int64_t lastUsed = 0;
};

// Reads per-app screen time and runtime written by the compositor's UsageTracker
// ($XDG_STATE_HOME/myshell/usage/YYYY-MM-DD.tsv and last-used.tsv), and asks the
// compositor to flush in-memory counts (FLUSH_USAGE over myshell-wm.sock) on refresh().
class ScreenUsage {
public:
    ScreenUsage() = default;

    // Asks the compositor to flush today's usage and invalidates today's cache.
    // Returns true if the compositor acknowledged USAGE_FLUSHED.
    bool refresh(bool flushCompositor = true);

    uint64_t revision() const { return revision_; }

    ScreenPeriodStats period(const std::string &endIso, int days, const stillwater::svc::AppCatalog *catalog) const;
    std::vector<ScreenLastUsedRow> lastUsed(const stillwater::svc::AppCatalog *catalog) const;

    static std::string usageDir();
    static std::string todayIso();
    static std::string shiftIsoDate(const std::string &iso, int deltaDays);
    static std::string formatPeriodLabel(const std::string &range, const std::string &endIso, int offset);
    static std::string formatDuration(double seconds);
    static std::string formatWhen(int64_t epochSecs, int64_t nowSecs, bool use12h);

private:
    struct AppDay {
        int opens = 0;
        int64_t lastUsed = 0;
        std::array<double, 24> screen{};
        std::array<double, 24> run{};
    };
    using DayMap = std::map<std::string, AppDay>;

    struct AppMeta {
        std::string name;
        std::string iconPath;
        std::string desktopId;
    };

    const DayMap &readDay(const std::string &dateIso, const std::string &today) const;
    AppMeta resolveApp(const std::string &id, const stillwater::svc::AppCatalog *catalog) const;

    uint64_t revision_ = 0;
    mutable std::map<std::string, DayMap> cache_;
};

}  // namespace settings
