// "timers": the settings timers and schedules (timer_engine.hpp), with the
// catalogue of what they may change and how each one reaches its owner:
//
//   darkMode            the compositor: SET_DARK / EVENT:DARK on myshell-wm.sock
//   adaptiveBrightness  the compositor: SET_ADAPTIVE_BRIGHTNESS enabled
//                       (adaptive_brightness.conf when it is away)
//   autocorrect         input.conf MYSHELL_AUTOCORRECT_ENABLED (telemetry-service's
//                       InputManager watches it and starts/stops the daemon)
//   audioFocus          PlayerManager.conf audioFocusEnabled (telemetry-service
//                       re-reads it under MYSHELL_SETTINGSD)
//   doNotDisturb, notificationBanners, notificationSounds
//                       TelemetryService.conf [Notifications] / [Sounds]
//                       (the plugin's notify store re-reads it)
//   stayAwake, dim/lock/dpms/suspend/kbdDimTimeout
//                       power.conf (myshell-autostart.sh restarts the idle daemon)
//
// Layout settings (dock size, scale) are left out on purpose: reverting them
// reshuffles every window without warning.
//
// State: { timers:[...], schedules:[...], catalog:[...] } (see stateJson)
// DO timers start <key> <value> <end>        end: epoch ms, or +<seconds>; → {"id"}
// DO timers update <id> <value> <end>
// DO timers cancel|keep <id|key>             end now: restore / keep the timed value
// DO timers schedule add <key> <value> <days> <startMin> <durationMin>   → {"id"}
// DO timers schedule update <id> <value> <days> <startMin> <durationMin>
// DO timers schedule remove|skip|run <id>
// DO timers schedule enable <id> on|off
#include "daemon.hpp"
#include "jsonw.hpp"
#include "timer_engine.hpp"
#include "util.hpp"
#include "wm_client.hpp"

#include <cstdio>
#include <map>
#include <optional>
#include <sstream>

namespace settingsd {

namespace {

constexpr int64_t kStartupGraceMs = 3000;  // the compositor's EVENT:DARK comes in first
constexpr int64_t kWakeSettleMs = 1500;

struct IdleSteps {
    int dim, lock, dpms, suspend;
};
constexpr IdleSteps kAwake{0, 0, 0, 0};
constexpr IdleSteps kIdleDefaults{120, 300, 330, 900};  // what myshell-autostart.sh seeds

const std::vector<std::pair<int, std::string>> kOnOff = {{1, "On"}, {0, "Off"}};
const std::vector<std::pair<int, std::string>> kTimeouts = {
    {0, "Never"},     {30, "30 sec"},   {60, "1 min"},     {120, "2 min"},  {300, "5 min"},
    {600, "10 min"},  {900, "15 min"},  {1800, "30 min"},  {3600, "1 hour"},
};

class Timers : public Service {
public:
    explicit Timers(Daemon &d) : Service(d), engine_(configHome() + "/MyShell/SettingsTimers.conf") {}
    const char *name() const override { return "timers"; }

