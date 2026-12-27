// Every monitor's brightness (display/monitor_brightness.hpp): the built-in
// panel's backlight and the external monitors' DDC/CI, one percent each.
//
//   socket   GET_BRIGHTNESS [refresh]            -> EVENT:BRIGHTNESS <json>
//            SET_MONITOR_BRIGHTNESS <name> <pct>    (no reply; the Settings slider, live)
//            EVENT:BRIGHTNESS is broadcast when a probe or a read changes what is shown.
//   keys     the brightness keys and the bar's wheel step the main monitor
//            (where the OSD is), whichever kind it is; a main monitor with no
//            DDC/CI falls back to the panel, as before.
//   msg      msg plugin brightness [refresh | set <name> <pct>]
//
// The panel goes through adaptive brightness while it adapts (the boost
// kept on top), else through screen-backlight, at most every 40 ms while a
// slider is dragged (the last value always lands).

#include "interface.hpp"

#include "display/monitor_brightness.hpp"
#include "util/kbd_backlight.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace {

uint64_t monoMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return uint64_t(t.tv_sec) * 1000 + uint64_t(t.tv_nsec) / 1000000;
}

constexpr uint32_t kPanelWriteMs = 40;
constexpr uint64_t kPanelSettleMs = 600;  // the script's state file lags a spawn by this much at most

long readLong(const std::string &path) {
    std::ifstream f(path);
    long v = -1;
    return f >> v ? v : -1L;
}

std::string backlightDir() {
    if (const char *d = std::getenv("MYSHELL_BACKLIGHT_DIR"); d && *d) return d;
    std::vector<std::string> names;
    if (DIR *d = ::opendir("/sys/class/backlight")) {
        while (struct dirent *e = ::readdir(d))
            if (e->d_name[0] != '.') names.emplace_back(e->d_name);
        ::closedir(d);
    }
    if (names.empty()) return {};
    std::sort(names.begin(), names.end());
    return "/sys/class/backlight/" + names.front();
}

// screen-backlight's remembered (normal) level, raw.
long rememberedRaw() {
    if (const char *o = std::getenv("MYSHELL_BACKLIGHT_STATE_OVERRIDE"); o && *o) return readLong(o);
    const char *home = std::getenv("HOME");
    return home && *home ? readLong(std::string(home) + "/.config/myshell/screen_brightness_last") : -1;
}

}  // namespace

bool Interface::panelConnector(const std::string &name) const {
    if (const char *forced = std::getenv("MYSHELL_BRIGHTNESS_INTERNAL"); forced && *forced) return name == forced;  // tests
    return name.rfind("eDP", 0) == 0 || name.rfind("LVDS", 0) == 0 || name.rfind("DSI", 0) == 0;
}

int Interface::panelPercent() const {
    if (panelTarget_ >= 0 && monoMs() < panelTargetAt_ + kPanelSettleMs) return panelTarget_;
    if (ab_) {
        if (const int p = ab_->normalPercent(); p >= 0) return p;
    }
    const std::string dir = backlightDir();
    if (dir.empty()) return -1;
    const long max = readLong(dir + "/max_brightness");
    if (max <= 0) return -1;
    long raw = rememberedRaw();
    if (raw <= 0) raw = readLong(dir + "/brightness");
    if (raw < 0) return -1;
    return std::clamp(int(std::lround(100.0 * double(raw) / double(max))), 0, 100);
}

bool Interface::setPanelPercent(int pct) {
    panelTarget_ = pct;
    panelTargetAt_ = monoMs();
    if (ab_ && ab_->setScreen(pct)) return true;
    if (panelTimer_) return true;  // the timer writes the latest
    host.spawn("screen-backlight set " + std::to_string(pct) + "%");
    panelWritten_ = pct;
    panelTimer_ = host.timerStart(kPanelWriteMs, false);
    return true;
}

bool Interface::brightnessTimer(ms_handle t) {
    if (!t) return false;
    if (t == panelTimer_) {
        panelTimer_ = 0;
        if (panelTarget_ >= 0 && panelTarget_ != panelWritten_) {
            host.spawn("screen-backlight set " + std::to_string(panelTarget_) + "%");
            panelWritten_ = panelTarget_;
            panelTimer_ = host.timerStart(kPanelWriteMs, false);
        }
        return true;
    }
    if (t == kbdTimer_) {
        kbdTimer_ = 0;
        if (kbdTarget_ >= 0 && kbdTarget_ != kbdWritten_) {
            const std::string cmd = kbdDevId_.empty()
                ? "kbd-backlight set " + std::to_string(kbdTarget_) + "%"
                : "kbd-backlight --device '" + kbdDevId_ + "' set " + std::to_string(kbdTarget_) + "%";
            host.spawn(cmd);
            kbdWritten_ = kbdTarget_;
            kbdTimer_ = host.timerStart(kPanelWriteMs, false);
        }
        return true;
    }
    return false;
}

void Interface::brightnessStart() {
    MonitorBrightness::Env env;
    env.isInternal = [this](const std::string &n) { return panelConnector(n); };
    env.internalPercent = [this] { return panelPercent(); };
    env.setInternal = [this](int pct) { return setPanelPercent(pct); };
    brightness_ = std::make_unique<MonitorBrightness>(std::move(env));
    if (brightness_->fd() >= 0) brightnessWatch_ = host.fdWatch(brightness_->fd());
    brightnessOutputs();
}

