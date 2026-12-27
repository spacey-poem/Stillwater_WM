// The lock's small line icons, drawn as cairo strokes (it ships no icon files and links no Skia).
#pragma once

#include "art.hpp"
#include "status.hpp"

namespace lock {

enum class Glyph { Power, Sleep, ScreenOff, Restart, Eye, EyeOff, Previous, Play, Pause, Next, Up, Down, Cup, People };

// Centred on cx, cy in a 24x24 box scaled to `size`.
void glyph(cairo_t *cr, Glyph what, float cx, float cy, float size, Rgb c, float a);
void batteryGlyph(cairo_t *cr, float x, float y, const lockstatus::Status &st, const Palette &p, float a);
void networkGlyph(cairo_t *cr, float x, float y, lockstatus::Status::Net net, const Palette &p, float a);

}  // namespace lock
