// The command palette's "Settings" group as a native provider (MyShell repo
// system/settingsmodule.cpp): plain settings changes from the keyboard (`stng dark off`), each
// setting a row with its values as children; a setting a running settings timer holds asks
// first (keep the timer, or end it and set the value).
//
// Where each one is read and set:
//
//   darkMode                      the plugin's colour scheme (services/color_scheme.hpp)
//   adaptiveBrightness            the plugin's adaptive brightness
//   doNotDisturb, notificationBanners, bannerTimeout, maxBanners, keepUrgentBanners
//                                 the plugin's notify store (TelemetryService.conf [Notifications])
//   notificationSounds, eventSounds, volumeFeedback
//                                 TelemetryService.conf [Sounds] (the plugin's notify store and
//                                 myshell-settingsd's sound service read it; the shell's
//                                 SoundManager only plays the alarm on the core)
//   autocorrect                   input.conf (telemetry-service's InputManager watches it)
//   audioFocus                    PlayerManager.conf (followed under myshell-settingsd)
//   dim/lock/dpms/suspend/kbdDimTimeout   power.conf (the idle daemon is restarted on it)
//   powerMode                     power-profiles-daemon (the ui service, else powerprofilesctl)
//
// Files are written through myshell-settingsd (SET; directly when it isn't running), as its
// settings timers write the same keys.
//
// The look (blur, edge glow, motion, warmth, invert, paper grain, cursor size, wallpaper colours)
// is the plugin's too: written to TelemetryService.conf (and app_theme.json, the Settings app's
// first source) and applied here at once; the plugin follows that file anyway
// (protocols/settings.cpp, appearanceApply), and telemetry-service's AppearanceManager re-reads
// it on an outside edit (MyShell repo). Medical vocabulary installs a dictionary: its installer
// runs here (as the Settings app runs it), a notification says when it's done.
//
// Rows are rebuilt when the palette opens and when the timers change.
#include "util/config.hpp"
#include "interface.hpp"
#include "util/machine_config.hpp"
#include "util/account.hpp"

#include "services/notify_store.hpp"
#include "services/palette_native.hpp"
#include "services/ui_service.hpp"
#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace stillwater::iface {

