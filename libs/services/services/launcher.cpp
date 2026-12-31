#include "services/launcher.hpp"

#include "util/qsettings_ini.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc::launcher {

namespace {

constexpr int kQuickSlots = 9;  // AppManager::kQuickSlots

bool exists(const std::string &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0;
}
bool isSocket(const std::string &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
}
std::string env(const char *name) {
    const char *v = std::getenv(name);
    return v ? v : "";
}

// The Plasma platform theme, which applies kdeglobals' colours to Qt apps and
// repaints them on a change (AppManager::launchEnvironment).
bool hasKdePlatformTheme() {
    static const bool has = [] {
        for (const char *dir : {"/usr/lib64/qt6/plugins", "/usr/lib/qt6/plugins", "/usr/lib/x86_64-linux-gnu/qt6/plugins",
                                "/usr/lib/aarch64-linux-gnu/qt6/plugins"})
            if (exists(std::string(dir) + "/platformthemes/KDEPlasmaPlatformTheme6.so")) return true;
        return false;
    }();
    return has;
}

// `env -u GTK_THEME NAME=value ...`: what an app gets on top of the core's environment.
std::string envPrefix() {
    std::string e = "env -u GTK_THEME GSK_RENDERER=gl";
    if (hasKdePlatformTheme()) e += " QT_QPA_PLATFORMTHEME=kde";
    if (env("SSH_AUTH_SOCK").empty()) {
        // myshell-autostart.sh starts the SSH agent (gcr's, or gnome-keyring's) after the core and
        // exports it only to its own children (telemetry-service among them).
        const std::string rt = env("XDG_RUNTIME_DIR");
        for (const char *sub : {"/gcr/ssh", "/keyring/ssh"})
            if (!rt.empty() && isSocket(rt + sub)) {
                e += " SSH_AUTH_SOCK=" + shellQuote(rt + sub);
                break;
            }
    }
    return e;
}

bool userManager() {
    static const bool has = !findExecutable("systemd-run").empty() && !env("XDG_RUNTIME_DIR").empty() &&
                            exists(env("XDG_RUNTIME_DIR") + "/systemd/private");
    return has;
}

// The scope's name: after the program (past an `env NAME=value ...` and the go-between in front, without quotes), then a number.
std::string unitPrefix(const std::string &commandLine) {
    std::string line = commandLine, first;
    for (int skipped = 0; skipped < 4; ++skipped) {
        const size_t at = line.find_first_not_of(" \t");
        line = at == std::string::npos ? "" : line.substr(at);
        if (line.rfind("env ", 0) == 0) {
            std::istringstream in(line.substr(4));
            std::string w, rest;
            while (in >> w) {
                if (w.find('=') != std::string::npos && w[0] != '=' && w[0] != '"' && w[0] != '\'') continue;
                std::getline(in, rest);
                line = w + rest;
                break;
            }
        }
        const bool quoted = !line.empty() && (line[0] == '"' || line[0] == '\'');
        const size_t end = quoted ? line.find(line[0], 1) : line.find(' ');
        first = quoted ? line.substr(1, end == std::string::npos ? end : end - 1) : line.substr(0, end);
        first = first.substr(first.rfind('/') == std::string::npos ? 0 : first.rfind('/') + 1);
        if (first != "stillwater-between" || end == std::string::npos) break;
        line = line.substr(end + 1);
    }
    std::string name;
    for (char c : first) name += (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.') ? c : '_';
    if (name.empty()) name = "app";
    if (name.size() > 64) name.resize(64);
    return "app-myshell-" + name + "-";
}
std::string unitName(const std::string &commandLine) {
    static std::mt19937 rng{std::random_device{}()};
    std::ostringstream hex;
    hex << std::hex << rng();
    return unitPrefix(commandLine) + hex.str() + ".scope";
}

// AppManager::startScoped: `/bin/sh -c <commandLine>`, scoped when there's a user manager.
std::string scoped(const std::string &commandLine, std::string *scope, const std::string &token = "") {
    const std::string sh = "/bin/sh -c " + shellQuote(commandLine);
    // The launch's activation token: its first window may take focus with it (xdg-activation),
    // and the window's activation tells the plugin which launch it is.
    const std::string env = envPrefix() + (token.empty() ? "" : " XDG_ACTIVATION_TOKEN=" + shellQuote(token) + " DESKTOP_STARTUP_ID=" + shellQuote(token));
    if (scope) scope->clear();
    if (!userManager()) return "exec " + env + " " + sh;
    const std::string unit = unitName(commandLine);
    if (scope) *scope = unit;
    return "exec " + env + " systemd-run --user --scope --quiet --collect --slice=app.slice --unit=" + unit +
           " -- /bin/sh -c " + shellQuote("echo 200 > /proc/self/oom_score_adj 2>/dev/null; exec \"$0\" \"$@\"") + " " + sh;
}

std::string confPath() { return qs::shellConfPath(); }

std::vector<std::string> readList(const std::string &section, const std::string &key) {
    const auto raw = qs::rawValue(confPath(), section, key);
    return raw ? qs::parseList(*raw) : std::vector<std::string>{};
}

// Dock/pinPlacements back (the inverse of qs::encodeStringMap), shared with services/apps.cpp's reader.
std::map<std::string, std::string> readPlacements() {
    std::map<std::string, std::string> out;
    const auto raw = qs::rawValue(confPath(), "Dock", "pinPlacements");
    if (!raw || raw->rfind("@Variant(", 0) != 0 || raw->back() != ')') return out;
    // Undo the INI escapes into bytes.
    const std::string v = raw->substr(9, raw->size() - 10);
    std::string b;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] != '\\' || i + 1 >= v.size()) {
            b += v[i];
            continue;
        }
        const char c = v[++i];
        if (c == 'x') {
            int n = 0;
            while (i + 1 < v.size() && std::isxdigit(static_cast<unsigned char>(v[i + 1])))
                n = n * 16 + (std::isdigit(static_cast<unsigned char>(v[i + 1])) ? v[i + 1] - '0' : std::tolower(v[i + 1]) - 'a' + 10), ++i;
            b += char(n & 0xff);
        } else if (c == '0') b += '\0';
        else if (c == 'n') b += '\n';
        else if (c == 't') b += '\t';
        else if (c == 'b') b += '\b';
        else if (c == 'r') b += '\r';
        else if (c == 'a') b += '\a';
        else if (c == 'f') b += '\f';
        else if (c == 'v') b += '\v';
        else b += c;
    }
    size_t at = 0;
    auto u32 = [&](uint32_t &x) {
        if (at + 4 > b.size()) return false;
        x = (uint32_t(uint8_t(b[at])) << 24) | (uint32_t(uint8_t(b[at + 1])) << 16) | (uint32_t(uint8_t(b[at + 2])) << 8) | uint8_t(b[at + 3]);
        at += 4;
        return true;
    };
    auto str = [&](std::string &s) {
        uint32_t len = 0;
        if (!u32(len) || len == 0xffffffffu || at + len > b.size() || len % 2) return false;
        s.clear();
        for (uint32_t i = 0; i < len; i += 2) {
            const unsigned ch = (unsigned(uint8_t(b[at + i])) << 8) | uint8_t(b[at + i + 1]);
            if (ch < 0x80) s += char(ch);
            else if (ch < 0x800) s += char(0xC0 | ch >> 6), s += char(0x80 | (ch & 0x3F));
            else s += char(0xE0 | ch >> 12), s += char(0x80 | ((ch >> 6) & 0x3F)), s += char(0x80 | (ch & 0x3F));
        }
        at += len;
        return true;
    };
    uint32_t type = 0, count = 0;
    if (!u32(type) || type != 8 || !u32(count) || count > 4096) return out;
    for (uint32_t i = 0; i < count; ++i) {
        std::string k, val;
        uint32_t t = 0;
        if (!str(k) || !u32(t) || t != 10 || !str(val)) break;
        out[k] = val;
    }
    return out;
}

