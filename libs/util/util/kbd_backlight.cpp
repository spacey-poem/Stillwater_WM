#include "util/kbd_backlight.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <vector>

namespace stillwater::util {
namespace {

bool readIntFile(const std::string &path, int &out) {
    std::ifstream in(path);
    int v = -1;
    if (!(in >> v)) return false;
    out = v;
    return true;
}

std::vector<std::string> sortedEntries(const std::string &root) {
    std::vector<std::string> names;
    if (root.empty()) return names;
    DIR *d = ::opendir(root.c_str());
    if (!d) return names;
    while (dirent *e = ::readdir(d)) {
        if (e->d_name[0] != '.') names.emplace_back(e->d_name);
    }
    ::closedir(d);
    std::sort(names.begin(), names.end());
    return names;
}

std::string baseName(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool isExternalLedDir(const std::string &dir) {
    std::error_code ec;
    const std::string resolved = std::filesystem::canonical(dir, ec).string();
    const std::string &p = resolved.empty() ? dir : resolved;
    if (p.find("/uhid/") != std::string::npos || p.find("/bluetooth/") != std::string::npos) return true;
    for (size_t pos = p.find("/usb"); pos != std::string::npos; pos = p.find("/usb", pos + 4)) {
        if (pos + 4 < p.size() && std::isdigit(static_cast<unsigned char>(p[pos + 4]))) return true;
    }
    return false;
}

bool tryRazerDevice(const std::string &dir, KbdBacklightDevice &out) {
    int cur = -1;
    if (!readIntFile(dir + "/matrix_brightness", cur) || cur < 0) return false;
    out.id = baseName(dir);
    out.sysfsDir = dir;
    out.percent = std::clamp(int(std::lround(cur * 100.0 / 255.0)), 0, 100);
    out.external = true;
    out.label = "External keyboard";
    return true;
}

bool tryLedsDevice(const std::string &dir, KbdBacklightDevice &out) {
    int cur = -1, maxV = 0;
    if (!readIntFile(dir + "/brightness", cur) || !readIntFile(dir + "/max_brightness", maxV) || cur < 0 || maxV <= 0)
        return false;
    out.id = baseName(dir);
    out.sysfsDir = dir;
    out.percent = std::clamp(int(std::lround(cur * 100.0 / maxV)), 0, 100);
    out.external = isExternalLedDir(dir);
    out.label = out.external ? "External keyboard" : "Built-in keyboard";
    return true;
}

bool isKbdLedName(std::string name) {
    for (char &c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
    return name.find("kbd_backlight") != std::string::npos ||
           name.find("kbd-backlight") != std::string::npos ||
           name.find("keyboard_backlight") != std::string::npos ||
           name.find("keyboard-backlight") != std::string::npos;
}

}  // namespace

std::vector<KbdBacklightDevice> listKbdBacklightDevices(
    const std::string &ledsRoot,
    const std::string &razerRoot,
    const char *overrideDir) {
    std::vector<KbdBacklightDevice> out;
    if (overrideDir && *overrideDir) {
        KbdBacklightDevice dev;
        if (tryRazerDevice(overrideDir, dev) || tryLedsDevice(overrideDir, dev)) out.push_back(std::move(dev));
        return out;
    }

    for (const std::string &name : sortedEntries(razerRoot)) {
        KbdBacklightDevice dev;
        if (tryRazerDevice(razerRoot + "/" + name, dev)) out.push_back(std::move(dev));
    }

    const auto ledNames = sortedEntries(ledsRoot);
    for (const std::string &name : ledNames) {
        if (name == "chromeos::kbd_backlight") {
            KbdBacklightDevice dev;
            if (tryLedsDevice(ledsRoot + "/" + name, dev)) out.push_back(std::move(dev));
            break;
        }
    }
    for (const std::string &name : ledNames) {
        if (name == "chromeos::kbd_backlight" || !isKbdLedName(name)) continue;
        KbdBacklightDevice dev;
        if (tryLedsDevice(ledsRoot + "/" + name, dev)) out.push_back(std::move(dev));
    }
    return out;
}

KbdBacklightSysfs readKbdBacklightSysfs(
    const std::string &ledsRoot,
    const std::string &razerRoot,
    const char *overrideDir) {
    const auto devs = listKbdBacklightDevices(ledsRoot, razerRoot, overrideDir);
    if (devs.empty()) return {};
    return {true, devs.front().percent, devs.front().sysfsDir};
}

int kbdBacklightPercent(const std::string &deviceId) {
    const auto devs = listKbdBacklightDevices(
        "/sys/class/leds",
        "/sys/bus/hid/drivers/razerkbd",
        std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
    if (devs.empty()) return -1;
    if (deviceId.empty()) return devs.front().percent;
    for (const auto &d : devs) {
        if (d.id == deviceId || d.sysfsDir == deviceId) return d.percent;
    }
    return -1;
}

int kbdBacklightPercentForRole(bool external) {
    const auto devs = listKbdBacklightDevices(
        "/sys/class/leds",
        "/sys/bus/hid/drivers/razerkbd",
        std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
    for (const auto &d : devs) {
        if (d.external == external) return d.percent;
    }
    return -1;
}

std::string kbdBacklightDeviceIdForRole(bool external) {
    const auto devs = listKbdBacklightDevices(
        "/sys/class/leds",
        "/sys/bus/hid/drivers/razerkbd",
        std::getenv("MYSHELL_KBD_BACKLIGHT_DIR"));
    for (const auto &d : devs) {
        if (d.external == external) return d.id;
    }
    return {};
}

}  // namespace stillwater::util