namespace {

constexpr const char *kPid = "plugin.settings", *kGroup = "Settings";

using Options = std::vector<std::pair<int, std::string>>;
const Options kOnOff = {{1, "On"}, {0, "Off"}};
const Options kIdleTimeouts = {{0, "Never"},     {30, "30 sec"},  {60, "1 min"},   {120, "2 min"}, {300, "5 min"},
                               {600, "10 min"},  {900, "15 min"}, {1800, "30 min"}, {3600, "1 hour"}};

// settingspages.h's titles, for the pages the settings live on.
const std::map<std::string, std::string> kPageNames = {
    {"appearance", "Appearance › Theme"}, {"cursor", "Appearance › Cursor"}, {"windows", "Appearance › Windows"},       {"display", "System › Display"},
    {"backlight", "System › Display › Brightness"}, {"power", "System › Power"}, {"sound", "System › Sound"}, {"notifications", "System › Notifications"},
    {"input", "Keyboard & input"},
};

// The Settings row each one lives on ("page/Row title"): Open in Settings lands on it.
const std::map<std::string, std::string> kRowLinks = {
    {"darkMode", "appearance"},
    {"cursorSize", "cursor/Cursor size"},
    {"matchWallpaper", "appearance/Match wallpaper"},
    {"blurWindows", "windows/Behind windows"},
    {"blurPopouts", "windows/Behind popouts"},
    {"blurDock", "windows/Dock and desktop"},
    {"warmth", "display/Warmth"},
    {"invertColors", "display/Invert colors"},
    {"paperGrain", "display/Paper grain"},
    {"powerMode", "power/Power mode"},
    {"dimTimeout", "power/Dim the screen after"},
    {"lockTimeout", "power/Lock after"},
    {"dpmsTimeout", "power/Turn screens off after"},
    {"suspendTimeout", "power/Suspend after"},
    {"kbdDimTimeout", "power/Turn off after"},
    {"eventSounds", "sound/Event sounds"},
    {"volumeFeedback", "sound/Volume feedback"},
    {"audioFocus", "sound/Audio focus"},
    {"notificationSounds", "sound/Notification sounds"},
    {"doNotDisturb", "notifications/Do not disturb"},
    {"notificationBanners", "notifications/Pop-up cards"},
    {"bannerTimeout", "notifications/Display time"},
    {"maxBanners", "notifications/Cards at once"},
    {"keepUrgentBanners", "notifications/Keep urgent cards"},
    {"autocorrect", "input/Autocorrect"},
    {"medicalVocabulary", "input/Medical terms"},
};

const char *kPowerModes[] = {"power-saver", "balanced", "performance"};

std::string configHome() { return stillwater::account::configHome(); }

std::string dataHome() { return stillwater::account::dataHome(); }

// The settings daemon's domains (tools/settingsd/store.cpp) and their files.
std::string domainPath(const std::string &domain) {
    if (domain == "telemetry") return qs::shellConfPath();
    if (domain == "power") {
        const char *p = std::getenv("MYSHELL_POWER_CONF");
        return p && *p ? std::string(p) : configHome() + "/myshell/power.conf";
    }
    if (domain == "input" || domain == "adaptive") {  // machine settings (phase 6)
        const std::string file = domain == "input" ? "input.conf" : "adaptive_brightness.conf";
        const std::string m = stillwater::machinePath(file);
        return m.empty() ? configHome() + "/myshell/" + file : m;
    }
    if (domain == "playermgr") return configHome() + "/MyShell/PlayerManager.conf";
    return {};
}
bool domainIni(const std::string &domain) { return domain == "telemetry" || domain == "playermgr"; }

// "Section/key" (a bare key: [General]).
std::pair<std::string, std::string> iniSplit(const std::string &key) {
    const size_t slash = key.find('/');
    return slash == std::string::npos ? std::make_pair(std::string("General"), key) : std::make_pair(key.substr(0, slash), key.substr(slash + 1));
}

std::optional<std::string> envValue(const std::string &path, const std::string &key) {
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos || line[a] == '#') continue;
        if (line.compare(a, 7, "export ") == 0) a += 7;
        const size_t eq = line.find('=', a);
        if (eq == std::string::npos || line.substr(a, eq - a) != key) continue;
        std::string v = line.substr(eq + 1);
        while (!v.empty() && (v.back() == ' ' || v.back() == '\r')) v.pop_back();
        if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0]) v = v.substr(1, v.size() - 2);
        return v;
    }
    return std::nullopt;
}

// KEY=VALUE edited in place (or appended), written atomically.
bool envSet(const std::string &pathIn, const std::string &key, const std::string &value) {
    const std::string path = stillwater::writeTarget(pathIn);
    std::vector<std::string> lines;
    bool done = false;
    {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) {
            size_t a = line.find_first_not_of(" \t");
            if (!done && a != std::string::npos && line[a] != '#') {
                if (line.compare(a, 7, "export ") == 0) a += 7;
                const size_t eq = line.find('=', a);
                if (eq != std::string::npos && line.substr(a, eq - a) == key) {
                    line = line.substr(0, eq + 1) + value;
                    done = true;
                }
            }
            lines.push_back(line);
        }
    }
    if (!done) lines.push_back(key + "=" + value);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp);
        if (!out) return false;
        for (const std::string &l : lines) out << l << '\n';
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

bool boolOf(const std::optional<std::string> &v, bool fallback) {
    if (!v) return fallback;
    std::string s = *v;
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return fallback;
}

int intOf(const std::optional<std::string> &v, int fallback) {
    if (!v || v->empty()) return fallback;
    char *end = nullptr;
    const long n = std::strtol(v->c_str(), &end, 10);
    return end && end != v->c_str() ? int(n) : fallback;
}

std::string formatEnd(int64_t endMs) {
    const time_t end = time_t(endMs / 1000), now = std::time(nullptr);
    struct tm e{}, t{};
    localtime_r(&end, &e);
    localtime_r(&now, &t);
    char buf[32];
    if (e.tm_year == t.tm_year && e.tm_yday == t.tm_yday) {
        std::strftime(buf, sizeof buf, "%H:%M", &e);
        return buf;
    }
    const time_t tomorrow = now + 24 * 3600;
    struct tm m{};
    localtime_r(&tomorrow, &m);
    if (e.tm_year == m.tm_year && e.tm_yday == m.tm_yday) {
        std::strftime(buf, sizeof buf, "%H:%M", &e);
        return std::string("tomorrow ") + buf;
    }
    std::strftime(buf, sizeof buf, "%a %H:%M", &e);
    return buf;
}

}  // namespace

