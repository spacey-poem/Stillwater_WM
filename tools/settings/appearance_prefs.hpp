#pragma once

#include "util/material_palette.hpp"
#include "util/json.hpp"

#if __has_include("include/core/SkImage.h")
#include "include/core/SkImage.h"
#define SETTINGS_HAVE_SKIA 1
#endif

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace settings {

struct WallpaperPreset {
    std::string id;
    std::string name;
    std::string path;
    std::string thumbPath;
    std::string darkPath;
};

struct CursorThemeInfo {
    std::string id;       // theme directory name (for XCURSOR_THEME / gsettings)
    std::string name;     // display Name= from index.theme (falls back to id)
    std::string comment;  // optional Comment= from index.theme
    std::string dirPath;  // full path to theme directory
    bool userLocal = false;
};

struct WindowRule {
    std::string appId;
    bool blur = true;
    int opacity = 100;   // 10..100
    int edge = 0;        // 0..8 px
    bool appBlur = true;
    bool operator==(const WindowRule &) const = default;
};

struct AppearanceConfig {
    bool isDarkMode = false;
    std::string seedColor = "#6750A4";
    bool seedFromWallpaper = true;
    std::string wallpaperSeedColor;
    int paletteVariant = 0;         // 0..4 (TonalSpot..FruitSalad)
    int gradientSweepDeg = 45;      // 0..90
    int gradientContrastPct = 35;   // 0..100
    int cursorSize = 24;            // 24..96
    std::string cursorTheme;        // XCursor theme directory name (light / default mode)
    std::string darkCursorTheme;    // XCursor theme directory name for dark mode (empty = follow light)
    // Windows > Frame (corners only user-editable; edges follow system palette)
    int frameRadiusPx = 18;         // 0..32
    // Windows > Shadows (unified elevation & occlusion model)
    int windowHeightPct = 50;       // 10..100
    int popoutHeightPct = 150;      // 10..300
    int ambientPct = 40;            // 0..100
    int windowReceiverPct = 50;     // 0..100
    // Windows > Edge bloom (light & dark strengths/back-lights + shared shape)
    int bloomStrengthLightPct = 25; // 0..300
    int bloomStrengthDarkPct = 25;  // 0..300
    int bloomBackLightPct = 100;    // 0..500
    int bloomBackDarkPct = 100;     // 0..500
    int bloomReflectLightPct = 100; // 0..300
    int bloomReflectDarkPct = 100;  // 0..300
    int bloomSizePx = 5;            // 1..16
    int bloomTailPct = 50;          // 0..100
    bool bloomShadows = false;
    bool bloomAllSides = false;
    // Windows > Blur
    bool blurWindows = true;
    bool blurPopouts = true;
    bool blurDock = true;
    bool blurBar = false;
    bool experimentalSkiaUi = false;  // the top bar and its control sheet drawn by Skia in one canvas (plugin ui/xp)
    bool experimentalDamageOverlay = false;  // the core draws its windows-layer damage tracker over the screen
    bool experimentalBlurBoxes = false;  // the core draws the regions its blurs cache over the screen
    int blurRadius = 4;             // 1..20
    int blurPasses = 2;             // 1..4
    int blurTonePct = 60;           // 0..100
    int desktopBlurScalePct = 100;  // 25..400
    int rimBlurPct = 500;           // 100..800
    int rimBoostPct = 50;           // 0..100
    // The glass lens (compositor: msg plugin lens): within lensBandPx of a
    // glass's edge the blur is read bent inward, by lensBendPx at the edge.
    int lensBandPx = 14;            // 0..64
    int lensBendPx = 10;            // 0..40 (0: no lens)
    int lensCurveTenths = 22;       // 10..80: the curve, 1.0 linear .. 8.0
    bool lensRgbSplit = false;
    std::string glassStyle = "islands"; // "droplet" | "islands" | "sheet"
    int popoutTintPct = 100;        // 0..100
    int windowTintPct = 100;        // 0..100
    // Windows > Per-app rules
    std::vector<WindowRule> windowRules;
    std::map<std::string, int> surfaceOpacity;       // "shelf","bar","body","card","dock","dialog" -> 0..100
    std::map<std::string, std::string> colorOverridesLight;
    std::map<std::string, std::string> colorOverridesDark;
    std::string wallpaperPath;
    std::string darkWallpaperPath;
    stillwater::json::Value rawJson;
};

std::string appThemeJsonPath();
std::string appearanceTelemetryConfPath();

std::string effectiveSeedColor(const AppearanceConfig &cfg);
std::string effectiveCursorTheme(const AppearanceConfig &cfg);
palette::Style appearanceStyle(const AppearanceConfig &cfg);
palette::SchemeMap generatedAppearanceScheme(const AppearanceConfig &cfg, bool dark);
palette::SchemeMap resolvedAppearanceScheme(const AppearanceConfig &cfg, bool dark);
double effectiveSurfaceOpacity(const AppearanceConfig &cfg, const std::string &type);
std::array<uint32_t, 3> blurToneMille(bool dark, int blurTonePct);
uint32_t argbFromHex(const std::string &hex, uint32_t fallback = 0xFF6750A4u);

AppearanceConfig readAppearanceConfig(const std::string &themeJsonPath = {}, const std::string &confPath = {});
bool writeAppearanceConfig(const AppearanceConfig &cfg, const std::string &themeJsonPath = {}, const std::string &confPath = {});

std::vector<WallpaperPreset> discoverWallpaperPresets();
std::vector<CursorThemeInfo> discoverCursorThemes();
bool sendWmWallpaper(const std::string &path);
// Opens the coastline wallpaper generator's window (stillwater-wallpaper-viewer). False when
// it isn't on the PATH.
bool openWallpaperGenerator();
std::string wallpaperCacheDir();
std::string wallpaperCacheKey(const std::string &path, int targetW, int targetH);
#if SETTINGS_HAVE_SKIA
sk_sp<SkImage> loadFileImage(const std::string &path);
sk_sp<SkImage> loadCursorThemePreview(const std::string &dirPath, int preferredSize = 32);
std::string extractWallpaperSeed(const sk_sp<SkImage> &img);
bool saveThumbnailToDisk(const sk_sp<SkImage> &img, const std::string &destPath, int targetW, int targetH);
#endif

void applyDesktopDarkMode(bool dark);
void applyDesktopCursorSize(int size);
void applyDesktopCursorTheme(const std::string &theme);
// The glass lens to the running compositor: `myshell-core msg plugin lens
// band bend curve` (the settings protocol has no request for it).
void applyGlassLens(int bandPx, int bendPx, int curveTenths, bool rgbSplit);

}  // namespace settings