    void start() override {
        buildCatalog();
        engine_.load();
        engine_.onChanged([this] {
            changed();
            arm();
        });
        engine_.setHandOver([](const TimerEngine::Timer &ending, std::vector<TimerEngine::Timer> &others) {
            handOver(ending, others);
        });
        d_.store.listen([this](const std::string &dom, const std::string &, const std::string *) {
            if (dom == "telemetry" || dom == "power" || dom == "input" || dom == "playermgr" || dom == "adaptive") valuesMaybeChanged();
        });
        if (d_.wm) d_.wm->onDarkChanged([this] {
            const bool back = !darkKnown_ && d_.wm->dark() >= 0;  // the compositor (re)connected
            darkKnown_ = d_.wm->dark() >= 0;
            if (back) {
                // What it starts with isn't a choice: the timers' values go back in place.
                lastMap_["darkMode"] = std::nullopt;
                lastMap_["adaptiveBrightness"] = std::nullopt;
                engine_.enforce("darkMode");
                engine_.enforce("adaptiveBrightness");
            }
            valuesMaybeChanged();
            engine_.tick();  // a timer waiting for the value can end, a schedule waiting for it can start
            arm();
        });
        if (d_.system && *d_.system)
            d_.system->onSignal("org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
                                "PrepareForSleep", [this](sd_bus_message *m) {
                                    int sleeping = 0;
                                    if (sd_bus_message_read(m, "b", &sleeping) < 0 || sleeping) return;
                                    d_.loop.cancel(wake_);
                                    wake_ = d_.loop.timer(kWakeSettleMs, [this] {
                                        wake_ = 0;
                                        engine_.tick();
                                        arm();
                                    });
                                });
        // The state the file says the session should have, at once (before the shell
        // and the plugin's UI have settled on stale values): the running timers' values
        // back in place, the schedules whose window is open now joined (one that ended
        // while nothing ran is restored). A setting whose value isn't known yet (dark
        // mode, until the compositor answers) is applied when it is.
        engine_.tick();
        engine_.enforce();
        lastValues_ = values();
        lastMap_ = valueMap();
        arm();
        // Once more after the values have settled (dark mode arrives from the compositor).
        wake_ = d_.loop.timer(kStartupGraceMs, [this] {
            wake_ = 0;
            engine_.tick();
            arm();
        });
    }

    void stop() override {
        d_.loop.cancel(wake_);
        d_.loop.cancel(check_);
    }

    std::string state() const override { return engine_.stateJson(); }

    bool command(const std::string &verb, const std::string &args, std::string &reply, std::string &err) override {
        std::istringstream in(args);
        auto endOf = [&](const std::string &s, int64_t &out) {
            if (s.empty()) return false;
            if (s[0] == '+') out = engine_.now() + std::atoll(s.c_str() + 1) * 1000;
            else out = std::atoll(s.c_str());
            return out > engine_.now();
        };
        auto idReply = [&](const std::string &id) {
            if (id.empty()) return false;
            JsonW j;
            j.beginObj().str("id", id).endObj();
            reply = j.done();
            return true;
        };
        if (verb == "start" || verb == "update") {
            std::string target, end;
            int value = 0;
            int64_t endMs = 0;
            if (!(in >> target >> value >> end) || !endOf(end, endMs)) return err = "usage: " + verb + " <key|id> <value> <epoch-ms|+seconds> (in the future)", false;
            if (verb == "start") {
                if (!engine_.setting(target)) return err = "not a timeable setting: " + target, false;
                if (!idReply(engine_.start(target, value, endMs))) return err = "could not start", false;
                return true;
            }
            if (!engine_.update(target, value, endMs)) return err = "no such timer", false;
            return true;
        }
        if (verb == "cancel" || verb == "keep") {
            std::string target;
            in >> target;
            if (!(verb == "cancel" ? engine_.cancel(target) : engine_.keep(target))) return err = "no such timer", false;
            return true;
        }
        if (verb == "schedule") {
            std::string op, target;
            in >> op >> target;
            if (op == "add" || op == "update") {
                int value = 0, days = 0, startMin = 0, durationMin = 0;
                if (!(in >> value >> days >> startMin >> durationMin))
                    return err = "usage: schedule " + op + " <key|id> <value> <days> <startMin> <durationMin>", false;
                if (op == "add") {
                    if (!idReply(engine_.addSchedule(target, value, days, startMin, durationMin)))
                        return err = "bad schedule (key, days 1..127, start 0..1439, duration 1..1439)", false;
                    return true;
                }
                if (!engine_.updateSchedule(target, value, days, startMin, durationMin)) return err = "no such schedule, or bad values", false;
                return true;
            }
            bool ok = false;
            if (op == "remove") ok = engine_.removeSchedule(target);
            else if (op == "skip") ok = engine_.skipNext(target);
            else if (op == "run") ok = engine_.runNow(target);
            else if (op == "enable") {
                std::string on;
                in >> on;
                ok = engine_.setScheduleEnabled(target, parseBool(on, true));
            } else {
                return err = "schedule add|update|remove|enable|skip|run", false;
            }
            if (!ok) return err = "no such schedule", false;
            return true;
        }
        err = "unknown verb (start|update|cancel|keep|schedule)";
        return false;
    }

private:
    // ---- the catalogue ----

