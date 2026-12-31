// The plain screen's colours and shapes (what the lock draws by itself while stillwater-lock-view isn't there: main.cpp), and the
// reveal over either. Colours and the motion curve come from app_theme.json through the Skia UI's own reader
// (ui/bar_theme.cpp, motion.cpp, kit/palette.cpp), so they follow light/dark, the scheme and the motion style.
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
    Rgb base{17, 17, 27};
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

constexpr float kTau = 6.28318530718f;

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float easeOutCubic(float t) { t = 1.0f - clamp01(t); return 1.0f - t * t * t; }
inline float easeInOutCubic(float t) {
    t = clamp01(t);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
}
inline Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
inline void setSource(cairo_t *cr, Rgb c, float alpha) { cairo_set_source_rgba(cr, c.r / 255.0, c.g / 255.0, c.b / 255.0, clamp01(alpha)); }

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
