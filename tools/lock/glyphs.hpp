// The lock's small line icons, drawn as cairo strokes (it ships no icon files and links no Skia).
#pragma once

#include "art.hpp"

namespace lock {

enum class Glyph { Power, Sleep, ScreenOff, Restart, Eye, EyeOff, People, Backspace, Tab, Enter, Caps, Shift, Up, Down, Left, Right, HideKeys };

// Centred on cx, cy in a 24x24 box scaled to `size`.
void glyph(cairo_t *cr, Glyph what, float cx, float cy, float size, Rgb c, float a);

}  // namespace lock
