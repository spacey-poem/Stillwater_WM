#include "display_prefs.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>

using namespace settings;
namespace fs = std::filesystem;

static void check(bool b, const char *msg) {
    if (!b) {
        std::cerr << "Assertion failed: " << msg << '\n';
        std::exit(1);
    }
}

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("settings-display-test-" + std::to_string(::getpid()));
    fs::create_directories(tmp);
    const std::string confPath = (tmp / "TelemetryService.conf").string();

    // 1. Defaults on missing file
    {
        const DisplayConfig cfg = readDisplayConfig(confPath);
        check(cfg.scale == 1.0f, "default scale 1.0");
        check(cfg.colorTemperatureK == 6500, "default temp 6500");
        check(cfg.contrastPct == 100, "default contrast 100");
        check(cfg.gammaPct == 100, "default gamma 100");
        check(!cfg.invertColors, "default invert false");
        check(!cfg.paperGrainEnabled, "default paper grain disabled");
        check(cfg.paperGrainStrengthPct == 25, "default paper grain strength 25");
        check(cfg.paperGrainSizePx == 1, "default paper grain size 1");
        check(cfg.paperGrainTexturePct == 35, "default paper grain texture 35");
        check(cfg.paperGrainHideFullscreen, "default hide fullscreen true");
    }

    // 2. Pre-existing file with custom and extra sections
    {
        std::ofstream out(confPath);
        out << "[AppLaunchCounts]\n"
            << "foo.desktop=5\n\n"
            << "[Color]\n"
            << "contrastPct=110\n"
            << "gammaPct=85\n"
            << "invert=true\n"
            << "temperatureK=5000\n\n"
            << "[PaperGrain]\n"
            << "enabled=true\n"
            << "hideFullscreen=false\n"
            << "sizePx=2\n"
            << "strengthPct=40\n"
            << "texturePct=65\n\n"
            << "[Display]\n"
            << "scale=1.5\n";
    }

    {
        const DisplayConfig cfg = readDisplayConfig(confPath);
        check(cfg.scale == 1.5f, "read scale 1.5");
        check(cfg.colorTemperatureK == 5000, "read temp 5000");
        check(cfg.contrastPct == 110, "read contrast 110");
        check(cfg.gammaPct == 85, "read gamma 85");
        check(cfg.invertColors, "read invert true");
        check(cfg.paperGrainEnabled, "read paper grain enabled");
        check(cfg.paperGrainStrengthPct == 40, "read paper grain strength 40");
        check(cfg.paperGrainSizePx == 2, "read paper grain size 2");
        check(cfg.paperGrainTexturePct == 65, "read paper grain texture 65");
        check(!cfg.paperGrainHideFullscreen, "read hide fullscreen false");
    }

    // 3. Write updates and verify preservation of [AppLaunchCounts]
    {
        DisplayConfig updated;
        updated.scale = 1.25f;
        updated.colorTemperatureK = 4200;
        updated.contrastPct = 95;
        updated.gammaPct = 120;
        updated.invertColors = false;
        updated.paperGrainEnabled = true;
        updated.paperGrainStrengthPct = 60;
        updated.paperGrainSizePx = 3;
        updated.paperGrainTexturePct = 100;
        updated.paperGrainHideFullscreen = true;

        check(writeDisplayConfig(updated, confPath), "writeDisplayConfig ok");

        const DisplayConfig readBack = readDisplayConfig(confPath);
        check(readBack.scale == 1.25f, "readBack scale 1.25");
        check(readBack.colorTemperatureK == 4200, "readBack temp 4200");
        check(readBack.contrastPct == 95, "readBack contrast 95");
        check(readBack.gammaPct == 120, "readBack gamma 120");
        check(!readBack.invertColors, "readBack invert false");
        check(readBack.paperGrainEnabled, "readBack grain enabled");
        check(readBack.paperGrainStrengthPct == 60, "readBack grain strength 60");
        check(readBack.paperGrainSizePx == 3, "readBack grain size 3");
        check(readBack.paperGrainTexturePct == 100, "readBack grain texture 100");
        check(readBack.paperGrainHideFullscreen, "readBack hide fullscreen true");

        // Verify [AppLaunchCounts] is preserved
        std::ifstream in(confPath);
        std::string line;
        bool foundApp = false;
        while (std::getline(in, line)) {
            if (line.find("foo.desktop=5") != std::string::npos) foundApp = true;
        }
        check(foundApp, "preserved extra section [AppLaunchCounts]");
    }

    // 4. Clamping of out-of-bounds values
    {
        DisplayConfig extreme;
        extreme.scale = 5.0f;
        extreme.colorTemperatureK = 99999;
        extreme.contrastPct = 999;
        extreme.gammaPct = 10;
        extreme.paperGrainStrengthPct = 200;
        extreme.paperGrainSizePx = 99;
        extreme.paperGrainTexturePct = 500;

        clampDisplayConfig(extreme);
        check(extreme.scale == 2.0f, "clamped scale max 2.0");
        check(extreme.colorTemperatureK == 6500, "clamped temp max 6500");
        check(extreme.contrastPct == 150, "clamped contrast max 150");
        check(extreme.gammaPct == 50, "clamped gamma min 50");
        check(extreme.paperGrainStrengthPct == 100, "clamped grain strength max 100");
        check(extreme.paperGrainSizePx == 3, "clamped grain size max 3");
        check(extreme.paperGrainTexturePct == 100, "clamped grain texture max 100");
    }

    // 5. fetchWmScale fallback when socket does not exist
    {
        setenv("MYSHELL_WM_SOCKET", (tmp / "nonexistent.sock").c_str(), 1);
        check(fetchWmScale() == 0.f, "fetchWmScale returns 0 when socket is unreachable");
        check(fetchWmMonitors().empty(), "fetchWmMonitors returns empty when socket is unreachable");
        check(!sendWmMonitorMode("eDP-1", 1920, 1080, 60000), "sendWmMonitorMode returns false when socket is unreachable");
        check(!sendWmMonitorTransform("eDP-1", "90"), "sendWmMonitorTransform returns false when socket is unreachable");
        check(!sendWmMonitorScale("eDP-1", 1.5f), "sendWmMonitorScale returns false when socket is unreachable");
        check(!sendWmMonitorColor("eDP-1", 4500, 110, 95, true), "sendWmMonitorColor returns false when socket is unreachable");
        unsetenv("MYSHELL_WM_SOCKET");
    }

    // 5b. parseTileAreas
    {
        std::vector<MonitorInfo> ms(2);
        ms[0].name = "eDP-1", ms[1].name = "DP-2";
        parseTileAreas("EVENT:TILE_AREAS eDP-1 5 5 1856 1190 HDMI-9 1 2 3 4\n", ms);
        check(ms[0].tiles == TileArea{5, 5, 1856, 1190}, "a monitor's tile area");
        check(ms[1].tiles.w == 0, "one not named stays unknown");
        parseTileAreas("EVENT:ERROR\n", ms);
        check(ms[0].tiles.w == 1856, "another reply changes nothing");
    }

    // 6. parseMonitorsJson
    {
        const std::string json = R"({
            "type": "monitors",
            "monitors": [
                {
                    "name": "eDP-1",
                    "make": "BOE",
                    "model": "NV140FHM",
                    "width": 1920,
                    "height": 1080,
                    "refresh_mhz": 60000,
                    "transform": "normal",
                    "scale": 1.25,
                    "color_supported": true,
                    "color_temperature_k": 4800,
                    "contrast_pct": 110,
                    "gamma_pct": 95,
                    "invert_colors": true,
                    "saturation_supported": true,
                    "saturation_pct": 140,
                    "vrr_support": "switch",
                    "vrr": "games",
                    "vrr_on": true,
                    "tearing_support": true,
                    "tearing": "games",
                    "modes": [
                        {"width": 1920, "height": 1080, "refresh_mhz": 60000, "preferred": true},
                        {"width": 1280, "height": 720, "refresh_mhz": 60000, "preferred": false}
                    ]
                },
                {
                    "name": "HDMI-A-1",
                    "make": "Dell",
                    "model": "U2720Q",
                    "width": 3840,
                    "height": 2160,
                    "refresh_mhz": 60000,
                    "transform": "90",
                    "scale": 1.5,
                    "modes": [
                        {"width": 3840, "height": 2160, "refresh_mhz": 60000, "preferred": true}
                    ]
                }
            ]
        })";
        const auto mons = parseMonitorsJson(json);
        check(mons.size() == 2, "parsed 2 monitors");
        check(mons[0].name == "eDP-1", "first monitor name");
        check(mons[0].width == 1920 && mons[0].height == 1080, "first monitor res");
        check(mons[0].refreshMhz == 60000, "first monitor refresh");
        check(mons[0].transform == "normal", "first monitor transform");
        check(mons[0].modes.size() == 2, "first monitor has 2 modes");
        check(mons[0].modes[0].preferred, "first mode preferred");
        check(mons[0].colorSupported, "first monitor color supported");
        check(mons[0].colorTemperatureK == 4800, "first monitor temp 4800");
        check(mons[0].contrastPct == 110, "first monitor contrast 110");
        check(mons[0].gammaPct == 95, "first monitor gamma 95");
        check(mons[0].invertColors, "first monitor invert true");
        check(mons[1].name == "HDMI-A-1", "second monitor name");
        check(mons[1].transform == "90", "second monitor transform");
        check(!mons[1].colorSupported, "second monitor color unsupported by default");
        check(mons[0].saturationSupported && mons[0].saturationPct == 140, "first monitor saturation 140");
        check(mons[0].vrrSupport == "switch" && mons[0].vrr == "games" && mons[0].vrrOn && !mons[0].vrrRefused, "first monitor varies in games");
        check(mons[0].tearingSupport && mons[0].tearing == "games" && !mons[0].tearingOn, "first monitor may tear in games");
        check(!mons[1].tearingSupport && mons[1].tearing == "asked", "an older core: no tearing");
        check(mons[1].vrrSupport == "no" && mons[1].vrr == "off" && !mons[1].vrrOn, "an older core: no variable refresh");
        check(!mons[1].saturationSupported && mons[1].saturationPct == 100, "second monitor no colour matrix, saturation 100");
    }

    fs::remove_all(tmp);
    std::cout << "display_prefs configuration reading, writing, preservation and clamping verified\n";
    return 0;
}