std::optional<std::string> Interface::paletteSettingRead(const std::string &domain, const std::string &key) const {
    const std::string path = domainPath(domain);
    if (path.empty()) return std::nullopt;
    if (domainIni(domain)) {
        const auto [section, k] = iniSplit(key);
        return qs::rawValue(path, section, k);
    }
    return envValue(path, key);
}

void Interface::paletteSettingWrite(const std::string &domain, const std::string &key, const std::string &value) {
    if (timers_ && timers_->set(domain, key, value, "Setting")) return;
    // No daemon (the wlroots session runs none): the file itself.
    const std::string path = domainPath(domain);
    if (path.empty()) return;
    if (domainIni(domain)) {
        const auto [section, k] = iniSplit(key);
        qs::setRaw(path, section, k, value);
    } else {
        envSet(path, key, value);
    }
}

// app_theme.json, the Settings app's first source for the appearance keys: one key set.
void Interface::paletteThemeJsonSet(const std::string &key, json::Value v) {
    const std::string path = stillwater::iface::accountConfigPath("app_theme.json");
    std::string text;
    if (std::ifstream in(path, std::ios::binary); in) {
        std::ostringstream ss;
        ss << in.rdbuf();
        text = ss.str();
    }
    json::Value doc = json::parse(text);
    if (!doc.isObject()) return;  // the shell writes it first; nothing to keep in step with yet
    bool found = false;
    for (auto &[k, val] : doc.o)
        if (k == key) val = v, found = true;
    if (!found) doc.o.emplace_back(key, std::move(v));
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        if (!out) return;
        out << json::dump(doc);
    }
    std::rename(tmp.c_str(), path.c_str());
}

// The shell's Settings provider, when one runs and has pushed its group: its setter, its
// managers. "" when there is none.
std::string Interface::paletteSettingsShellPid() const {
    if (!shellPresent()) return {};
    for (const NativePalette &n : paletteNatives_)
        if (n.group == kGroup) return n.shellPid;
    return {};
}

