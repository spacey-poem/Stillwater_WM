// UPower (the battery, on battery), power-profiles-daemon (the mode) and
// the charge limit (the MyShell repo's system/charge-limit: a root service
// writing /run/myshell-charge-limit/state; "charge to 100 % once" is a
// request file it watches; power/power.cpp reads them the same way).
#include "services/backends.hpp"
#include "services/sdbus.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cmath>
#include <dirent.h>
#include <cstring>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

constexpr const char *kUPower = "org.freedesktop.UPower";
constexpr const char *kDisplay = "/org/freedesktop/UPower/devices/DisplayDevice";
constexpr const char *kProfiles = "org.freedesktop.UPower.PowerProfiles";
constexpr const char *kProfilesPath = "/org/freedesktop/UPower/PowerProfiles";
constexpr const char *kProfilesOld = "net.hadess.PowerProfiles";
constexpr const char *kProfilesOldPath = "/net/hadess/PowerProfiles";
constexpr const char *kFan = "org.myshell.FanControl";
constexpr const char *kFanPath = "/org/myshell/FanControl";
constexpr const char *kChargeState = "/run/myshell-charge-limit/state";
constexpr const char *kChargeRequestDir = "/run/myshell-charge-limit/request";
constexpr const char *kChargeRequest = "/run/myshell-charge-limit/request/full-once";

std::string rule(const char *sender, const char *path) {
    return std::string("type='signal',sender='") + sender +
           "',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',path='" + path + "'";
}

// What's shown, not the voltage or the luminance UPower also refreshes.
int onUPower(sd_bus_message *msg, void *ud, sd_bus_error *) {
    auto *st = static_cast<BusState *>(ud);
    const char *iface = nullptr;
    if (sd_bus_message_read_basic(msg, 's', &iface) < 0) return 0;
    bool want = false;
    static const char *shown[] = {"Percentage", "State", "IsPresent", "OnBattery", "EnergyRate",
                                  "EnergyFull", "TimeToEmpty", "TimeToFull", "Online"};
    sdbus::forEachEntry(msg, [&](const char *name, sd_bus_message *m) {
        for (const char *s : shown) want = want || !std::strcmp(name, s);
        sd_bus_message_skip(m, "v");
    });
    if (!want) {
        if (sd_bus_message_enter_container(msg, 'a', "s") >= 0) {
            const char *name = nullptr;
            while (sd_bus_message_read_basic(msg, 's', &name) > 0 && name) {
                for (const char *s : shown) want = want || !std::strcmp(name, s);
            }
            sd_bus_message_exit_container(msg);
        }
    }
    if (want) st->dirty |= Power;
    return 0;
}

int onProfile(sd_bus_message *, void *ud, sd_bus_error *) {
    static_cast<BusState *>(ud)->dirty |= Power;
    return 0;
}

// Without UPower (or the system bus): the kernel's power_supply class, as
// telemetry-service's PowerManager reads it (the first battery; any mains
// supply online). Re-read every 30 s (sysfs sends no change events).
bool readSysfs(Battery &b) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return false;
    std::string battery;
    bool mains = false;
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const std::string dir = std::string("/sys/class/power_supply/") + e->d_name;
        std::ifstream typeFile(dir + "/type");
        std::string type;
        typeFile >> type;
        if (type == "Battery" && battery.empty()) battery = dir;
        if (type == "Mains" || type == "USB") {
            int online = 0;
            std::ifstream(dir + "/online") >> online;
            mains = mains || online;
        }
    }
    closedir(d);
    if (battery.empty()) return false;
    std::string status;
    std::ifstream(battery + "/capacity") >> b.percent;
    std::getline(std::ifstream(battery + "/status"), status);
    b.present = true;
    b.charging = status == "Charging";
    b.full = status == "Full";
    const bool discharging = status == "Discharging";
    b.plugged = !discharging && (mains || b.charging || b.full);
    return true;
}

bool exists(const char *path) {
    struct stat s{};
    return stat(path, &s) == 0;
}

}  // namespace

void powerMatches(BusState &st) {
    sd_bus_add_match(st.sys, nullptr,
                     "type='signal',sender='org.freedesktop.UPower',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'",
                     onUPower, &st);
    sd_bus_add_match(st.sys, nullptr, rule(kProfiles, kProfilesPath).c_str(), onProfile, &st);
    sd_bus_add_match(st.sys, nullptr, rule(kProfilesOld, kProfilesOldPath).c_str(), onProfile, &st);
    sd_bus_add_match(st.sys, nullptr, rule(kFan, kFanPath).c_str(), onProfile, &st);
}

