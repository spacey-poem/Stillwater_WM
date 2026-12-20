// How many windows a monitor tiles: the 640x480 logical px cells its tile
// area holds along each axis (a desktop app's least comfortable size), at
// most 16 in all. Logical px already carry the monitor's scale, so a
// higher scale (or a smaller monitor) fits fewer. Shared by the interface
// layer (roles/capacity.cpp) and Settings (Display > Windows on this monitor).
#pragma once

#include <algorithm>

namespace stillwater::tiles {

inline constexpr int kCellW = 640, kCellH = 480;  // logical px, gap included
// A tile may be squeezed to 90% of the cell before it no longer counts (a
// 1280 px monitor less a dock and margins still fits two columns).
inline constexpr int kFitW = kCellW * 9 / 10, kFitH = kCellH * 9 / 10;
inline constexpr int kFloorW = 400, kFloorH = 300;  // the narrowest a drag squeezes a tile
inline constexpr int kMostTiles = 16;

struct Capacity {
    int cols = 1, rows = 1;  // along x, along y
    int total() const { return std::min(kMostTiles, cols * rows); }
};

// `w`, `h`: the tile area in logical px; `gap`: between tiles.
inline Capacity capacity(int w, int h, int gap) {
    Capacity c;
    c.cols = std::clamp((w + gap) / kFitW, 1, kMostTiles);
    c.rows = std::clamp((h + gap) / kFitH, 1, kMostTiles);
    // Capped at 16: the long axis gives way (4x4 at most).
    while (c.cols * c.rows > kMostTiles) (c.cols >= c.rows ? c.cols : c.rows)--;
    return c;
}

// The limit in force: the person's choice (0: unset) within what fits.
inline int limit(const Capacity &c, int chosen) { return chosen > 0 ? std::min(chosen, c.total()) : c.total(); }

}  // namespace stillwater::tiles
