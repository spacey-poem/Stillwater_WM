// Keyboard backlight sysfs discovery and percentage reading, shared by the
// interface plugin (media keys, OSD) and Settings (Power page).
#pragma once

#include <string>
#include <vector>

namespace stillwater::util {

struct KbdBacklightSysfs {
    bool available = false;
    int percent = 0;  // 0..100
    std::string sysfsDir;
};

struct KbdBacklightDevice {
    std::string id;     // sysfs dir basename (passed to kbd-backlight --device)
    std::string label;  // generic label ("Built-in keyboard" or "External keyboard")
    std::string sysfsDir;
    int percent = 0;    // 0..100
    bool external = false;
};

// Discovery order:
//   1. `overrideDir` if non-empty (MYSHELL_KBD_BACKLIGHT_DIR)
//   2. `razerRoot`: first sorted entry with `matrix_brightness` (0..255)
//   3. `ledsRoot`: `chromeos::kbd_backlight`, else first sorted `*kbd*backlight*`
KbdBacklightSysfs readKbdBacklightSysfs(
    const std::string &ledsRoot = "/sys/class/leds",
    const std::string &razerRoot = "/sys/bus/hid/drivers/razerkbd",
    const char *overrideDir = nullptr);

// Enumerates all connected keyboard backlight devices in the same discovery order.
std::vector<KbdBacklightDevice> listKbdBacklightDevices(
    const std::string &ledsRoot = "/sys/class/leds",
    const std::string &razerRoot = "/sys/bus/hid/drivers/razerkbd",
    const char *overrideDir = nullptr);

// Current level in 0..100, or -1 if unavailable (honors MYSHELL_KBD_BACKLIGHT_DIR).
int kbdBacklightPercent(const std::string &deviceId = {});
int kbdBacklightPercentForRole(bool external);
std::string kbdBacklightDeviceIdForRole(bool external);

}  // namespace stillwater::util