void Interface::brightnessStop() {
    host.fdUnwatch(brightnessWatch_);
    brightnessWatch_ = 0;
    if (panelTimer_) host.timerCancel(panelTimer_);
    panelTimer_ = 0;
    if (kbdTimer_) host.timerCancel(kbdTimer_);
    kbdTimer_ = 0;
    brightness_.reset();  // joins its thread: its code goes with this version
}

void Interface::brightnessOutputs() {
    if (!brightness_) return;
    std::vector<std::string> names;
    for (auto &o : world.outputs) names.push_back(o.name);  // the main one first
    brightness_->setOutputs(names);
}

bool Interface::brightnessFdReady(ms_handle watch) {
    if (!watch || watch != brightnessWatch_) return false;
    if (brightness_ && brightness_->drain()) {
        broadcast("EVENT:BRIGHTNESS " + brightness_->json());
        if (ext_) ext_->systemChanged({"brightness"});
        if (skiaControl_) skiaBarSync();
    }
    return true;
}

std::string Interface::brightnessJson() const {
    return brightness_ ? brightness_->json() : std::string(R"({"type":"brightness","monitors":[]})");
}

bool Interface::setMonitorBrightness(const std::string &name, int pct) { return brightness_ && brightness_->set(name, pct); }

// The main monitor, when the brightness keys reach it by DDC/CI: its name, else "".
std::string Interface::keyBrightnessMonitor() const {
    if (!brightness_ || world.outputs.empty()) return {};
    const std::string &main = world.outputs.front().name;
    if (panelConnector(main) || brightness_->percent(main) < 0) return {};
    return main;
}

int Interface::controlBrightness(std::string &name) const {
    if (brightness_ && !world.outputs.empty()) {
        const std::string &main = world.outputs.front().name;
        if (const int p = brightness_->percent(main); p >= 0) {
            name = panelConnector(main) ? "Built-in display" : main;
            return p;
        }
        for (const auto &o : world.outputs) {
            if (!panelConnector(o.name)) continue;
            if (const int p = brightness_->percent(o.name); p >= 0) {
                name = "Built-in display";
                return p;
            }
        }
    }
    const int p = panelPercent();
    if (p >= 0) name = "Built-in display";
    return p;
}

void Interface::setControlBrightness(int pct) {
    pct = std::clamp(pct, 1, 100);
    if (brightness_ && !world.outputs.empty()) {
        const std::string &main = world.outputs.front().name;
        if (brightness_->percent(main) >= 0) {
            setMonitorBrightness(main, pct);
            return;
        }
        for (const auto &o : world.outputs) {
            if (panelConnector(o.name) && brightness_->percent(o.name) >= 0) {
                setMonitorBrightness(o.name, pct);
                return;
            }
        }
    }
    if (panelPercent() >= 0) setPanelPercent(pct);
}

int Interface::controlKbdBacklight(std::string &name) const {
    const auto devs = stillwater::util::listKbdBacklightDevices(
        "/sys/class/leds", "/sys/bus/hid/drivers/razerkbd", std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
    if (devs.empty()) return -1;
    name = devs.front().label;
    if (kbdTarget_ >= 0 && monoMs() < kbdTargetAt_ + kPanelSettleMs) return kbdTarget_;
    return devs.front().percent;
}

void Interface::setControlKbdBacklight(int pct) {
    const auto devs = stillwater::util::listKbdBacklightDevices(
        "/sys/class/leds", "/sys/bus/hid/drivers/razerkbd", std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
    if (devs.empty()) return;
    kbdDevId_ = devs.front().id;
    if (pct < 0) pct = kbdLastOn_ > 0 ? kbdLastOn_ : 100;
    pct = std::clamp(pct, 0, 100);
    if (pct > 0) kbdLastOn_ = pct;
    kbdTarget_ = pct;
    kbdTargetAt_ = monoMs();
    if (kbdTimer_) return;
    const std::string cmd = kbdDevId_.empty()
        ? "kbd-backlight set " + std::to_string(pct) + "%"
        : "kbd-backlight --device '" + kbdDevId_ + "' set " + std::to_string(pct) + "%";
    host.spawn(cmd);
    kbdWritten_ = pct;
    kbdTimer_ = host.timerStart(kPanelWriteMs, false);
}

std::string Interface::brightnessMsg(std::string_view arg) {
    if (!brightness_) return "no brightness manager";
    std::istringstream in{std::string(arg)};
    std::string verb;
    in >> verb;
    if (verb == "refresh") {
        brightness_->refresh();
    } else if (verb == "set") {
        std::string name;
        int pct = -1;
        if (!(in >> name >> pct)) return "usage: brightness set <output> <percent>";
        if (!brightness_->set(name, pct)) return name + ": can't be set\n" + brightness_->describe();
    } else if (verb == "json") {
        return brightness_->json();
    } else if (!verb.empty()) {
        return "brightness [refresh | set <output> <percent> | json]";
    }
    const std::string key = keyBrightnessMonitor();
    return brightness_->describe() + "keys: " + (key.empty() ? std::string("the panel") : key) + "\n";
}

}  // namespace stillwater::iface