void readChargeLimit(BusState &st) {
    Battery &b = st.status.battery;
    b.limitAvailable = b.limitHolding = b.fullOnceReached = false;
    if (std::ifstream in(kChargeState); in) {
        b.limitAvailable = true;
        std::string line;
        while (std::getline(in, line)) {
            const size_t eq = line.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            const std::string key = line.substr(0, eq), val = line.substr(eq + 1);
            if (key == "mode") b.limitHolding = val == "idle";
            else if (key == "lower") b.limitLower = std::atoi(val.c_str());
            else if (key == "upper") b.limitUpper = std::atoi(val.c_str());
            else if (key == "full_once") b.fullOnceReached = val == "reached";
            else if (key == "enabled" && val != "1") b.limitAvailable = false;
        }
    }
    b.fullOnce = exists(kChargeRequest);
    // Until the root service has seen a fresh request, its old state still
    // says holding: show the request's answer, not that.
    if (b.fullOnce && monoMs() - st.chargeRequestAt < 5000) b.limitHolding = false;
    if (!b.fullOnce) b.fullOnceReached = false;
}

void readPower(BusState &st) {
    Battery b;
    uint32_t state = 0;
    st.powerFallback = !st.sys;
    if (st.sys && !sdbus::getAll(st.sys, kUPower, kDisplay, "org.freedesktop.UPower.Device", [&](const char *name, const sdbus::Var &v) {
        if (!std::strcmp(name, "IsPresent")) b.present = v.b();
        else if (!std::strcmp(name, "Percentage")) b.percent = int(std::lround(v.d));
        else if (!std::strcmp(name, "State")) state = uint32_t(v.i);
        else if (!std::strcmp(name, "EnergyRate")) b.watts = std::round(v.d * 10) / 10;
        else if (!std::strcmp(name, "EnergyFull")) b.capacityWh = std::round(v.d * 10) / 10;
        else if (!std::strcmp(name, "TimeToEmpty")) b.toEmpty = v.i / 60 * 60;
        else if (!std::strcmp(name, "TimeToFull")) b.toFull = v.i / 60 * 60;
    }))
        st.powerFallback = true;
    if (st.powerFallback) {
        readSysfs(b);
        st.powerReadAt = monoMs();
    } else if (b.present) {
        sdbus::Var onBattery;
        const bool known = sdbus::get(st.sys, kUPower, "/org/freedesktop/UPower", kUPower, "OnBattery", onBattery);
        b.charging = state == 1;
        b.full = state == 4;
        const bool discharging = state == 2 || state == 3;
        b.plugged = !discharging && (b.charging || b.full || state == 5 || (known && !onBattery.b()));
    } else {
        b = Battery{};
    }
    auto readProfilesFrom = [&](const char *dest, const char *path) {
        return sdbus::getAllRaw(st.sys, dest, path, dest, [&](const char *name, sd_bus_message *m) {
            if (!std::strcmp(name, "ActiveProfileHolds")) {
                char t = 0;
                const char *c = nullptr;
                if (sd_bus_message_peek_type(m, &t, &c) > 0 && t == 'v' && c && !std::strcmp(c, "aa{sv}") &&
                    sd_bus_message_enter_container(m, 'v', c) >= 0) {
                    if (sd_bus_message_enter_container(m, 'a', "a{sv}") >= 0) {
                        while (sd_bus_message_peek_type(m, &t, &c) > 0) {
                            std::string app, reason;
                            sdbus::readDict(m, [&](const char *k, const sdbus::Var &dv) {
                                if (!std::strcmp(k, "ApplicationId")) app = dv.s;
                                else if (!std::strcmp(k, "Reason")) reason = dv.s;
                            });
                            ++b.profileHolds;
                            if (b.profileHoldReason.empty()) b.profileHoldReason = !reason.empty() ? reason : app;
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                    return;
                }
            }
            sdbus::Var v;
            sdbus::readVar(m, v);
            if (!std::strcmp(name, "ActiveProfile")) b.profile = v.s;
            else if (!std::strcmp(name, "PerformanceDegraded")) b.profileDegraded = v.s;
        });
    };
    if (st.sys && !readProfilesFrom(kProfiles, kProfilesPath))
        readProfilesFrom(kProfilesOld, kProfilesOldPath);

    if (st.sys && sdbus::getAll(st.sys, kFan, kFanPath, kFan, [&](const char *name, const sdbus::Var &v) {
        b.fanAvailable = true;
        if (!std::strcmp(name, "ProfileLimits")) {
            const auto doc = stillwater::json::parse(v.s);
            if (doc.isObject()) {
                b.limitPowerSaver = doc.num("power-saver", 0);
                b.limitBalanced = doc.num("balanced", 0);
                b.limitPerformance = doc.num("performance", 0);
            }
        } else if (!std::strcmp(name, "Pl1Max")) b.pl1Max = std::max(4, int(v.i));
        else if (!std::strcmp(name, "Pl1Default")) b.pl1Default = std::max(4, int(v.i));
        else if (!std::strcmp(name, "Pl2Default")) b.pl2Default = std::max(4, int(v.i));
        else if (!std::strcmp(name, "ClampBursts")) b.clampBursts = v.b();
        else if (!std::strcmp(name, "TurboEnabled")) b.turboEnabled = v.b();
        else if (!std::strcmp(name, "MaxPerfPct")) b.maxPerfPct = std::clamp(int(v.i), 30, 100);
        else if (!std::strcmp(name, "PstateAvailable")) b.pstateAvailable = v.b();
    })) {
        // populated above
    }
    // The charge limit's fields are the file's, read on its own.
    const Battery &old = st.status.battery;
    b.limitAvailable = old.limitAvailable, b.limitHolding = old.limitHolding;
    b.limitLower = old.limitLower, b.limitUpper = old.limitUpper;
    b.fullOnce = old.fullOnce, b.fullOnceReached = old.fullOnceReached;
    st.status.battery = b;
    readChargeLimit(st);
}

void powerCommand(BusState &st, const Command &c) {
    auto fanReply = [&st](const char *label) -> sdbus::Reply {
        return [&st, label](sd_bus_message *, const sd_bus_error *err) {
            if (err) {
                st.status.fanError = std::string(label) + ": " + sdbus::errorText(err);
                ++st.status.fanErrorSeq;
            }
            st.dirty |= Power;
        };
    };
    if (c.kind == Command::PowerProfile) {
        sd_bus_error err = SD_BUS_ERROR_NULL;
        if (sd_bus_set_property(st.sys, kProfiles, kProfilesPath, kProfiles, "ActiveProfile", &err, "s", c.text.c_str()) < 0) {
            sd_bus_error_free(&err);
            err = SD_BUS_ERROR_NULL;
            sd_bus_set_property(st.sys, kProfilesOld, kProfilesOldPath, kProfilesOld, "ActiveProfile", &err, "s", c.text.c_str());
        }
        sd_bus_error_free(&err);
        st.dirty |= Power;
    } else if (c.kind == Command::ChargeFullOnce) {
        // The request directory is root:wheel 2775; the root service (a path
        // unit) notices the file and lets the EC charge on.
        if (c.on) {
            if (exists(kChargeRequestDir))
                if (std::ofstream out(kChargeRequest); out) out << "1\n";
        } else {
            unlink(kChargeRequest);
        }
        st.chargeRequestAt = monoMs();
        readChargeLimit(st);
    } else if (c.kind == Command::FanProfileLimit && st.sys) {
        Battery &b = st.status.battery;
        if (c.target == "power-saver") b.limitPowerSaver = c.value;
        else if (c.target == "balanced") b.limitBalanced = c.value;
        else if (c.target == "performance") b.limitPerformance = c.value;
        std::ostringstream js;
        js << "{\"power-saver\":" << stillwater::json::number(b.limitPowerSaver)
           << ",\"balanced\":" << stillwater::json::number(b.limitBalanced)
           << ",\"performance\":" << stillwater::json::number(b.limitPerformance) << "}";
        const std::string payload = js.str();
        sdbus::callAsync(st.sys, kFan, kFanPath, kFan, "SetProfileLimits",
                         [payload](sd_bus_message *m) { return sd_bus_message_append(m, "s", payload.c_str()); },
                         fanReply("Processor limit"));
    } else if (c.kind == Command::FanClampBursts && st.sys) {
        st.status.battery.clampBursts = c.on;
        sdbus::callAsync(st.sys, kFan, kFanPath, kFan, "SetClampBursts",
                         [on = c.on](sd_bus_message *m) { return sd_bus_message_append(m, "b", on ? 1 : 0); },
                         fanReply("Burst power limit"));
    } else if (c.kind == Command::FanTurbo && st.sys) {
        st.status.battery.turboEnabled = c.on;
        sdbus::callAsync(st.sys, kFan, kFanPath, kFan, "SetTurbo",
                         [on = c.on](sd_bus_message *m) { return sd_bus_message_append(m, "b", on ? 1 : 0); },
                         fanReply("Turbo boost"));
    } else if (c.kind == Command::FanMaxPerfPct && st.sys) {
        const uint32_t pct = uint32_t(std::clamp(int(std::lround(c.value)), 30, 100));
        st.status.battery.maxPerfPct = int(pct);
        sdbus::callAsync(st.sys, kFan, kFanPath, kFan, "SetMaxPerfPct",
                         [pct](sd_bus_message *m) { return sd_bus_message_append(m, "u", pct); },
                         fanReply("Speed ceiling"));
    }
}

}  // namespace stillwater::svc