// The strings of a JSON array of strings ("[\"a\",\"b\"]" once unescaped).
std::vector<std::string> jsonStrings(const std::string &t) {
    std::vector<std::string> out;
    const size_t a = t.find('['), b = t.rfind(']');
    if (a == std::string::npos || b == std::string::npos || b < a) return out;
    const std::string in = t.substr(a + 1, b - a - 1);
    for (size_t i = 0; (i = in.find('"', i)) != std::string::npos;) {
        const size_t j = in.find('"', i + 1);
        if (j == std::string::npos) break;
        out.push_back(in.substr(i + 1, j - i - 1));
        i = j + 1;
    }
    return out;
}

}  // namespace

std::string shellQuote(const std::string &s) {
    std::string o = "'";
    for (char c : s) {
        if (c == '\'') o += "'\\''";
        else o += c;
    }
    return o + "'";
}

std::string findExecutable(const std::string &name) {
    if (name.empty()) return "";
    if (name.find('/') != std::string::npos) return access(name.c_str(), X_OK) == 0 ? name : "";
    std::istringstream path(env("PATH"));
    std::string dir;
    while (std::getline(path, dir, ':')) {
        if (dir.empty()) continue;
        const std::string p = dir + "/" + name;
        struct stat st{};
        if (stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(p.c_str(), X_OK) == 0) return p;
    }
    return "";
}

