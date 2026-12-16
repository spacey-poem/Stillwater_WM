#include "power_prefs.hpp"
#include "util/kbd_backlight.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace settings {

namespace {

namespace fs = std::filesystem;

std::string trim(std::string s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string homeDir() {
    const char *h = std::getenv("HOME");
    return h ? h : "";
}

std::string configRoot() {
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return xdg;
    const std::string h = homeDir();
    return h.empty() ? std::string() : h + "/.config";
}

bool writeAtomic(const std::string &path, const std::string &body) {
    if (path.empty()) return false;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    if (ec) return false;
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << body;
        out.flush();
        if (!out) {
            std::error_code rmEc;
            fs::remove(tmp, rmEc);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code rmEc;
        fs::remove(tmp, rmEc);
        return false;
    }
    return true;
}

std::string stripQuotes(std::string v) {
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') || (v.front() == '\'' && v.back() == '\'')))
        return v.substr(1, v.size() - 2);
    return v;
}

int parseInt(const std::string &v, int fallback, int lo, int hi) {
    if (v.empty()) return fallback;
    char *end = nullptr;
    const long n = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str() || *end != '\0') return fallback;
    return int(std::clamp<long>(n, lo, hi));
}

bool parseBool(std::string v) {
    for (char &c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    return v == "1" || v == "true" || v == "yes";
}

}  // namespace

std::string powerConfPath() {
    if (const char *env = std::getenv("MYSHELL_POWER_CONF"); env && *env) return env;
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/myshell/power.conf";
}

PowerIdleConfig readPowerConf(const std::string &path) {
    PowerIdleConfig cfg;
    const std::string target = path.empty() ? powerConfPath() : path;
    std::ifstream in(target);
    if (!in) return cfg;
    std::string line;
    while (std::getline(in, line)) {
        const std::string s = trim(line);
        if (s.empty() || s[0] == '#') continue;
        const size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(s.substr(0, eq));
        const std::string val = stripQuotes(trim(s.substr(eq + 1)));
        if (key == "MYSHELL_KBD_DIM_TIMEOUT") cfg.kbdDimTimeout = parseInt(val, cfg.kbdDimTimeout, 0, 86400);
        else if (key == "MYSHELL_DIM_TIMEOUT") cfg.dimTimeout = parseInt(val, cfg.dimTimeout, 0, 86400);
        else if (key == "MYSHELL_DIM_BRIGHTNESS") cfg.dimBrightness = parseInt(val, cfg.dimBrightness, 1, 100);
        else if (key == "MYSHELL_LOCK_TIMEOUT") cfg.lockTimeout = parseInt(val, cfg.lockTimeout, 0, 86400);
        else if (key == "MYSHELL_DPMS_TIMEOUT") cfg.dpmsTimeout = parseInt(val, cfg.dpmsTimeout, 0, 86400);
        else if (key == "MYSHELL_SUSPEND_TIMEOUT") cfg.suspendTimeout = parseInt(val, cfg.suspendTimeout, 0, 86400);
        else if (key == "MYSHELL_EXT_KBD_SCREEN_OFF") cfg.extKbdScreenOff = parseBool(val);
    }
    return cfg;
}

bool writePowerConf(const PowerIdleConfig &cfg, const std::string &path) {
    const std::string target = path.empty() ? powerConfPath() : path;
    std::ostringstream out;
    out << "# MyShell idle timeouts (sourced by myshell-autostart.sh; 0 = disabled)\n"
        << "MYSHELL_KBD_DIM_TIMEOUT=" << std::clamp(cfg.kbdDimTimeout, 0, 86400) << '\n'
        << "MYSHELL_DIM_TIMEOUT=" << std::clamp(cfg.dimTimeout, 0, 86400) << '\n'
        << "MYSHELL_DIM_BRIGHTNESS=" << std::clamp(cfg.dimBrightness, 1, 100) << '\n'
        << "MYSHELL_LOCK_TIMEOUT=" << std::clamp(cfg.lockTimeout, 0, 86400) << '\n'
        << "MYSHELL_DPMS_TIMEOUT=" << std::clamp(cfg.dpmsTimeout, 0, 86400) << '\n'
        << "MYSHELL_SUSPEND_TIMEOUT=" << std::clamp(cfg.suspendTimeout, 0, 86400) << '\n'
        << "MYSHELL_EXT_KBD_SCREEN_OFF=" << (cfg.extKbdScreenOff ? 1 : 0) << '\n';
    return writeAtomic(target, out.str());
}

std::string transferHoldPath() {
    const std::string root = configRoot();
    return root.empty() ? std::string() : root + "/MyShell/TelemetryService.conf";
}