    std::optional<int> boolKey(const char *dom, const char *key, bool fallback) const {
        return d_.store.getBool(dom, key, fallback) ? 1 : 0;
    }
    void setBool(const char *dom, const char *key, int v, const char *on = "true", const char *off = "false") {
        std::string err;
        if (!d_.store.set(dom, key, v ? on : off, &err))
            std::fprintf(stderr, "settingsd: timers: %s %s: %s\n", dom, key, err.c_str());
    }
    int powerInt(const char *key, int fallback) const { return d_.store.getInt("power", key, fallback); }
    void setPower(std::vector<std::pair<std::string, std::string>> kv) {
        std::string err;
        if (!d_.store.setMany("power", kv, &err)) std::fprintf(stderr, "settingsd: timers: power.conf: %s\n", err.c_str());
    }

    void addBool(std::string key, std::string name, std::string category, std::string icon, std::string description,
                 const char *dom, const char *confKey, bool fallback, const char *on = "true", const char *off = "false") {
        TimerSetting s{std::move(key), std::move(name), std::move(category), std::move(icon), std::move(description), kOnOff, {}, {}, {}, {}};
        s.get = [this, dom, confKey, fallback] { return boolKey(dom, confKey, fallback); };
        s.set = [this, dom, confKey, on, off](int v) { setBool(dom, confKey, v, on, off); };
        engine_.addSetting(std::move(s));
    }

    void addTimeout(std::string key, std::string name, std::string icon, std::string description, const char *confKey, int fallback) {
        TimerSetting s{std::move(key), std::move(name), "Power", std::move(icon), std::move(description), kTimeouts, {}, {}, {}, {}};
        s.get = [this, confKey, fallback]() -> std::optional<int> { return powerInt(confKey, fallback); };
        s.set = [this, confKey](int v) { setPower({{confKey, std::to_string(v)}}); };
        engine_.addSetting(std::move(s));
    }