std::string inTerminal(const std::string &command) {
    for (const char *term : {"ptyxis", "kitty", "foot", "alacritty", "gnome-terminal", "xterm"}) {
        const std::string t = findExecutable(term);
        if (t.empty()) continue;
        const std::string name = term;
        if (name == "ptyxis") return t + " --standalone -- " + command;
        if (name == "gnome-terminal") return t + " -- " + command;
        return t + " -e " + command;
    }
    return command;
}

std::string appCommand(const std::string &command, std::string *scope, const std::string &token) { return scoped(command, scope, token); }

bool isScopeOf(const std::string &scope, const std::string &exec) { return scope.rfind(unitPrefix(exec), 0) == 0; }

std::string programCommand(const std::string &program, const std::vector<std::string> &args, std::string *scope) {
    std::string line = shellQuote(program);
    for (const std::string &a : args) line += " " + shellQuote(a);
    return scoped(line, scope);
}

std::string appScopeOf(uint32_t pid) {
    if (!pid) return "";
    std::ifstream f("/proc/" + std::to_string(pid) + "/cgroup");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("0::", 0) != 0) continue;
        const std::string base = line.substr(line.rfind('/') == std::string::npos ? 3 : line.rfind('/') + 1);
        const bool safe = base.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.@\\-:") == std::string::npos;
        if (safe && base.rfind("app-", 0) == 0 && base.size() > 6 && base.compare(base.size() - 6, 6, ".scope") == 0) return base;
    }
    return "";
}

bool recordLaunch(const std::string &desktopId) {
    if (desktopId.empty()) return false;
    const auto raw = qs::rawValue(confPath(), "AppLaunchCounts", desktopId);
    const int count = raw ? std::atoi(raw->c_str()) : 0;
    return qs::setRaw(confPath(), "AppLaunchCounts", desktopId, std::to_string(count + 1));
}

bool isPinned(const std::string &desktopId) {
    const auto pins = readList("Dock", "pinnedApps");
    return std::find(pins.begin(), pins.end(), desktopId) != pins.end();
}

bool setPinned(const std::string &desktopId, bool pinned) {
    if (desktopId.empty()) return false;
    auto pins = readList("Dock", "pinnedApps");
    pins.erase(std::remove(pins.begin(), pins.end(), std::string()), pins.end());
    const bool has = std::find(pins.begin(), pins.end(), desktopId) != pins.end();
    if (has == pinned) return false;
    if (pinned) pins.push_back(desktopId);
    else pins.erase(std::remove(pins.begin(), pins.end(), desktopId), pins.end());
    return qs::setRaw(confPath(), "Dock", "pinnedApps", qs::escapeList(pins));
}

std::string pinPlacement(const std::string &desktopId) {
    const auto m = readPlacements();
    auto it = m.find(desktopId);
    return it == m.end() ? "" : it->second;
}

bool setPinPlacement(const std::string &desktopId, const std::string &placement) {
    if (desktopId.empty()) return false;
    auto m = readPlacements();
    const std::string want = placement == "new" || placement == "offscreen" ? placement : "";
    auto it = m.find(desktopId);
    if ((it == m.end() ? std::string() : it->second) == want) return false;
    if (want.empty()) m.erase(desktopId);
    else m[desktopId] = want;
    return qs::setRaw(confPath(), "Dock", "pinPlacements", qs::encodeStringMap(m));
}

bool addQuickPin(const std::string &desktopId) {
    if (desktopId.empty()) return false;
    auto pins = readList("Launcher", "quickPins");
    if (std::find(pins.begin(), pins.end(), desktopId) != pins.end()) return false;
    std::erase(pins, std::string());  // after the others: a gap an unpinned one left isn't its place
    if (int(pins.size()) >= kQuickSlots) return false;
    pins.push_back(desktopId);
    pins.resize(size_t(kQuickSlots));
    return qs::setRaw(confPath(), "Launcher", "quickPins", qs::escapeList(pins));
}

bool removeQuickPin(const std::string &desktopId) {
    if (desktopId.empty()) return false;
    auto pins = readList("Launcher", "quickPins");
    auto slot = std::find(pins.begin(), pins.end(), desktopId);
    if (slot == pins.end()) return false;
    *slot = "";
    while (int(pins.size()) < kQuickSlots) pins.emplace_back();
    return qs::setRaw(confPath(), "Launcher", "quickPins", qs::escapeList(pins));
}

