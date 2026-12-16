// The overview's backdrop picture (util/gradient.cpp): the original's
// splash gradient (compositor/src/splash_art.cpp renderBackground), in the
// splash palette the shell sends over myshell-settings-v1.
#pragma once

#include <cstdint>
#include <vector>

namespace stillwater::iface {

// set_splash_palette's colours (0-255 per channel) and amounts; the
// defaults are the original's (Catppuccin Mocha).
struct SplashPalette {
    float base[3] = {17, 17, 27};
    float sweep[3][3] = {{137, 180, 250}, {203, 166, 247}, {245, 194, 231}};
    float strength = 0.32f;  // how far each stop pulls from base toward its hue
    float shade = 0.45f;     // how much darker the bottom settles
    bool operator==(const SplashPalette &) const = default;
};

// w x h RGBA (R first), premultiplied, rows top first: the diagonal
// gradient through the sweep's tints, darker toward the bottom, dithered.
std::vector<uint8_t> renderGradient(const SplashPalette &p, int w, int h);

// Sub-rect (sx, sy, sw, sh) of a w x h RGBA (R first) premultiplied-black
// dual-lobe Gaussian (erfc) inset bezel shadow, dithered, rendered at
// physical resolution for HiDPI.
std::vector<uint8_t> renderBackdropShadowRect(int w, int h, int sx, int sy, int sw, int sh);

// Logical-to-physical border thickness needed to cover the shadow falloff.
int backdropShadowReach(int w, int h);

}  // namespace stillwater::iface
