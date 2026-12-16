// Settings > System > Date & Time (pages/time.cpp):
//   - 12-hour / 24-hour time format stored in TelemetryService.conf [Time] format
//   - Automatic network time (NTP) via org.freedesktop.timedate1
//   - Searchable IANA time zone picker via org.freedesktop.timedate1
#include "app.hpp"
#include "util/i18n.hpp"
#include "util/time_format.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unistd.h>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;
namespace i18n = stillwater::i18n;
namespace ch = std::chrono;

namespace {

std::string toLowerSpaced(std::string s) {
    for (char &c : s) {
        if (c == '_') c = ' ';
        else c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string prettyZoneName(std::string z) {
    for (char &c : z)
        if (c == '_') c = ' ';
    const size_t slash = z.find('/');
    if (slash == std::string::npos) return z;
    return z.substr(slash + 1) + " · " + z.substr(0, slash);
}

std::string readLocaltimeSymlink() {
    char buf[512];
    const ssize_t n = ::readlink("/etc/localtime", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    std::string target(buf);
    const std::string marker = "zoneinfo/";
    const size_t p = target.find(marker);
    if (p != std::string::npos) return target.substr(p + marker.size());
    return {};
}

std::vector<std::string> readZoneTabFallback() {
    std::vector<std::string> out;
    std::ifstream in("/usr/share/zoneinfo/zone1970.tab");
    if (!in) in.open("/usr/share/zoneinfo/zone.tab");
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string cc, coords, tz;
        if (ss >> cc >> coords >> tz) out.push_back(tz);
    }
    out.push_back("UTC");
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string zoneSummary(const std::string &zone) {
    try {
        const auto *z = ch::locate_zone(zone);
        const auto now = ch::system_clock::now();
        const auto info = z->get_info(now);
        const int offSec = int(info.offset.count());
        const int absMin = std::abs(offSec) / 60;
        char offBuf[24];
        if (offSec == 0) {
            std::snprintf(offBuf, sizeof(offBuf), "UTC");
        } else {
            std::snprintf(offBuf, sizeof(offBuf), "UTC%c%02d:%02d",
                          offSec >= 0 ? '+' : '-', absMin / 60, absMin % 60);
        }
        const auto local = z->to_local(ch::floor<ch::seconds>(now));
        const auto tod = ch::hh_mm_ss(local - ch::floor<ch::days>(local));
        const int mins = int(tod.hours().count()) * 60 + int(tod.minutes().count());
        return std::string(offBuf) + " · " + stillwater::timefmt::formatMinutes(mins);
    } catch (...) {
        return {};
    }
}

bool queryTimedate(std::string &tzOut, bool &canNtp, bool &ntp, bool &ntpSynced,
                   std::vector<std::string> *listOut) {
    sd_bus *bus = nullptr;
    if (sd_bus_open_system(&bus) < 0 || !bus) return false;

    auto readStrProp = [&](const char *prop, std::string &dst) {
        char *s = nullptr;
        if (sd_bus_get_property_string(bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                                       "org.freedesktop.timedate1", prop, nullptr, &s) >= 0 && s) {
            dst = s;
            std::free(s);
        }
    };
    auto readBoolProp = [&](const char *prop, bool &dst) {
        int b = 0;
        if (sd_bus_get_property_trivial(bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                                        "org.freedesktop.timedate1", prop, nullptr, 'b', &b) >= 0) {
            dst = b != 0;
        }
    };

    readStrProp("Timezone", tzOut);
    readBoolProp("CanNTP", canNtp);
    readBoolProp("NTP", ntp);
    readBoolProp("NTPSynchronized", ntpSynced);

    if (listOut && listOut->empty()) {
        sd_bus_message *reply = nullptr;
        sd_bus_error err = SD_BUS_ERROR_NULL;
        if (sd_bus_call_method(bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                               "org.freedesktop.timedate1", "ListTimezones",
                               &err, &reply, "") >= 0 && reply) {
            if (sd_bus_message_enter_container(reply, 'a', "s") >= 0) {
                const char *s = nullptr;
                while (sd_bus_message_read_basic(reply, 's', &s) > 0) {
                    if (s && *s) listOut->emplace_back(s);
                }
                sd_bus_message_exit_container(reply);
            }
            sd_bus_message_unref(reply);
        }
        sd_bus_error_free(&err);
    }

    sd_bus_flush_close_unref(bus);
    return !tzOut.empty();
}

const std::vector<std::string> &commonZones() {
    static const std::vector<std::string> kCommon = {
        "UTC",
        "America/New_York",
        "America/Chicago",
        "America/Denver",
        "America/Los_Angeles",
        "America/Sao_Paulo",
        "Europe/London",
        "Europe/Paris",
        "Europe/Berlin",
        "Asia/Dubai",
        "Asia/Kolkata",
        "Asia/Singapore",
        "Asia/Tokyo",
        "Australia/Sydney",
    };
    return kCommon;
}

}  // namespace

void App::timeRefresh() {
    timeInit_ = true;
    if (!queryTimedate(tzCurrent_, ntpCan_, ntpEnabled_, ntpSynced_, &tzAll_)) {
        if (tzCurrent_.empty()) tzCurrent_ = readLocaltimeSymlink();
    }
    if (tzAll_.empty()) tzAll_ = readZoneTabFallback();
    stillwater::timefmt::syncTimezone(true);
}

void App::timeRunAsync(const std::string &method, const std::string &strArg, bool boolArg, bool isTz) {
    if (tzBusy_) return;
    tzBusy_ = true;
    tzError_.clear();
    std::thread([this, method, strArg, boolArg, isTz] {
        sd_bus *bus = nullptr;
        std::string errMsg;
        if (sd_bus_open_system(&bus) < 0 || !bus) {
            errMsg = "Could not connect to system bus";
        } else {
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_message *reply = nullptr;
            int r = -1;
            if (isTz) {
                r = sd_bus_call_method(bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                                       "org.freedesktop.timedate1", method.c_str(),
                                       &err, &reply, "sb", strArg.c_str(), 1);
            } else {
                r = sd_bus_call_method(bus, "org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                                       "org.freedesktop.timedate1", method.c_str(),
                                       &err, &reply, "bb", boolArg ? 1 : 0, 1);
            }
            if (r < 0) {
                errMsg = err.message && *err.message ? err.message : std::strerror(-r);
            }
            if (reply) sd_bus_message_unref(reply);
            sd_bus_error_free(&err);
            sd_bus_flush_close_unref(bus);
        }
        {
            std::lock_guard<std::mutex> lk(timeMu_);
            timeOpError_ = std::move(errMsg);
            timeOpDone_ = true;
        }
        ui_.wake();
    }).detach();
}

void App::timePage(float x, float &y, float w) {
    if (!timeInit_) timeRefresh();

    {
        std::lock_guard<std::mutex> lk(timeMu_);
        if (timeOpDone_) {
            timeOpDone_ = false;
            tzBusy_ = false;
            tzError_ = std::move(timeOpError_);
            timeOpError_.clear();
            if (tzError_.empty()) {
                timeRefresh();
                notify({Notice::Info, i18n::tr("settings.time.updated", "Time settings updated")});
            }
        }
    }

    const auto &P = ui_.pal();
    const bool is12h = stillwater::timefmt::is12Hour();

    // ── Live preview card ──
    {
        std::tm tm{};
        stillwater::timefmt::localTimeOf(std::time(nullptr), tm);
        char dateBuf[64];
        std::strftime(dateBuf, sizeof(dateBuf), "%A, %-d %B %Y", &tm);
        const std::string timeStr = stillwater::timefmt::formatTimeNow();
        const std::string tzLabel = tzCurrent_.empty() ? "System default"
                                                       : (prettyZoneName(tzCurrent_) + " (" + zoneSummary(tzCurrent_) + ")");

        card({x, y, w, 96.f});
        label(ui_, timeStr, {x + 20, y + 14, w - 40, 36}, type::headlineMedium.tnum(), P.colorOnSurface);
        label(ui_, std::string(dateBuf) + "  ·  " + tzLabel, {x + 20, y + 54, w - 40, 24},
              type::bodyMedium, P.colorOnSurfaceVariant);
        y += 116.f;
    }

    // ── Time format ──
    section("time_format", i18n::tr("settings.time.formatSection", "Time format"), x, y, w);
    {
        card({x, y, w, 108.f});
        listRow(ui_, "time/formatRow", {x + 4, y + 4, w - 8, 52.f},
                {.icon = "schedule",
                 .text = i18n::tr("settings.time.clockFormat", "Clock format"),
                 .supportingText = i18n::tr("settings.time.clockFormatDesc",
                                            "Applies to the top bar, dock, lock screen, calendar, notifications and timers"),
                 .flags = kNoHover});
        const std::vector<Segment> opts = {
            {"24h", i18n::tr("settings.time.24h", "24-hour (14:30)")},
            {"12h", i18n::tr("settings.time.12h", "12-hour (2:30 PM)")},
        };
        segmented(ui_, "time/format", x + 16, y + 58.f, opts, is12h ? "12h" : "24h", !readOnly_, 10.f);
        y += 128.f;
    }

    // ── Network time (NTP) ──
    section("ntp", i18n::tr("settings.time.ntpSection", "Network time"), x, y, w);
    {
        card({x, y, w, 64.f});
        const std::string sub = !ntpCan_ ? i18n::tr("settings.time.ntpUnavailable", "Automatic time sync is unavailable")
                              : ntpEnabled_ ? (ntpSynced_ ? i18n::tr("settings.time.ntpSynced", "Synchronized with network time")
                                                          : i18n::tr("settings.time.ntpPending", "Enabled, waiting for sync"))
                                            : i18n::tr("settings.time.ntpOff", "Manual system clock");
        listRow(ui_, "time/ntpRow", {x + 4, y + 4, w - 8, 56.f},
                {.icon = "sync",
                 .text = i18n::tr("settings.time.ntpToggle", "Automatic date & time"),
                 .supportingText = sub,
                 .trailingWidth = 64.f,
                 .flags = kNoHover});
        toggleSwitch(ui_, "time/ntp/switch", x + w - 64.f, y + 18.f, ntpEnabled_, !readOnly_ && ntpCan_ && !tzBusy_, false);
        y += 84.f;
    }

    // ── Time zone ──
    section("timezone", i18n::tr("settings.time.tzSection", "Time zone"), x, y, w);
    {
        std::vector<std::string> shown;
        const std::string q = toLowerSpaced(tzSearch_.text);
        if (q.empty()) {
            if (!tzCurrent_.empty()) shown.push_back(tzCurrent_);
            for (const auto &z : commonZones()) {
                if (z != tzCurrent_) shown.push_back(z);
            }
        } else {
            for (const auto &z : tzAll_) {
                if (toLowerSpaced(z).find(q) != std::string::npos) {
                    shown.push_back(z);
                    if (shown.size() >= 40) break;
                }
            }
        }

        const float headerH = 68.f;
        const float errH = tzError_.empty() ? 0.f : 32.f;
        const float rowH = 60.f;
        const float listH = shown.empty() ? 56.f : float(shown.size()) * rowH;
        const float footH = q.empty() ? 32.f : 0.f;
        card({x, y, w, headerH + errH + listH + footH + 8.f});

        float yy = y + 8.f;
        tzSearchBox_ = {x + 16, yy, w - 32, 44.f};
        searchField(ui_, "time/tzSearch", tzSearchBox_, tzSearch_,
                    {.placeholder = i18n::tr("settings.time.searchTz", "Search city, region or UTC..."),
                     .focused = focus_ == 15});
        yy += headerH - 4.f;

        if (!tzError_.empty()) {
            label(ui_, tzError_, {x + 20, yy + 4, w - 40, 24}, type::bodySmall, P.errorColor);
            yy += errH;
        }

        if (shown.empty()) {
            fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            label(ui_, i18n::tr("settings.time.noTzMatch", "No matching time zones"),
                  {x + 20, yy + 14, w - 40, 28}, type::bodyMedium, P.colorOnSurfaceVariant);
            yy += 56.f;
        } else {
            for (size_t i = 0; i < shown.size(); ++i) {
                const std::string &z = shown[i];
                const bool active = (z == tzCurrent_);
                fill(ui_, {x + 16, yy, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
                const PillSpec btn{
                    .text = active ? i18n::tr("common.active", "Active") : i18n::tr("common.use", "Use"),
                    .variant = active ? PillVariant::Filled : PillVariant::Tonal,
                    .compact = true,
                    .zoomHover = true,
                    .enabled = !active && !readOnly_ && !tzBusy_,
                };
                const float bw = pillWidth(ui_, btn);
                listRow(ui_, "time/tzRow/" + z, {x + 4, yy + 2, w - 8, rowH - 4.f},
                        {.icon = active ? "check_circle" : "public",
                         .text = prettyZoneName(z),
                         .supportingText = zoneSummary(z),
                         .trailingWidth = bw + 12.f,
                         .flags = kNoHover});
                pillButton(ui_, "time/tzUse/" + z, x + w - 16 - bw, yy + 12.f, btn);
                yy += rowH;
            }
        }

        if (q.empty()) {
            label(ui_, "Showing common time zones · type above to search all " + std::to_string(tzAll_.size()) + " zones",
                  {x + 20, yy + 6, w - 40, 22}, type::bodySmall, P.colorOnSurfaceVariant);
        }

        y += headerH + errH + listH + footH + 24.f;
    }
}

bool App::timeEvent(const Event &e) {
    std::string tail;
    if (e.under("time/format/", &tail)) {
        if (readOnly_) return true;
        stillwater::timefmt::set12Hour(tail == "12h");
        dirty_ = true;
        return true;
    }
    if (e.is("time/ntp") || e.is("time/ntp/switch")) {
        if (readOnly_ || !ntpCan_ || tzBusy_) return true;
        timeRunAsync("SetNTP", "", !ntpEnabled_, false);
        return true;
    }
    if (e.is("time/tzSearch")) {
        focus(15);
        return true;
    }
    if (e.is("time/tzSearch/clear")) {
        tzSearch_.clear(monoMs());
        focus(15);
        return true;
    }
    if (e.under("time/tzUse/", &tail)) {
        if (readOnly_ || tzBusy_ || tail.empty()) return true;
        timeRunAsync("SetTimezone", tail, false, true);
        return true;
    }
    return false;
}

}  // namespace settings