    void buildCatalog() {
        {
            TimerSetting s{"darkMode", "Dark mode", "Appearance", "dark_mode", "System-wide dark or light color scheme",
                           {{1, "Dark"}, {0, "Light"}}, {}, {}, {}, {}};
            s.get = [this]() -> std::optional<int> {
                if (!d_.wm || d_.wm->dark() < 0) return std::nullopt;
                return d_.wm->dark();
            };
            s.set = [this](int v) {
                if (d_.wm) d_.wm->setDark(v != 0);
            };
            engine_.addSetting(std::move(s));
        }
        {
            // "Off for this photo edit."
            TimerSetting s{"adaptiveBrightness", "Adaptive brightness", "Display", "brightness_auto",
                           "Eases the screen with what's on it: dims bright windows, lifts dark scenes", kOnOff, {}, {}, {}, {}};
            s.get = [this]() -> std::optional<int> { return std::atof(d_.store.get("adaptive", "enabled", "0").c_str()) != 0 ? 1 : 0; };
            s.set = [this](int v) {
                const std::string val = v ? "1" : "0";
                if (!d_.wm || !d_.wm->setAdaptivePref("enabled", val)) setBool("adaptive", "enabled", v, "1", "0");
            };
            engine_.addSetting(std::move(s));
        }
        addBool("autocorrect", "Autocorrect", "Keyboard & input", "spellcheck", "Fix obvious typos as you finish a word",
                "input", "MYSHELL_AUTOCORRECT_ENABLED", true, "1", "0");
        addBool("audioFocus", "Audio focus", "Sound", "headphones", "A player that starts pauses the others",
                "playermgr", "audioFocusEnabled", true);
        addBool("doNotDisturb", "Do not disturb", "Notifications", "do_not_disturb_on",
                "No pop-ups or sounds, except urgent notifications", "telemetry", "Notifications/doNotDisturb", false);
        addBool("notificationBanners", "Notification pop-ups", "Notifications", "notifications",
                "A card at the top of the screen for each new notification", "telemetry", "Notifications/banners", true);
        addBool("notificationSounds", "Notification sounds", "Notifications", "notification_sound",
                "Play a sound when a notification arrives", "telemetry", "Sounds/notifications", true);

        // Composite: every idle step off at once ("presenting, watching, a
        // long download"), and all four exact timeouts back afterwards, each
        // only if it still holds what Stay awake gave it. One power.conf
        // write either way. Off with nothing to restore gives kIdleDefaults.
        {
            TimerSetting s{"stayAwake", "Stay awake", "Power", "coffee", "Never dim, lock, blank or suspend while idle",
                           kOnOff, {}, {}, {}, {}};
            s.get = [this]() -> std::optional<int> {
                const IdleSteps c = steps();
                return c.dim == 0 && c.lock == 0 && c.dpms == 0 && c.suspend == 0 ? 1 : 0;
            };
            s.set = [this](int v) { setSteps(v ? kAwake : kIdleDefaults); };
            s.snapshot = [this] {
                const IdleSteps c = steps();
                TimerRestore r;
                r.isMap = true;
                r.parts = {{"dim", c.dim}, {"lock", c.lock}, {"dpms", c.dpms}, {"suspend", c.suspend}};
                return r;
            };
            s.restore = [this](const TimerRestore &r, int timed) {
                const IdleSteps given = timed ? kAwake : kIdleDefaults, now = steps();
                auto back = [&](int cur, int gave, const char *k, int fallback) {
                    if (cur != gave) return cur;  // changed by hand meanwhile: that wins
                    const auto it = r.parts.find(k);
                    return it != r.parts.end() ? it->second : fallback;
                };
                setSteps({back(now.dim, given.dim, "dim", kIdleDefaults.dim), back(now.lock, given.lock, "lock", kIdleDefaults.lock),
                          back(now.dpms, given.dpms, "dpms", kIdleDefaults.dpms),
                          back(now.suspend, given.suspend, "suspend", kIdleDefaults.suspend)});
            };
            engine_.addSetting(std::move(s));
        }
        addTimeout("dimTimeout", "Screen dim", "brightness_low", "Idle time before the screen dims", "MYSHELL_DIM_TIMEOUT", kIdleDefaults.dim);
        addTimeout("lockTimeout", "Lock screen", "lock", "Idle time before the session locks", "MYSHELL_LOCK_TIMEOUT", kIdleDefaults.lock);
        addTimeout("dpmsTimeout", "Screens off", "monitor", "Idle time before the displays power off", "MYSHELL_DPMS_TIMEOUT", kIdleDefaults.dpms);
        addTimeout("suspendTimeout", "Automatic suspend", "bedtime", "Idle time before the machine sleeps", "MYSHELL_SUSPEND_TIMEOUT",
                   kIdleDefaults.suspend);
        addTimeout("kbdDimTimeout", "Keyboard backlight off", "keyboard", "Idle time before the keyboard light turns off",
                   "MYSHELL_KBD_DIM_TIMEOUT", 20);
    }

