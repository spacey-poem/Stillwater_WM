#pragma once

#include <string>
#include <vector>

namespace settings {

struct MonitorMode {
    int width = 0;
    int height = 0;
    int refreshMhz = 0;
    bool preferred = false;
    bool operator==(const MonitorMode &) const = default;
};

struct TileArea {
    int x = 0, y = 0, w = 0, h = 0;
    bool operator==(const TileArea &) const = default;
};

struct MonitorInfo {
    std::string name;
    std::string make;
    std::string model;
    int width = 0;
    int height = 0;
    int refreshMhz = 0;
    std::string transform = "normal";
    double scale = 1.0;
    bool colorSupported = false;
    int colorTemperatureK = 6500;
    int contrastPct = 100;
    int gammaPct = 100;
    bool invertColors = false;
    // Saturation through the monitor's colour matrix (DRM CTM): only where
    // the GPU has one for this monitor.
    bool saturationSupported = false;
    int saturationPct = 100;        // 0 (grey) .. 200 %
    std::vector<MonitorMode> modes;
    // The arrangement: top-left and size in logical px, the main monitor at 0,0.
    int x = 0, y = 0, logicalWidth = 0, logicalHeight = 0;
    bool primary = false;  // holds the strip, the bars and the overview
    int maxWindows = 0;    // the monitor's tile limit (0: as many as fit, util/tile_capacity.hpp)
    int workspace = 0;     // an extra monitor's numbered workspace (Super+N), 0: none
    TileArea tiles;        // where it tiles windows, in its own logical px (GET_TILE_AREAS; w 0: not known)
    bool operator==(const MonitorInfo &) const = default;
};

// A monitor's brightness as the compositor drives it (GET_BRIGHTNESS):
// the built-in panel's backlight or an external monitor's DDC/CI.
struct MonitorBrightnessInfo {
    std::string name;
    bool internal = false;   // "backlight" (else "ddc")
    std::string state;       // "ready" | "probing" | "unsupported"
    int percent = -1;
    std::string note;        // the bus, or why it can't be set
    bool ready() const { return state == "ready" && percent >= 0; }
    bool operator==(const MonitorBrightnessInfo &) const = default;
};

struct DisplayConfig {
    float scale = 1.0f;             // 1.0 .. 2.0

    // Color adjustment (loaded into display hardware gamma LUT)
    int colorTemperatureK = 6500;   // 1000 .. 6500 K (6500 is neutral/off)
    int contrastPct = 100;          // 50 .. 150 %
    int gammaPct = 100;             // 50 .. 200 %
    bool invertColors = false;

    // Paper grain
    bool paperGrainEnabled = false;
    int paperGrainStrengthPct = 25; // 5 .. 100 %
    int paperGrainSizePx = 1;       // 1 .. 3 (1=Fine, 2=Medium, 3=Coarse)
    int paperGrainTexturePct = 35;  // 0 .. 100 (0=None, 35=Light, 65=Medium, 100=Heavy)
    bool paperGrainHideFullscreen = true;

    bool operator==(const DisplayConfig &) const = default;
};

std::string displayTelemetryConfPath();
DisplayConfig readDisplayConfig(const std::string &confPath = {});
bool writeDisplayConfig(const DisplayConfig &cfg, const std::string &confPath = {});
void clampDisplayConfig(DisplayConfig &cfg);
bool sendWmScale(float scale);
float fetchWmScale();
std::vector<MonitorInfo> parseMonitorsJson(const std::string &jsonText);
std::vector<MonitorInfo> fetchWmMonitors();
// "EVENT:TILE_AREAS <connector> <x> <y> <w> <h> ..." into the monitors it names.
void parseTileAreas(const std::string &reply, std::vector<MonitorInfo> &monitors);
bool sendWmMonitorMode(const std::string &name, int width, int height, int refreshMhz = 0);
bool sendWmMonitorTransform(const std::string &name, const std::string &transform);
bool sendWmMonitorScale(const std::string &name, float scale);
bool sendWmMonitorColor(const std::string &name, int temperatureK, int contrastPct, int gammaPct, bool invert,
                        int saturationPct = 100);
// The arrangement (logical px, relative to the main monitor's top-left).
bool sendWmMonitorPosition(const std::string &name, int x, int y);
// Make it the main monitor (the strip, the bars, the overview).
bool sendWmMonitorPrimary(const std::string &name);
// An extra monitor's tile limit (0: the strip's).
bool sendWmMonitorMaxWindows(const std::string &name, int maxWindows);
// The numbered workspace (1..10, 0: none) an extra monitor is.
bool sendWmMonitorWorkspace(const std::string &name, int workspace);
// Every monitor's brightness; `refresh` asks each monitor again (the
// answers come with a later fetch).
std::vector<MonitorBrightnessInfo> parseBrightnessJson(const std::string &jsonText);
std::vector<MonitorBrightnessInfo> fetchWmBrightness(bool refresh = false);
bool sendWmMonitorBrightness(const std::string &name, int percent);
// Adaptive brightness (the built-in panel): on or off. -1: unknown.
int fetchWmAdaptiveBrightness();
bool sendWmAdaptiveBrightness(bool on);

}  // namespace settings
