// "fan": fan and CPU power control through org.myshell.FanControl, the root
// daemon myshell-fand (the MyShell repo's system/fan), as the shell's
// FanControl did. Modes: auto (thermald + EC), custom (the user's
// temperature steps for fan rpm and the sustained CPU limit), learn (fan
// model learning), manual.
//
// The discrete state follows the daemon's PropertiesChanged; the live
// readings (temperature, rpm, power) are polled every 2 s while someone
// asked for them in the last 2 minutes (DO fan live on, sent again by a
// page that stays open).
//
// State: { available, lastError, live, props: {Mode, SavedMode, FanStep, ...,
//          Curve: {...}, ProfileLimits: {...}} } (the daemon's property names)
// DO fan auto | use-curve | stop-learning
// DO fan curve <json> | learn <hours> | profile-limit <profile> <watts>
// DO fan turbo on|off | max-perf <pct> | clamp on|off | live on|off | refresh
#include "daemon.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include "services/sdbus.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cstdio>
#include <map>

namespace settingsd {

namespace {

namespace sdbus = stillwater::svc::sdbus;

const char *kService = "org.myshell.FanControl";
const char *kPath = "/org/myshell/FanControl";
const char *kIface = "org.myshell.FanControl";
constexpr int64_t kPollMs = 2000;
constexpr int64_t kLiveMs = 120000;

class Fan : public Service {
public:
    explicit Fan(Daemon &d) : Service(d) {}
    const char *name() const override { return "fan"; }

    void start() override {
        if (!d_.system || !*d_.system) return;
        d_.system->onSignal(kService, kPath, "org.freedesktop.DBus.Properties", "PropertiesChanged", [this](sd_bus_message *m) {
            const char *iface = nullptr;
            if (sd_bus_message_read(m, "s", &iface) < 0 || !iface || std::string(iface) != kIface) return;
            available_ = true;
            bool any = false;
            sdbus::readDict(m, [&](const char *n, const sdbus::Var &v) { any |= put(n, v); });
            if (any) changed();
        });
        d_.system->onOwnerChanged(kService, [this](const std::string &, const std::string &now) {
            if (now.empty()) reset();
            else fetch();
        });
        fetch();
        poll_ = d_.loop.timer(kPollMs, [this] {
            if (monoMs() < liveUntil_) fetch();
        }, kPollMs);
    }

    std::string state() const override {
        JsonW j;
        j.beginObj().boolean("available", available_).str("lastError", lastError_).boolean("live", monoMs() < liveUntil_);
        j.beginObj("props");
        for (const auto &[k, v] : props_) {
            if ((k == "Curve" || k == "ProfileLimits") && v.type == 's') {
                const auto parsed = stillwater::json::parse(v.s);
                if (parsed.isObject() || parsed.isArray()) {
                    j.raw(k, v.s);
                    continue;
                }
            }
            switch (v.type) {
            case 'b': j.boolean(k, v.b()); break;
            case 'd': j.num(k, v.d); break;
            case 's': case 'o': case 'g': j.str(k, v.s); break;
            case 'A':
                j.beginArr(k);
                for (const auto &s : v.strs) j.str(s);
                j.endArr();
                break;
            default: j.num(k, double(v.i)); break;
            }
        }
        j.endObj().endObj();
        return j.done();
    }

    bool command(const std::string &verb, const std::string &args, std::string &, std::string &err) override {
        if (verb == "live") {
            liveUntil_ = parseBool(args, true) ? monoMs() + kLiveMs : 0;
            if (liveUntil_) fetch();
            changed();
            return true;
        }
        if (verb == "refresh") return fetch(), true;
        if (!d_.system || !*d_.system) return err = "no system bus", false;
        if (!available_) return err = "myshell-fand is not running", false;
        if (verb == "auto") return call("SetAuto", {}), true;
        if (verb == "use-curve") return call("UseCurve", {}), true;
        if (verb == "stop-learning") return call("StopLearning", {}), true;
        if (verb == "curve") {
            if (!stillwater::json::parse(args).isObject()) return err = "curve: a JSON object", false;
            const std::string json = args;
            return call("SetCurve", [json](sd_bus_message *m) { return sd_bus_message_append(m, "s", json.c_str()); }), true;
        }
        if (verb == "learn") {
            const double hours = std::atof(args.c_str());
            if (hours <= 0) return err = "learn <hours>", false;
            return call("StartLearning", [hours](sd_bus_message *m) { return sd_bus_message_append(m, "d", hours); }), true;
        }
        if (verb == "profile-limit") {
            const auto p = splitOn(args, ' ');
            if (p.size() != 2) return err = "profile-limit <profile> <watts>", false;
            JsonW j;
            j.beginObj().num(p[0], std::atof(p[1].c_str())).endObj();
            const std::string json = j.done();
            return call("SetProfileLimits", [json](sd_bus_message *m) { return sd_bus_message_append(m, "s", json.c_str()); }), true;
        }
        if (verb == "turbo" || verb == "clamp") {
            const int on = parseBool(args, true) ? 1 : 0;
            return call(verb == "turbo" ? "SetTurbo" : "SetClampBursts",
                        [on](sd_bus_message *m) { return sd_bus_message_append(m, "b", on); }), true;
        }
        if (verb == "max-perf") {
            const uint32_t pct = uint32_t(std::clamp(std::atoi(args.c_str()), 1, 100));
            return call("SetMaxPerfPct", [pct](sd_bus_message *m) { return sd_bus_message_append(m, "u", pct); }), true;
        }
        err = "unknown verb";
        return false;
    }

private:
    bool put(const std::string &name, const sdbus::Var &v) {
        auto it = props_.find(name);
        if (it != props_.end() && it->second.type == v.type && it->second.i == v.i && it->second.d == v.d &&
            it->second.s == v.s && it->second.strs == v.strs)
            return false;
        props_[name] = v;
        return true;
    }

    void fetch() {
        if (!d_.system || !*d_.system) return;
        sdbus::callAsync(d_.system->get(), kService, kPath, "org.freedesktop.DBus.Properties", "GetAll",
                         [](sd_bus_message *m) { return sd_bus_message_append(m, "s", kIface); },
                         [this](sd_bus_message *reply, const sd_bus_error *e) {
                             if (e) {
                                 reset();
                                 return;
                             }
                             bool any = !available_;
                             available_ = true;
                             sdbus::readDict(reply, [&](const char *n, const sdbus::Var &v) { any |= put(n, v); });
                             if (any) changed();
                         });
    }

    void reset() {
        const bool was = available_ || !props_.empty();
        available_ = false;
        props_.clear();
        if (was) changed();
    }

    void call(const char *method, std::function<int(sd_bus_message *)> args) {
        const std::string m = method;
        sdbus::callAsync(d_.system->get(), kService, kPath, kIface, method, args,
                         [this, m](sd_bus_message *, const sd_bus_error *e) {
                             const std::string err = e ? sdbus::errorText(e) : std::string();
                             if (e) std::fprintf(stderr, "settingsd: FanControl %s failed: %s\n", m.c_str(), err.c_str());
                             if (err != lastError_) {
                                 lastError_ = err;
                                 changed();
                             }
                             fetch();
                         });
    }

    std::map<std::string, sdbus::Var> props_;
    bool available_ = false;
    std::string lastError_;
    int64_t liveUntil_ = 0;
    uint64_t poll_ = 0;
};

}  // namespace

std::unique_ptr<Service> makeFan(Daemon &d) { return std::make_unique<Fan>(d); }

}  // namespace settingsd
