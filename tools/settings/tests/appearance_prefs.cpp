#include "appearance_prefs.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;

int main() {
    using namespace settings;

    // 1. HSV <-> RGB & hex parsing.
    {
        palette::Rgb rgb{};
        assert(palette::parseHex("#6750a4", rgb));
        assert(palette::toHex(rgb) == "#6750A4");
        const auto hsv = palette::rgbToHsv(rgb);
        const auto rt = palette::hsvToRgb(hsv);
        assert(std::abs(int(rt.r) - int(rgb.r)) <= 1);
        assert(std::abs(int(rt.g) - int(rgb.g)) <= 1);
        assert(std::abs(int(rt.b) - int(rgb.b)) <= 1);
    }

    // 2. Material 3 scheme generation produces expected roles & variants.
    {
        const auto light = palette::generateScheme("#6750A4", false, {palette::Variant::Vibrant, 60, 40});
        const auto dark = palette::generateScheme("#6750A4", true, {palette::Variant::Vibrant, 60, 40});
        assert(light.contains("primary") && light.contains("brandVividEnd"));
        assert(dark.contains("primary") && dark.contains("surfaceContainerLowest"));
        assert(light.at("primary") != dark.at("primary"));
        const auto hues = palette::variantHues("#3F63C8", false, {}, palette::Variant::Expressive);
        assert(hues[0].size() == 7 && hues[1].size() == 7 && hues[2].size() == 7);
    }

    // 3. Round-trip app_theme.json preservation + overrides + surfaceOpacity.
    const std::string tmp = (fs::temp_directory_path() / ("settings-appear-test-" + std::to_string(::getpid()))).string();
    fs::create_directories(tmp);
    const std::string jPath = tmp + "/app_theme.json";
    const std::string cPath = tmp + "/TelemetryService.conf";

    {
        std::ofstream out(jPath);
        out << "{\"version\":1,\"isDarkMode\":false,\"frameRadiusPx\":22,\"motionStyle\":\"brisk\",\"customKeep\":42}\n";
    }
    {
        std::ofstream out(cPath);
        out << "[General]\nfoo=1\n\n[Theme]\nseedColor=#006A6A\npaletteVariant=2\n";
    }

    auto cfg = readAppearanceConfig(jPath, cPath);
    assert(!cfg.isDarkMode);
    assert(cfg.seedColor == "#006A6A");
    assert(cfg.paletteVariant == 2);

    cfg.isDarkMode = true;
    cfg.frameRadiusPx = 24;
    cfg.windowHeightPct = 60;
    cfg.popoutHeightPct = 180;
    cfg.ambientPct = 35;
    cfg.windowReceiverPct = 70;
    cfg.bloomStrengthLightPct = 40;
    cfg.bloomStrengthDarkPct = 120;
    cfg.bloomBackLightPct = 130;
    cfg.bloomBackDarkPct = 210;
    cfg.bloomSizePx = 7;
    cfg.bloomTailPct = 75;
    cfg.bloomShadows = true;
    cfg.blurRadius = 6;
    cfg.blurPasses = 3;
    cfg.lensBandPx = 20;
    cfg.lensBendPx = 6;
    cfg.lensCurveTenths = 31;
    cfg.glassStyle = "droplet";
    cfg.cursorSize = 36;
    cfg.cursorTheme = "Bibata-Modern-Ice";
    cfg.darkCursorTheme = "breeze_cursors";
    cfg.wallpaperPath = "/usr/share/backgrounds/test.png";
    cfg.darkWallpaperPath = "/usr/share/backgrounds/test_dark.png";
    cfg.windowRules.push_back({"org.gnome.Nautilus", true, 90, 2, false});
    cfg.colorOverridesDark["primary"] = "#FF5500";
    cfg.surfaceOpacity["dock"] = 45;
    assert(writeAppearanceConfig(cfg, jPath, cPath));

    const auto cfg2 = readAppearanceConfig(jPath, cPath);
    assert(cfg2.isDarkMode);
    assert(cfg2.wallpaperPath == "/usr/share/backgrounds/test.png");
    assert(cfg2.darkWallpaperPath == "/usr/share/backgrounds/test_dark.png");
    assert(cfg2.frameRadiusPx == 24);
    assert(cfg2.windowHeightPct == 60);
    assert(cfg2.popoutHeightPct == 180);
    assert(cfg2.ambientPct == 35);
    assert(cfg2.windowReceiverPct == 70);
    assert(cfg2.bloomStrengthLightPct == 40);
    assert(cfg2.bloomStrengthDarkPct == 120);
    assert(cfg2.bloomBackLightPct == 130);
    assert(cfg2.bloomBackDarkPct == 210);
    assert(cfg2.bloomSizePx == 7);
    assert(cfg2.bloomTailPct == 75);
    assert(cfg2.bloomShadows == true);
    assert(cfg2.blurRadius == 6);
    assert(cfg2.blurPasses == 3);
    assert(cfg2.lensBandPx == 20 && cfg2.lensBendPx == 6 && cfg2.lensCurveTenths == 31);
    assert(cfg2.glassStyle == "droplet");
    assert(cfg2.cursorSize == 36);
    assert(cfg2.cursorTheme == "Bibata-Modern-Ice");
    assert(cfg2.darkCursorTheme == "breeze_cursors");
    assert(effectiveCursorTheme(cfg2) == "breeze_cursors");
    AppearanceConfig lightCfg = cfg2;
    lightCfg.isDarkMode = false;
    assert(effectiveCursorTheme(lightCfg) == "Bibata-Modern-Ice");
    assert(cfg2.windowRules.size() == 1 && cfg2.windowRules[0].appId == "org.gnome.Nautilus" && cfg2.windowRules[0].edge == 2);
    assert(cfg2.colorOverridesDark.at("primary") == "#FF5500");
    assert(cfg2.surfaceOpacity.at("dock") == 45);
    assert(cfg2.rawJson.get("motionStyle")->s == "glide");  // one motion style: an older brisk is written back as glide
    assert(cfg2.rawJson.get("customKeep")->n == 42);
    assert(cfg2.rawJson.get("frameFocusedColor") && cfg2.rawJson.get("frameFocusedColor")->s == "#FF5500");
    const auto resolvedDark = resolvedAppearanceScheme(cfg2, true);
    assert(resolvedDark.at("primary") == "#FF5500");

    // 4. Wallpaper presets discovery
    const auto presets = discoverWallpaperPresets();
    // System wallpapers directory exists on this machine, so presets should be discovered.
    for (const auto &pr : presets) {
        assert(!pr.id.empty());
        assert(!pr.name.empty());
        assert(!pr.path.empty());
    }

    // 5. Wallpaper thumbnail cache helpers
    const std::string cdir = wallpaperCacheDir();
    assert(!cdir.empty());
    assert(cdir.find("myshell/wallpapers") != std::string::npos);

    if (!presets.empty()) {
        const std::string key1 = wallpaperCacheKey(presets[0].path, 320, 180);
        const std::string key2 = wallpaperCacheKey(presets[0].path, 320, 180);
        const std::string key3 = wallpaperCacheKey(presets[0].path, 640, 360);
        assert(!key1.empty());
        assert(key1 == key2);
        assert(key1 != key3);
        assert(key1.rfind(".png") == key1.size() - 4);
    }

    // 6. Cursor themes discovery
    const auto cursorThemes = discoverCursorThemes();
    for (const auto &ct : cursorThemes) {
        assert(!ct.id.empty());
        assert(!ct.name.empty());
        assert(!ct.dirPath.empty());
        assert(ct.id != "default");
    }

    std::error_code ec;
    fs::remove_all(tmp, ec);
    return 0;
}
