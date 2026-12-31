// The kit's drawing primitives: what a QML Rectangle and Text (and an icon
// Text in Theme.iconFont) draw, through the frame's canvas.
//
// Text sits on a baseline snapped to the device pixel row (crisp at any
// output scale), with subpixel positioning along it. A one-line label in a
// box is centred on the font's cap height. Icons are centred by their em
// box, as a Qt Text with the icon font centres them (Material Symbols draw
// in a 960-unit square on the baseline): the glyphs' own optical offsets
// survive, unlike centring their ink.
#pragma once

#include "ui/kit/icon.hpp"
#include "ui/kit/ui.hpp"
#include "util/i18n.hpp"

#include <include/core/SkFont.h>
#include <include/core/SkImage.h>
#include <string>
#include <vector>

namespace stillwater::ui::kit {

enum class Align { Left, Center, Right, Start, End };

inline bool isRtl() { return stillwater::i18n::activeRtl(); }
inline Align resolveAlign(Align a, bool rtl = isRtl()) {
    if (a == Align::Start) return rtl ? Align::Right : Align::Left;
    if (a == Align::End) return rtl ? Align::Left : Align::Right;
    return a;
}

// Qt.alpha(c, c.a * o).
inline Rgba fade(Rgba c, float o) { return {c.r, c.g, c.b, c.a * o}; }
// Between two colours (a ColorAnimation at t).
inline Rgba mix(Rgba a, Rgba b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
inline Rgba transparent() { return {0, 0, 0, 0}; }
inline float clamp01(float v) { return std::clamp(v, 0.f, 1.f); }

// A duration as a player shows it: "3:07" or "1:02:03".
std::string clockSpan(double seconds);
// A scroll offset (logical px) on the device pixel grid: what every scrolled Scope / translate
// should move by. Text baselines snap to device pixels (snapY) and boxes don't, so content
// translated by a fractional device pixel has its text step a row at a time against its cards:
// the jitter while scrolling. Moved in whole device pixels, everything moves together.
float pixelOffset(Ui &ui, float v);
// A logical point moved onto the device pixel grid through the canvas's whole matrix (its
// translation included): where a cached raster (scroll tiles drawn at phase 0) must be blitted.
// Rounding only the scroll offset leaves a container that sits between pixels between pixels:
// every tile is resampled and its text comes out uneven, at rest and while scrolling.
SkPoint devicePoint(Ui &ui, float x, float y);
// The canvas's matrix to device pixels: its own, times Ui::pixelScale (a logical recording).
SkMatrix deviceMatrix(Ui &ui);

// The font kit text is drawn with (`smooth`: under a scale that moves, unhinted). Measuring for it goes by this too.
SkFont skFont(Gpu &gpu, Font f, bool smooth);

float textWidth(Ui &ui, const std::string &s, Font f);
// The baseline at `baseline`, `x` its left, centre or right.
void text(Ui &ui, const std::string &s, float x, float baseline, Font f, Rgba color, Align align = Align::Left);
// A Text's implicitHeight for one line (the font's ascent + descent).
float lineHeight(Ui &ui, Font f);
// The baseline that centres the font's caps in [y, y + h].
float midBaseline(Ui &ui, Font f, float y, float h);
// One line in a box: centred vertically, aligned in the box, elided to its width.
void label(Ui &ui, const std::string &s, Box b, Font f, Rgba color, Align align = Align::Left);
// Text.ElideRight to `maxW`.
std::string elided(Ui &ui, const std::string &s, Font f, float maxW);
// Text.Wrap with maximumLineCount: the last line elided.
std::vector<std::string> wrap(Ui &ui, const std::string &s, Font f, float maxW, int maxLines);
// Lines of a wrapped Text at lineHeight (px between baselines), the first
// baseline `firstBaseline`; returns the y under the last line.
float lines(Ui &ui, const std::vector<std::string> &ls, float x, float firstBaseline, float lineHeight, Font f, Rgba color,
            Align align = Align::Left);

// A Material Symbols glyph by name, its em box centred on (cx, cy), at a
// FILL (0..1) and wght, rotated (degrees) and scaled about its centre.
// A name that is an absolute path draws that picture (SVG, PNG, JPEG, WebP) in its own
// colours instead, fitted to `size` (color's alpha only): a plugin package's icon.
void glyph(Ui &ui, const std::string &name, float cx, float cy, float size, Rgba color, float fill = 0, int weight = 400,
           float rotation = 0, float scale = 1);

// A Rectangle: the fill, and a border inside the box over it.
void rect(Ui &ui, Box b, float radius, Rgba color, float border = 0, Rgba borderColor = {});
void fill(Ui &ui, Box b, float radius, Rgba color);
void stroke(Ui &ui, Box b, float radius, float width, Rgba color);
// A glass edge: a line inside the box that catches the light, most at its top.
void lightEdge(Ui &ui, Box b, float radius, Rgba color);
void circle(Ui &ui, float cx, float cy, float r, Rgba color);

}  // namespace stillwater::ui::kit