    IdleSteps steps() const {
        return {powerInt("MYSHELL_DIM_TIMEOUT", kIdleDefaults.dim), powerInt("MYSHELL_LOCK_TIMEOUT", kIdleDefaults.lock),
                powerInt("MYSHELL_DPMS_TIMEOUT", kIdleDefaults.dpms), powerInt("MYSHELL_SUSPEND_TIMEOUT", kIdleDefaults.suspend)};
    }
    void setSteps(const IdleSteps &s) {
        setPower({{"MYSHELL_DIM_TIMEOUT", std::to_string(s.dim)},
                  {"MYSHELL_LOCK_TIMEOUT", std::to_string(s.lock)},
                  {"MYSHELL_DPMS_TIMEOUT", std::to_string(s.dpms)},
                  {"MYSHELL_SUSPEND_TIMEOUT", std::to_string(s.suspend)}});
    }

    // Stay awake ending while a timer on one of its steps runs ("Suspend
    // after: 30 min" started during it): that timer's previous value is the
    // Never Stay awake gave the step. It takes Stay awake's snapshot of the
    // step instead, so once both end the step is where it was before either.
    static void handOver(const TimerEngine::Timer &ending, std::vector<TimerEngine::Timer> &others) {
        if (ending.key != "stayAwake" || !ending.restore.isMap) return;
        const IdleSteps gave = ending.value ? kAwake : kIdleDefaults;
        const struct {
            const char *snap, *key;
            int gave;
        } parts[] = {{"dim", "dimTimeout", gave.dim}, {"lock", "lockTimeout", gave.lock},
                     {"dpms", "dpmsTimeout", gave.dpms}, {"suspend", "suspendTimeout", gave.suspend}};
        for (auto &other : others)
            for (const auto &p : parts) {
                const auto it = ending.restore.parts.find(p.snap);
                if (other.key == p.key && !other.restore.isMap && other.restore.value == p.gave && it != ending.restore.parts.end())
                    other.restore.value = it->second;
            }
    }

    // ---- upkeep ----

    std::string values() const {
        std::string sig;
        for (const auto &s : engine_.settings()) {
            const auto v = s.get();
            sig += s.key + "=" + (v ? std::to_string(*v) : "?") + ";";
        }
        return sig;
    }

    // A timeable setting may have changed (from anywhere): the catalogue's
    // current values go out.
    std::map<std::string, std::optional<int>> valueMap() const {
        std::map<std::string, std::optional<int>> m;
        for (const TimerSetting &s : engine_.settings()) m[s.key] = s.get ? s.get() : std::nullopt;
        return m;
    }

    void valuesMaybeChanged() {
        // A change by hand wins: a setting that held its timer's value and now holds
        // another (both known; not through "unknown", which is an owner restarting)
        // ends the timer and keeps the new value. Then the timer is neither shown as
        // running over a value it doesn't have nor put back over the choice later.
        // Stay awake's parts judge themselves at its end (a step changed under it).
        const auto now = valueMap();
        for (const auto &[key, v] : now) {
            const auto it = lastMap_.find(key);
            if (it == lastMap_.end() || !it->second || !v || *it->second == *v) continue;
            const TimerEngine::Timer *t = engine_.timerForKey(key);
            if (!t || t->restore.isMap || *it->second != t->value || *v == t->value) continue;
            std::fprintf(stderr, "settingsd: %s changed by hand while its timer ran: the timer ends, the change stays\n", key.c_str());
            engine_.keep(key);
        }
        lastMap_ = now;
        const std::string v = values();
        if (v == lastValues_) return;
        lastValues_ = v;
        changed();
    }

    void arm() {
        d_.loop.cancel(check_);
        check_ = 0;
        const int64_t ms = engine_.nextWakeInMs();
        if (ms < 0) return;
        check_ = d_.loop.timer(ms, [this] {
            check_ = 0;
            engine_.tick();
            arm();
        });
    }

    TimerEngine engine_;
    std::string lastValues_;
    std::map<std::string, std::optional<int>> lastMap_;
    bool darkKnown_ = false;
    uint64_t check_ = 0, wake_ = 0;
};

}  // namespace

std::unique_ptr<Service> makeTimers(Daemon &d) { return std::make_unique<Timers>(d); }

}  // namespace settingsd