bool readTransferHoldEnabled(const std::string &path) {
    const std::string target = path.empty() ? transferHoldPath() : path;
    std::ifstream in(target);
    if (!in) return true;  // default on
    std::string line, section;
    while (std::getline(in, line)) {
        const std::string s = trim(line);
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        if (s.front() == '[' && s.back() == ']') {
            section = trim(s.substr(1, s.size() - 2));
            continue;
        }
        if (section != "transferHold") continue;
        const size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        if (trim(s.substr(0, eq)) == "enabled") {
            std::string val = trim(s.substr(eq + 1));
            for (char &c : val) c = char(std::tolower(static_cast<unsigned char>(c)));
            return val != "false" && val != "0" && val != "no";
        }
    }
    return true;
}

bool writeTransferHoldEnabled(bool enabled, const std::string &path) {
    const std::string target = path.empty() ? transferHoldPath() : path;
    if (target.empty()) return false;
    std::vector<std::string> lines;
    {
        std::ifstream in(target);
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
    }
    std::vector<std::string> out;
    std::string section;
    bool inSection = false, foundSection = false, wroteKey = false;
    const std::string kv = std::string("enabled=") + (enabled ? "true" : "false");
    for (const std::string &line : lines) {
        const std::string s = trim(line);
        if (!s.empty() && s.front() == '[' && s.back() == ']') {
            if (inSection && !wroteKey) {
                out.push_back(kv);
                wroteKey = true;
            }
            section = trim(s.substr(1, s.size() - 2));
            inSection = section == "transferHold";
            if (inSection) foundSection = true;
            out.push_back(line);
            continue;
        }
        if (inSection && !s.empty() && s[0] != '#' && s[0] != ';') {
            const size_t eq = s.find('=');
            if (eq != std::string::npos && trim(s.substr(0, eq)) == "enabled") {
                if (!wroteKey) {
                    out.push_back(kv);
                    wroteKey = true;
                }
                continue;
            }
        }
        out.push_back(line);
    }
    if (!foundSection) {
        if (!out.empty() && !out.back().empty()) out.emplace_back();
        out.emplace_back("[transferHold]");
        out.push_back(kv);
    } else if (!wroteKey) {
        out.push_back(kv);
    }
    std::ostringstream body;
    for (const std::string &l : out) body << l << '\n';
    return writeAtomic(target, body.str());
}

KbdBacklightState readKbdBacklight() {
    const auto r = stillwater::util::readKbdBacklightSysfs(
        "/sys/class/leds",
        "/sys/bus/hid/drivers/razerkbd",
        std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
    return {r.available, r.percent, r.sysfsDir};
}

KbdBacklightState readKbdBacklight(const std::string &ledsRoot, const std::string &razerRoot) {
    const auto r = stillwater::util::readKbdBacklightSysfs(ledsRoot, razerRoot, nullptr);
    return {r.available, r.percent, r.sysfsDir};
}

std::vector<stillwater::util::KbdBacklightDevice> readKbdBacklights() {
    return stillwater::util::listKbdBacklightDevices(
        "/sys/class/leds",
        "/sys/bus/hid/drivers/razerkbd",
        std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
}

std::vector<stillwater::util::KbdBacklightDevice> readKbdBacklights(const std::string &ledsRoot, const std::string &razerRoot) {
    return stillwater::util::listKbdBacklightDevices(ledsRoot, razerRoot, nullptr);
}

bool setKbdBacklightPercent(int percent, const std::string &deviceId) {
    const std::string arg = std::to_string(std::clamp(percent, 0, 100)) + "%";
    const pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) {
        // Double-fork so the child never leaves a zombie in settings' event loop.
        const pid_t grand = ::fork();
        if (grand == 0) {
            if (!deviceId.empty()) {
                execlp("kbd-backlight", "kbd-backlight", "--device", deviceId.c_str(), "set", arg.c_str(), static_cast<char *>(nullptr));
            } else {
                execlp("kbd-backlight", "kbd-backlight", "set", arg.c_str(), static_cast<char *>(nullptr));
            }
            _exit(127);
        }
        _exit(grand < 0 ? 1 : 0);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string formatDuration(int seconds) {
    if (seconds <= 0) return "Never";
    if (seconds < 60) return std::to_string(seconds) + " s";
    if (seconds % 3600 == 0) return std::to_string(seconds / 3600) + " h";
    if (seconds % 60 == 0) return std::to_string(seconds / 60) + " min";
    return std::to_string(seconds / 60) + "m " + std::to_string(seconds % 60) + "s";
}

std::string idleConflictWarning(const PowerIdleConfig &cfg) {
    if (cfg.lockTimeout > 0) {
        if (cfg.dpmsTimeout > 0 && cfg.dpmsTimeout <= cfg.lockTimeout)
            return "Displays will turn off before or at the same time as lock.";
        if (cfg.suspendTimeout > 0 && cfg.suspendTimeout <= cfg.lockTimeout)
            return "System will suspend before or at the same time as lock.";
    }
    if (cfg.dpmsTimeout > 0 && cfg.suspendTimeout > 0 && cfg.suspendTimeout <= cfg.dpmsTimeout)
        return "System will suspend before or at the same time displays turn off.";
    return {};
}


}  // namespace settings
