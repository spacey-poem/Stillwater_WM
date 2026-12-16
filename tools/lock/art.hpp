// The lock screen's look: the boot splash's visual language (a diagonal
// gradient, a thin glowing ring, a comet of dots orbiting it, arcs that
// flash on it per key) in the shell's theme. Colours and the motion curve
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
    // The splash's parts.
    Rgb base{17, 17, 27};
    Rgb sweep[3] = {{137, 180, 250}, {203, 166, 247}, {245, 194, 231}};
    Rgb dotHalo{180, 190, 254}, dotCore{230, 233, 250};
    Rgb flashKey{180, 190, 254}, flashCaps{249, 226, 175}, flashBackspace{250, 179, 135};
    Rgb wrong[2] = {{243, 139, 168}, {235, 160, 172}};
    float strength = 0.32f;  // how much of the sweep tints the background
    float shade = 0.45f;     // the bottom's darkening
    float vignette = 0.28f;  // the display frame's inset shadow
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

// Geometry, in logical pixels.
constexpr float kRingRadius = 46.0f;
constexpr float kRingStroke = 2.5f;
constexpr int kRingBox = 2 * (46 + 40);
constexpr int kDotBox = 28;
constexpr int kTrail = 9;
constexpr float kTau = 6.28318530718f;

inline float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float easeOutCubic(float t) { t = 1.0f - clamp01(t); return 1.0f - t * t * t; }
inline float easeInOutCubic(float t) {
    t = clamp01(t);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
}
inline Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
inline void setSource(cairo_t *cr, Rgb c, float alpha) { cairo_set_source_rgba(cr, c.r / 255.0, c.g / 255.0, c.b / 255.0, clamp01(alpha)); }

enum class RingStyle { Normal, Wrong };

// Sizes in buffer (physical) pixels; `scale` multiplies the logical geometry.
cairo_surface_t *renderBackground(int w, int h);
cairo_surface_t *renderRing(int size, float scale, RingStyle style);
cairo_surface_t *renderDot(int size, float scale);

// A highlighted stretch of the ring centred on `angle` (0 = right,
// clockwise), `span` radians long; x/y/w/h: its box in the ring square.
struct Arc {
    cairo_surface_t *image = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
};
Arc renderArc(float scale, float angle, float span, Rgb color);

// One line of text in the theme's font, `px` logical pixels tall, at
// `scale`; its logical size in w/h.
cairo_surface_t *renderText(const std::string &text, float scale, float px, int weight, Rgb color, int *logicalW, int *logicalH);

// The comet's dots: centre and size (logical) and opacity of each.
struct Dot { float x, y, size, alpha; };
void layoutComet(Dot out[kTrail], float time, float cx, float cy, float orbit, float alpha);

// The reveal's hole in a w×h surface (logical) as the current path: `e` 0
// is nothing, 1 all of it. A circle from the middle that flattens against
// each edge it reaches and loses its corners as it fills the screen.
// False (no path) at e <= 0.
bool holePath(cairo_t *cr, float w, float h, float e);
// A rounded rectangle as the current path.
void roundedRect(cairo_t *cr, double x, double y, double w, double h, double r);

}  // namespace lock
