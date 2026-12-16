// The wallpaper's own settings: what $XDG_CONFIG_HOME/myshell/wallpaper.json holds, shared by
// everything that reads or writes it (the viewer now; Settings and the desktop later). The
// corner radius and day/night are not here: they are the system's (app_theme.json).
//
//   {"seed": 1, "pitch": 42, "yaw": 20, "roll": 0, "fov": 40,
//    "lightAzimuth": 135, "lightElevation": 40, "contrastDay": 1, "contrastNight": 1}
//
// Missing keys keep their defaults; unknown keys are kept when saving, so a newer writer's
// keys survive an older one.
#pragma once

#include "wallpaper/coast.hpp"

#include <cstdint>
#include <string>

namespace sw::wallpaper {

struct Settings {
    uint64_t seed = 1;
    float pitch = 42.f, yaw = 20.f, roll = 0.f, fov = 40.f;   // camera, degrees
    float lightAzimuth = 135.f, lightElevation = 40.f;         // degrees
    float contrastDay = 1.f, contrastNight = 1.f;              // 1 = the palette as designed

    static constexpr float kContrastMin = 0.4f, kContrastMax = 1.8f;

    // Brings every value into its range (pitch 0..80, roll -180..180, yaw 0..360, fov 10..90,
    // elevation 8..89, contrast kContrastMin..kContrastMax).
    void clamp();
    // The paint parameters for one mode (radius, size and night are the caller's).
    void applyTo(Params &p) const;
    float &contrast(bool night) { return night ? contrastNight : contrastDay; }
};

std::string settingsPath();                                  // $XDG_CONFIG_HOME/myshell/wallpaper.json
bool loadSettings(const std::string &path, Settings &out);   // false when missing or not JSON
bool saveSettings(const std::string &path, const Settings &s);  // atomic (write + rename)

}  // namespace sw::wallpaper
