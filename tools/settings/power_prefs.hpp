#pragma once

#include "util/kbd_backlight.hpp"

#include <string>
#include <vector>

namespace settings {

struct PowerIdleConfig {
    int kbdDimTimeout = 20;   // s, 0 = never (0..86400)
    int dimTimeout = 120;     // s, 0 = never (0..86400)
    int dimBrightness = 10;   // %, 1..100
    int lockTimeout = 300;    // s, 0 = never (0..86400)
    int dpmsTimeout = 330;    // s, 0 = never (0..86400)
    int suspendTimeout = 900; // s, 0 = never (0..86400)
    bool extKbdScreenOff = false; // keep external keyboard lit until screens turn off
    bool operator==(const PowerIdleConfig &) const = default;
};

struct KbdBacklightState {
    bool available = false;
    int percent = 0;          // 0..100
    std::string sysfsDir;
};


std::string powerConfPath();
PowerIdleConfig readPowerConf(const std::string &path = {});
bool writePowerConf(const PowerIdleConfig &cfg, const std::string &path = {});

std::string transferHoldPath();
bool readTransferHoldEnabled(const std::string &path = {});
bool writeTransferHoldEnabled(bool enabled, const std::string &path = {});

KbdBacklightState readKbdBacklight();
KbdBacklightState readKbdBacklight(const std::string &ledsRoot, const std::string &razerRoot = {});
std::vector<stillwater::util::KbdBacklightDevice> readKbdBacklights();
std::vector<stillwater::util::KbdBacklightDevice> readKbdBacklights(const std::string &ledsRoot, const std::string &razerRoot = {});
bool setKbdBacklightPercent(int percent, const std::string &deviceId = {});

std::string formatDuration(int seconds);
std::string idleConflictWarning(const PowerIdleConfig &cfg);

}  // namespace settings