void Interface::paletteSettingsInit() {
    if (!paletteSettings_.empty()) return;
    auto add = [this](std::string key, std::string name, std::string page, std::string icon, Options options, std::map<int, std::string> aliases,
                      std::function<std::optional<int>()> get, std::function<void(int)> set, std::vector<std::string> timerKeys = {},
                      bool viaShell = false) {
        PaletteSetting s;
        s.key = std::move(key), s.name = std::move(name), s.page = std::move(page), s.icon = std::move(icon);
        s.options = std::move(options), s.aliases = std::move(aliases), s.get = std::move(get), s.set = std::move(set);
        s.timerKeys = std::move(timerKeys), s.viaShell = viaShell;
        paletteSettings_.push_back(std::move(s));
    };
    auto teleBool = [this](const char *key, bool fallback) {
        return [this, key, fallback]() -> std::optional<int> { return boolOf(paletteSettingRead("telemetry", key), fallback) ? 1 : 0; };
    };
    auto teleBoolSet = [this](const char *key) {
        return [this, key](int v) { paletteSettingWrite("telemetry", key, v ? "true" : "false"); };
    };

    // Appearance
    add("darkMode", "Dark mode", "appearance", "dark_mode", kOnOff, {{1, "Dark theme"}, {0, "Light theme"}},
        [this]() -> std::optional<int> {
            if (!scheme_) return std::nullopt;
            return scheme_->dark() ? 1 : 0;
        },
        [this](int v) { setDark(v != 0); }, {"darkMode"});
    add("cursorSize", "Cursor size", "cursor", "arrow_selector_tool", {{24, "24 px"}, {32, "32 px"}, {48, "48 px"}, {64, "64 px"}},
        {{24, "Default"}, {48, "Large"}}, [this]() -> std::optional<int> { return intOf(paletteSettingRead("telemetry", "Theme/lastCursorSize"), 24); },
        [this](int v) {
            // AppearanceManager::setCursorSize: gsettings for the apps, the file, the env for new ones.
            paletteSettingWrite("telemetry", "Theme/lastCursorSize", std::to_string(v));
            setenv("XCURSOR_SIZE", std::to_string(v).c_str(), 1);
            spawnUser("exec gsettings set org.gnome.desktop.interface cursor-size " + std::to_string(v));
        });
    add("matchWallpaper", "Match wallpaper colors", "appearance", "wallpaper", kOnOff, {{1, "Accent from wallpaper"}, {0, "Chosen accent color"}},
        teleBool("Theme/seedFromWallpaper", false), teleBoolSet("Theme/seedFromWallpaper"));
    // Windows
    auto blur = [&](const char *key, const char *name, bool Look::*flag, const char *iniKey, const char *jsonKey) {
        add(key, name, "windows", "blur_on", kOnOff, {}, [this, flag]() -> std::optional<int> { return (look_.*flag) ? 1 : 0; },
            [this, flag, iniKey, jsonKey](int v) {
                look_.*flag = v != 0;
                blurFlagsChanged();
                paletteSettingWrite("telemetry", iniKey, v ? "true" : "false");
                json::Value b;
                b.kind = json::Value::Bool, b.b = v != 0;
                paletteThemeJsonSet(jsonKey, b);
            });
    };
    blur("blurWindows", "Blur behind windows", &Look::blurWindows, "Blur/windows", "blurWindows");
    blur("blurPopouts", "Blur behind popouts", &Look::blurPopouts, "Blur/popouts", "blurPopouts");
    blur("blurDock", "Blur behind the dock", &Look::blurDock, "Blur/dock", "blurDock");

    // Display (warmth: a colour temperature, 6500 K neutral)
    auto colorSet = [this](std::optional<int> temperature, std::optional<bool> invert) {
        const int t = temperature ? *temperature : intOf(paletteSettingRead("telemetry", "Color/temperatureK"), 6500);
        const bool inv = invert ? *invert : boolOf(paletteSettingRead("telemetry", "Color/invert"), false);
        if (temperature) paletteSettingWrite("telemetry", "Color/temperatureK", std::to_string(t));
        if (invert) paletteSettingWrite("telemetry", "Color/invert", inv ? "true" : "false");
        setColorAdjustment(uint32_t(t), uint32_t(intOf(paletteSettingRead("telemetry", "Color/contrastPct"), 100)),
                           uint32_t(intOf(paletteSettingRead("telemetry", "Color/gammaPct"), 100)), inv);
    };
    add("warmth", "Warmth", "display", "nightlight", {{6500, "Off"}, {5500, "5500 K"}, {4500, "4500 K"}, {3500, "3500 K"}, {2500, "2500 K"}},
        {{6500, "Neutral, night light off"}, {4500, "Night light"}, {2500, "Warmest"}},
        [this]() -> std::optional<int> { return intOf(paletteSettingRead("telemetry", "Color/temperatureK"), 6500); },
        [colorSet](int v) { colorSet(v, std::nullopt); });
    add("invertColors", "Invert colors", "display", "invert_colors", kOnOff, {}, teleBool("Color/invert", false),
        [colorSet](int v) { colorSet(std::nullopt, v != 0); });
    add("adaptiveBrightness", "Adaptive brightness", "backlight", "brightness_auto", kOnOff,
        {{1, "Adapt to content"}, {0, "Fixed brightness"}},
        [this]() -> std::optional<int> {
            if (ab_) return ab_->enabledPref() ? 1 : 0;
            return std::atof(paletteSettingRead("adaptive", "enabled").value_or("0").c_str()) != 0 ? 1 : 0;
        },
        [this](int v) {
            if (ab_ && ab_->setPref("enabled", v ? "1" : "0")) {
                updateLuminanceWatch();
                broadcast("EVENT:ADAPTIVE_BRIGHTNESS " + ab_->prefsReport());
            } else if (!ab_) {
                paletteSettingWrite("adaptive", "enabled", v ? "1" : "0");
            }
        },
        {"adaptiveBrightness"});
    add("paperGrain", "Paper grain", "display", "grain", kOnOff, {}, teleBool("PaperGrain/enabled", false), teleBoolSet("PaperGrain/enabled"));

    // Power
    add("powerMode", "Power mode", "power", "bolt", {{0, "Power saver"}, {1, "Balanced"}, {2, "Performance"}},
        {{0, "Battery saver, low power"}, {2, "Turbo, fast"}},
        [this]() -> std::optional<int> {
            const std::string p = uiService_ ? uiStatus_.battery.profile : std::string();
            for (int i = 0; i < 3; ++i)
                if (p == kPowerModes[i]) return i;
            return std::nullopt;
        },
        [this](int v) {
            if (v < 0 || v > 2) return;
            if (uiService_) {
                svc::Command c{};
                c.kind = svc::Command::PowerProfile;
                c.text = kPowerModes[v];
                uiService_->send(c);
            } else {
                host.spawn(std::string("exec powerprofilesctl set ") + kPowerModes[v]);
            }
        });
    auto idle = [&](const char *key, const char *name, const char *icon, const char *conf, int fallback, bool stayAwake) {
        std::vector<std::string> timerKeys{key};
        if (stayAwake) timerKeys.push_back("stayAwake");
        add(key, name, "power", icon, kIdleTimeouts, {},
            [this, conf, fallback]() -> std::optional<int> { return intOf(paletteSettingRead("power", conf), fallback); },
            [this, conf](int v) { paletteSettingWrite("power", conf, std::to_string(v)); }, timerKeys);
    };
    // The fallbacks: the daemon's kIdleDefaults (tools/settingsd/svc/timers.cpp).
    idle("dimTimeout", "Screen dim", "brightness_low", "MYSHELL_DIM_TIMEOUT", 120, true);
    idle("lockTimeout", "Lock screen", "lock", "MYSHELL_LOCK_TIMEOUT", 300, true);
    idle("dpmsTimeout", "Screens off", "monitor", "MYSHELL_DPMS_TIMEOUT", 600, true);
    idle("suspendTimeout", "Automatic suspend", "bedtime", "MYSHELL_SUSPEND_TIMEOUT", 1800, true);
    idle("kbdDimTimeout", "Keyboard backlight off", "keyboard", "MYSHELL_KBD_DIM_TIMEOUT", 20, false);

    // Sound
    add("eventSounds", "Event sounds", "sound", "music_note", kOnOff, {}, teleBool("Sounds/enabled", true), teleBoolSet("Sounds/enabled"));
    add("volumeFeedback", "Volume change sound", "sound", "volume_up", kOnOff, {}, teleBool("Sounds/volumeFeedback", true),
        teleBoolSet("Sounds/volumeFeedback"));
    add("audioFocus", "Audio focus", "sound", "headphones", kOnOff, {},
        [this]() -> std::optional<int> { return boolOf(paletteSettingRead("playermgr", "audioFocusEnabled"), true) ? 1 : 0; },
        [this](int v) { paletteSettingWrite("playermgr", "audioFocusEnabled", v ? "true" : "false"); }, {"audioFocus"});

    // Notifications: the plugin's store when it runs (it owns them), else the file.
    auto note = [this](bool svc::NotifySettings::*field, const char *key, bool fallback) {
        return [this, field, key, fallback]() -> std::optional<int> {
            if (notifyStore_) return notifyStore_->settings().*field ? 1 : 0;
            return boolOf(paletteSettingRead("telemetry", std::string("Notifications/") + key), fallback) ? 1 : 0;
        };
    };
    add("doNotDisturb", "Do not disturb", "notifications", "do_not_disturb_on", kOnOff, {{1, "DND, quiet"}},
        note(&svc::NotifySettings::dnd, "doNotDisturb", false),
        [this](int v) {
            if (notifyStore_) notifyStore_->setDnd(v != 0);
            else paletteSettingWrite("telemetry", "Notifications/doNotDisturb", v ? "true" : "false");
        },
        {"doNotDisturb"});
    add("notificationBanners", "Notification pop-ups", "notifications", "notifications", kOnOff, {},
        note(&svc::NotifySettings::banners, "banners", true),
        [this](int v) {
            if (notifyStore_) notifyStore_->setBanners(v != 0);
            else paletteSettingWrite("telemetry", "Notifications/banners", v ? "true" : "false");
        },
        {"notificationBanners"});
    add("notificationSounds", "Notification sounds", "notifications", "notification_sound", kOnOff, {}, teleBool("Sounds/notifications", true),
        teleBoolSet("Sounds/notifications"), {"notificationSounds"});
    add("bannerTimeout", "Pop-up display time", "notifications", "timer", {{3, "3 s"}, {5, "5 s"}, {8, "8 s"}, {10, "10 s"}, {15, "15 s"}, {30, "30 s"}}, {},
        [this]() -> std::optional<int> {
            if (notifyStore_) return notifyStore_->settings().bannerTimeout;
            return intOf(paletteSettingRead("telemetry", "Notifications/bannerTimeout"), 5);
        },
        [this](int v) {
            if (notifyStore_) notifyStore_->setBannerTimeout(v);
            else paletteSettingWrite("telemetry", "Notifications/bannerTimeout", std::to_string(v));
        });
    add("maxBanners", "Pop-ups at once", "notifications", "stacks", {{1, "1"}, {2, "2"}, {3, "3"}, {4, "4"}, {5, "5"}, {6, "6"}},
        {{1, "One card at a time"}},
        [this]() -> std::optional<int> {
            if (notifyStore_) return notifyStore_->settings().maxBanners;
            return intOf(paletteSettingRead("telemetry", "Notifications/maxBanners"), 4);
        },
        [this](int v) {
            if (notifyStore_) notifyStore_->setMaxBanners(v);
            else paletteSettingWrite("telemetry", "Notifications/maxBanners", std::to_string(v));
        });
    add("keepUrgentBanners", "Keep urgent pop-ups", "notifications", "priority_high", kOnOff, {{1, "Stay until dismissed"}},
        note(&svc::NotifySettings::keepUrgent, "keepUrgent", true),
        [this](int v) {
            if (notifyStore_) notifyStore_->setKeepUrgent(v != 0);
            else paletteSettingWrite("telemetry", "Notifications/keepUrgent", v ? "true" : "false");
        });

    // Keyboard & input
    add("autocorrect", "Autocorrect", "input", "spellcheck", kOnOff, {},
        [this]() -> std::optional<int> { return boolOf(paletteSettingRead("input", "MYSHELL_AUTOCORRECT_ENABLED"), true) ? 1 : 0; },
        [this](int v) { paletteSettingWrite("input", "MYSHELL_AUTOCORRECT_ENABLED", v ? "1" : "0"); }, {"autocorrect"});
    add("medicalVocabulary", "Medical vocabulary", "input", "medical_services", kOnOff, {},
        []() -> std::optional<int> {
            struct stat st{};
            return ::stat((dataHome() + "/MyShell/autocorrect/dicts/en_med_glut.dic").c_str(), &st) == 0 ? 1 : 0;
        },
        // The installer the Settings app runs (tools/settings/ime_store.cpp setMedical): it
        // downloads the dictionary (minutes), so it runs on its own and says when it's done.
        [this](int v) {
            const char *d = std::getenv("MYSHELL_AUTOCORRECT_DATA");
            const std::string script = std::string(d && *d ? d : "/usr/local/share/myshell-autocorrect") + "/install-medical-dict.sh";
            const std::string say = "notify-send -a Autocorrect -i accessories-dictionary ";
            if (::access(script.c_str(), X_OK) != 0) {
                host.spawn(say + "'Medical vocabulary' 'The installer isn'\\''t installed: run build.sh.'");
                return;
            }
            host.spawn("'" + script + "'" + (v ? "" : " --remove") + " >/dev/null 2>&1 && " + say + "'Medical vocabulary " + (v ? "added" : "removed") +
                       "' || " + say + "'Medical vocabulary' 'The installer failed (no connection?)'");
        });
}

