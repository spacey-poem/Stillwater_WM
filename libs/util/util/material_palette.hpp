#pragma once
// Material 3 colour schemes from one seed colour, without Qt: a port of the MyShell repo's
// appearance/material_palette.cpp (the shell's AppearanceManager). Shared by the plugin
// (ui/theme_sync.cpp: app_theme.json's schemes) and the Settings app (its previews and saves),
// so all of them make the same colours from the same keys.

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace stillwater::palette {

struct Rgb {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const Rgb &) const = default;
};

struct Hsv {
    float h = 0;  // 0..360
    float s = 0;  // 0..1
    float v = 0;  // 0..1
};

enum class Variant { TonalSpot = 0, Vibrant = 1, Expressive = 2, Rainbow = 3, FruitSalad = 4 };

struct Style {
    Variant variant = Variant::TonalSpot;
    int sweepDeg = 45;
    int contrastPct = 35;
};

using SchemeMap = std::map<std::string, std::string>;  // role -> "#RRGGBB"

bool parseHex(const std::string &hex, Rgb &out);
std::string toHex(Rgb c);
Hsv rgbToHsv(Rgb c);
Rgb hsvToRgb(Hsv hsv);

Rgb tone(double hueDeg, double chroma, double t);
SchemeMap generateScheme(const std::string &seedHex, bool dark, const Style &style = {});
std::array<std::string, 3> variantHues(const std::string &seedHex, bool dark, const Style &style, Variant variant);

// The M3 "wallpaper colour" (the shell's seedFromImage): the hue with the most colourful pixels,
// averaged, at tone 45, as "#RRGGBB"; empty when the picture is essentially grey. `argb` is
// 0xAARRGGBB, `w` x `h` pixels, `stride` pixels per row; best at 128 px or less a side.
std::string seedFromPixels(const uint32_t *argb, int w, int h, int stride);

}  // namespace stillwater::palette

// The Settings app's name for it.
namespace settings {
namespace palette = ::stillwater::palette;
}