std::vector<std::string> barActions() {
    // TopBar.qml's default until it is set.
    std::vector<std::string> pins{"settings", "clipboard"};
    if (const auto raw = qs::rawValue(confPath(), "TopBar", "quickPins")) {
        std::string t;
        for (char c : *raw)
            if (c != '\\') t += c;
        pins = jsonStrings(t);
    }
    return pins;
}

namespace {
bool writeBarActions(const std::vector<std::string> &pins) {
    std::string json = "[";
    for (size_t i = 0; i < pins.size(); ++i) json += (i ? ",\"" : "\"") + pins[i] + "\"";
    json += "]";
    return qs::setRaw(confPath(), "TopBar", "quickPins", qs::escapeString(json));
}
}  // namespace

std::string currentAction(const std::string &stored) {
    // Built-in shortcuts that moved into plugin packages: their old pins keep working.
    static const std::pair<const char *, const char *> kMoved[] = {
        {"scratchpad", "ext:dev.stillwater.scratchpad/scratchpad"},
    };
    for (const auto &[old, now] : kMoved)
        if (stored == old) return now;
    return stored;
}

bool sameAction(const std::string &stored, const std::string &action) {
    return stored == action || currentAction(stored) == action;
}

bool toggleBarAction(const std::string &action) {
    if (action.empty()) return false;
    auto pins = barActions();
    auto it = std::find(pins.begin(), pins.end(), action);
    if (it != pins.end()) pins.erase(it);
    else pins.push_back(action);
    return writeBarActions(pins);
}

bool barActionPinned(const std::string &action) {
    const auto pins = barActions();
    return std::any_of(pins.begin(), pins.end(), [&](const std::string &p) { return sameAction(p, action); });
}

bool setBarAction(const std::string &action, bool pinned) {
    if (action.empty()) return false;
    auto pins = barActions();
    const bool was = std::any_of(pins.begin(), pins.end(), [&](const std::string &p) { return sameAction(p, action); });
    if (was == pinned) return false;
    if (pinned) pins.push_back(action);
    else pins.erase(std::remove_if(pins.begin(), pins.end(), [&](const std::string &p) { return sameAction(p, action); }), pins.end());
    return writeBarActions(pins);
}

const std::vector<StatusItem> &statusItems() {
    static const std::vector<StatusItem> all{
        {"audio", "Sound", "volume_up", "Muted, or playing through something other than the built-in speakers", "always"},
        {"wifi", "Network", "wifi", "Connecting, or something is wrong", "always"},
        {"bluetooth", "Bluetooth", "bluetooth", "A device is connected", "needed"},
        {"battery", "Battery", "battery_full", "Plugged in, or below 20%", "always"},
        {"tailscale", "Tailscale", "tailscale", "It is on", "needed"},
        {"display", "Display", "brightness_medium", "Warm light is on", "hidden"},
    };
    return all;
}

std::string statusIconMode(const std::string &id) {
    const auto raw = qs::rawValue(confPath(), "TopBar", "statusIcon_" + id);
    if (raw && (*raw == "always" || *raw == "needed" || *raw == "hidden")) return *raw;
    for (const StatusItem &i : statusItems())
        if (id == i.id) return i.shipped;
    return "always";
}

bool setStatusIconMode(const std::string &id, const std::string &mode) {
    if (mode != "always" && mode != "needed" && mode != "hidden") return false;
    return qs::setRaw(confPath(), "TopBar", "statusIcon_" + id, mode);
}

const std::vector<BarShortcut> &builtinShortcuts() {
    static const std::vector<BarShortcut> all{
        {"settings", "settings", "Settings", true},
        {"clipboard", "content_paste", "Clipboard", false},
        {"screenshot", "screenshot_region", "Screenshot", true},
        {"notifications", "notifications", "Notifications", false},
        {"overview", "grid_view", "Overview", false},
        {"widgets", "folder", "App widgets", false},
        {"keyboard", "keyboard", "Keyboard", true},
        {"rotation", "screen_rotation", "Rotation", true},
        {"accounts", "switch_account", "Accounts", false},
        {"power", "power_settings_new", "Power", false},
    };
    return all;
}

bool setShowWidgets(bool on) {
    return qs::setRaw(confPath(), "DesktopDisplay", "showWidgets", on ? "true" : "false");
}

}  // namespace stillwater::svc::launcher