std::string Interface::paletteSettingLabel(const PaletteSetting &s, int value) const {
    for (const auto &[v, label] : s.options)
        if (v == value) return label;
    // Set to something off the list (a Settings slider).
    if (s.options == kIdleTimeouts) return value % 60 == 0 ? std::to_string(value / 60) + " min" : std::to_string(value) + " sec";
    if (s.key == "warmth") return std::to_string(value) + " K";
    if (s.key == "cursorSize") return std::to_string(value) + " px";
    if (s.key == "bannerTimeout") return std::to_string(value) + " s";
    if (s.key == "powerMode") return "Unavailable";
    return std::to_string(value);
}

// The running timers that hold this setting (the daemon's), first one first.
std::vector<const settingsd::TimerRun *> Interface::paletteSettingTimers(const PaletteSetting &s) const {
    std::vector<const settingsd::TimerRun *> out;
    if (!timers_) return out;
    for (const std::string &k : s.timerKeys)
        if (const settingsd::TimerRun *t = timers_->timers().timerFor(k)) out.push_back(t);
    return out;
}

svc::NativeRows Interface::paletteSettingsRows() {
    paletteSettingsInit();
    svc::NativeRows r;
    const bool shell = !paletteSettingsShellPid().empty();
    for (const PaletteSetting &s : paletteSettings_) {
        if (!s.set && !shell) continue;  // only the shell can (none left)
        const int current = s.get ? s.get().value_or(-1) : -1;
        const auto timers = paletteSettingTimers(s);
        const auto page = kPageNames.find(s.page);
        std::string timerText;
        if (!timers.empty()) {
            const settingsd::TimerRun &t = *timers.front();
            timerText = t.name + " timer: " + t.valueLabel + " until " + formatEnd(t.endMs) + ", then " + t.restoreLabel;
        }
        r.items.push_back({s.key, s.name, (page != kPageNames.end() ? page->second : s.page) + " · " + paletteSettingLabel(s, current) + (timers.empty() ? "" : " · on a timer"),
                           "symbol:" + s.icon, "setting:" + s.key});
        const auto link = kRowLinks.find(s.key);
        std::vector<svc::NativeEntry> &menu = r.ctx[s.key];
        menu.push_back({"open", "Open in Settings", "", "settings", "opensettings:" + (link != kRowLinks.end() ? link->second : s.page)});
        if (!timerText.empty()) menu.push_back({"timer", timerText, "", "timer", ""});

        // Values: a two-way setting lists the other state first, so it's preselected.
        Options options = s.options;
        if (options.size() == 2 && options[0].first == current) std::swap(options[0], options[1]);
        std::vector<svc::NativeEntry> &values = r.children[s.key];
        for (const auto &[v, label] : options) {
            const bool isCurrent = v == current;
            const std::string setval = "setval:" + s.key + ":" + std::to_string(v), id = s.key + "=" + std::to_string(v);
            std::string desc = isCurrent ? "Current" : "";
            if (const auto a = s.aliases.find(v); a != s.aliases.end()) desc += (desc.empty() ? "" : " · ") + a->second;
            values.push_back({id, label, desc, isCurrent ? "symbol:radio_button_checked" : "symbol:radio_button_unchecked", timers.empty() ? setval : "confirm:" + setval});
            if (!timers.empty())
                r.ctx[id] = {
                    {"keep", "Keep the timer, don't change it", "", "timer", "dismiss"},
                    {"override", "End the timer and set " + label, "", "timer_off", "override:" + s.key + ":" + std::to_string(v)},
                    {"timer", timerText, "", "info", ""},
                };
        }
    }
    return r;
}

