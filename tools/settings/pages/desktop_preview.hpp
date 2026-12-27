// A monitor's desktop in miniature (Display > Windows per workspace): its windows where the session
// would tile them. The layout is the session's own (plugin/stillwater/roles/lanes.hpp, its default
// fill), so what's shown is what opening that many windows gives.
#pragma once

#include "appearance_prefs.hpp"
#include "display_prefs.hpp"
#include "ui/kit/paint.hpp"

#include <include/core/SkImage.h>
#include <map>
#include <string>
#include <vector>

namespace settings {

// A role's colour in a scheme, and the theme preview's backdrop where there's no wallpaper (pages/appearance.cpp).
stillwater::ui::Rgba schemeRgba(const palette::SchemeMap &m, const std::string &role, float alpha = 1.f);
void drawVividBackdrop(stillwater::ui::kit::Ui &ui, stillwater::ui::kit::Box area, const palette::SchemeMap &m);

struct DesktopPreview {
    int screenW = 0, screenH = 0;  // logical px
    TileArea area;                 // where it tiles, in them
    int windows = 0;               // how many are open
    bool barPieces = false;        // its bar is separate cards (the islands), not one strip
};
// Where `windows` windows opened one after another lie (logical px), in that order.
std::vector<TileArea> previewTiles(const DesktopPreview &d);
// `key`: the monitor's, for what moves when the count changes. `area`: the screen's shape already.
void drawDesktopPreview(stillwater::ui::kit::Ui &ui, const std::string &key, stillwater::ui::kit::Box area, const DesktopPreview &d,
                        const palette::SchemeMap &m, bool dark, const sk_sp<SkImage> &wallpaper);

}  // namespace settings
