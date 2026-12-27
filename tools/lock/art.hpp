// The lock screen's look: a dawn over the edge of a planet, in the shell's
// theme's three brand colours. The horizon and its sun stand still; a key
// flashes a stretch of the horizon, a wrong password turns it all to the
// error colour, a check lets the sun's glow breathe. Colours and the motion curve
// come from app_theme.json through the Skia UI's own reader
// (plugin/myshell/ui/bar_theme.cpp, motion.cpp, kit/palette.cpp), so the
// lock follows light/dark, the scheme and the user's motion style.
// Bitmaps are rendered once per scale into premultiplied cairo images; the
// lock animates them only by position, size and opacity. The field, its
// dots and the reveal hole are cairo paths drawn each frame.
#pragma once

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace lock {

struct Rgb { float r, g, b; };  // 0-255 per channel

struct Palette {
    bool dark = true;
    // The picture's parts: the ground, the theme's three brand colours across it, the flashes.
    Rgb base{17, 17, 27};
    Rgb sweep[3] = {{137, 180, 250}, {203, 166, 247}, {245, 194, 231}};
    Rgb flashKey{180, 190, 254}, flashCaps{249, 226, 175}, flashBackspace{250, 179, 135};
    Rgb wrong[2] = {{243, 139, 168}, {235, 160, 172}};
    // The field and the text (Theme roles).
    Rgb text{230, 225, 229}, textDim{202, 196, 208};
    Rgb field{43, 41, 48}, fieldEdge{73, 69, 79}, focus{208, 188, 255}, error{242, 184, 181};
    float fieldAlpha = 0.72f;
    std::string font = "Sans Serif";
    // Theme.motion's "emphasized" (firm: no overshoot), in seconds.
    std::vector<float> curve;
    float duration = 0.48f;
};

const Palette &palette();
// (Re)reads the theme; the dark defaults if there's none.
void loadTheme();
// app_theme.json's stamp, to poll for a change (0: no file).
int64_t themeStamp();
// The compositor's light/dark (EVENT:DARK), -1 to follow the file.
void setDarkOverride(int dark);

// The theme's curve at progress x (0..1, clamped).
float ease(float x);

// The horizon, as shares of the surface: the top of its arc, and its circle's radius.
constexpr float kHorizonY = 0.60f;       // of the height
constexpr float kHorizonR = 1.25f;       // of the width
constexpr float kTau = 6.28318530718f;

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float easeOutCubic(float t) { t = 1.0f - clamp01(t); return 1.0f - t * t * t; }
inline float easeInOutCubic(float t) {
    t = clamp01(t);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
}
inline Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
inline void setSource(cairo_t *cr, Rgb c, float alpha) { cairo_set_source_rgba(cr, c.r / 255.0, c.g / 255.0, c.b / 255.0, clamp01(alpha)); }

// Sizes in buffer (physical) pixels. The whole picture, opaque; `wrong`: in the error colour.
cairo_surface_t *renderBackground(int w, int h, bool wrong);

// A piece of the picture drawn over it: its image and where it goes, in buffer pixels.
struct Piece {
    cairo_surface_t *image = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
};
// A flash on the horizon, centred at `at` (0..1 of the width).
Piece renderFlash(int w, int h, float at, Rgb color);
// The sun's glow above the horizon, for the check's breathing and the unlock.
Piece renderSunGlow(int w, int h);

// One line of text in the theme's font, `px` logical pixels tall, at
// `scale`; its logical size in w/h. Wider than `maxW` (logical, 0: any) it ends in an ellipsis.
cairo_surface_t *renderText(const std::string &text, float scale, float px, int weight, Rgb color, int *logicalW, int *logicalH, float maxW = 0);
// The typed password, straight onto `cr` (logical px) and kept in no image: centred on cx, cy, or
// its end at `right` when it's wider than right - left. One size smaller than its dots' field.
void drawSecret(cairo_t *cr, const std::string &text, float left, float right, float cx, float cy, float px, Rgb color, float alpha);

// The reveal's hole in a w×h surface (logical) as the current path: `e` 0
// is nothing, 1 all of it. A circle from the middle that flattens against
// each edge it reaches and loses its corners as it fills the screen.
// False (no path) at e <= 0.
bool holePath(cairo_t *cr, float w, float h, float e);
// A rounded rectangle as the current path.
void roundedRect(cairo_t *cr, double x, double y, double w, double h, double r);

}  // namespace lock