void Interface::paletteSettingsActivate(const std::string &item, const std::string &action) {
    const bool override = action.rfind("override:", 0) == 0;
    if (!override && action.rfind("setval:", 0) != 0) return;
    const size_t a = action.find(':'), b = action.find(':', a + 1);
    if (b == std::string::npos) return;
    const std::string key = action.substr(a + 1, b - a - 1);
    char *end = nullptr;
    const long value = std::strtol(action.c_str() + b + 1, &end, 10);
    if (!end || *end) return;
    paletteSettingsInit();
    const auto it = std::find_if(paletteSettings_.begin(), paletteSettings_.end(), [&](const PaletteSetting &s) { return s.key == key; });
    if (it == paletteSettings_.end()) return;
    const PaletteSetting &s = *it;

    // A setting that lives in the shell's managers: its provider does it while it runs.
    if (s.viaShell) {
        if (const std::string pid = paletteSettingsShellPid(); !pid.empty()) {
            broadcast("EVENT:SHELL_OPEN palette activate " + svc::paletteEnc(pid) + ' ' + svc::paletteEnc(item) + ' ' + svc::paletteEnc(action) + " -");
            return;
        }
    }
    if (!s.set) return;
    const auto timers = paletteSettingTimers(s);
    // A plain setval with a timer running: it started after the list was shown. Leave it;
    // the next push makes the row ask.
    if (!timers.empty() && !override) return;
    // Ending the timer restores what it replaced (the daemon does it first: same connection),
    // then the new value goes on top.
    for (const settingsd::TimerRun *t : timers) timers_->timersDo("cancel " + t->id, "Timer");
    if (!s.get || s.get().value_or(-1) != int(value) || !timers.empty()) s.set(int(value));
    paletteNativeRefresh(kPid);
}

}  // namespace stillwater::iface
