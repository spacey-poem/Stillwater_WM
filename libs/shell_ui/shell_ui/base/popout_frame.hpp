#pragma once
// The one frame every popout hangs in. The content differs from popout to popout; the frame
// doesn't: the same rounding (the theme's window radius), the same three places a popout can be,
// set by the bar style the shell runs (stillwater/bar_style.hpp), and the same hero (hero.hpp)
// carrying it open and shut:
//
//   under the top bar   a drop out of the strip's lower edge (`top`): square there, its far
//                       corners and the fillets that join it to the strip growing as it opens
//   fused to a bar      the same drop out of a side or bottom bar's inner edge (`bar`)
//   beside the islands  a detached card with all four corners (`sideLeft` / `sideRight`)
//
// Sheets (start, calendar, control, media, palette) take whichever the frame says. Cards
// (notifications, scratchpad, widgets, tray menu, screenshot menu) are always detached: beside
// the islands, a gap under the top bar, or beside a fused bar level with their button.
//
// A popout's config derives from PopoutFrame; the popout only says where along the top bar it
// sits (and, for a card, the y it aims at). Everything else is here.
#include <cstdint>
#include <optional>

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"

namespace stillwater::ui {

struct PopoutFrame {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;  // logical px
    double scale = 1.0;
    float z = 2.0f;        // the popout height (the plugin's heights)
    float radius = 18.0f;  // the theme's window radius: every popout's rounding
    float top = 34.0f;     // under the top bar: its lower edge; beside the islands: the card's top
    float below = 0;       // a strip along the top (a bar in two parts): no card goes over it
    float sideRight = -1;  // >= 0 (islands on the right): the card's right edge
    float sideLeft = -1;   // >= 0 (islands on the left): the card's left edge
    hero::BarEdge bar;     // a side or bottom bar (edge set): popouts fuse to its inner edge
    hero::Attach attach;   // what sheets emerge from (the bar, beside the islands their island)

    bool beside() const { return sideRight >= 0 || sideLeft >= 0; }  // a detached card by the islands
    bool fused() const { return bar.edge != hero::kEdgeNone; }        // out of a side / bottom bar
    // Where it is placed changed (the rest is the look).
    bool movedFrom(const PopoutFrame &o) const {
        return screenWidth != o.screenWidth || screenHeight != o.screenHeight || scale != o.scale || z != o.z || top != o.top || below != o.below ||
               sideRight != o.sideRight || sideLeft != o.sideLeft || !(bar == o.bar) || !(attach == o.attach);
    }
    PopoutFrame &frame() { return *this; }
    const PopoutFrame &frame() const { return *this; }
    bool operator==(const PopoutFrame &) const = default;
};

namespace frame {

// A sheet `w` x `h` (h: the height handed to the bar's placement: the canvas, or the box when a
// side bar centres it on its button). Under the top bar it sits at `underX`; beside the islands
// on their edge; fused, where hero::barPlace puts it. Over the bottom bar the canvas stands on
// the bar: `h` becomes the canvas's and `off` how far down in it the box (`boxH` tall) starts.
struct SheetPlace {
    float x = 0, y = 0, h = 0, off = 0;
};
SheetPlace sheetPlace(const PopoutFrame &f, float w, float h, float underX, float boxH);

// The sheet's hero: detached beside the islands, else a drop (fused to a bar when there is one),
// tinted with the bar's colour while the bar is translucent, else the window card's.
// `detachedTint`: a detached sheet's own tint instead of the window card (a transparent one when
// the sheet paints its card itself).
hero::Spec sheetSpec(const PopoutFrame &f, const ms_rect &panel, float boxH, std::optional<Rgba> detachedTint = {});
// The tint alone (a sheet that frames itself differently, e.g. the palette at the screen's top).
void sheetTint(hero::Spec &s, const PopoutFrame &f, std::optional<Rgba> detachedTint = {});

// The gap every card keeps off the screen's edges and off a fused bar.
inline constexpr float kCardGap = 8.f;

// A card `w` x `h`, kCardGap off the screen's edges: beside the islands on their edge at `besideY`,
// under the top bar at (`underX`, `underY`), or beside a fused bar level with the button it opens
// from (hero::barCard). Rounded to whole px.
ms_rect cardPlace(const PopoutFrame &f, float w, float h, const hero::Launch &l, float underX, float underY, float besideY);
// True when `l` came from a button (its rect is usable to aim at).
inline bool hasOrigin(const hero::Launch &l) { return l.hasOrigin && l.origin.w > 0 && l.origin.h > 0; }

// A card's hero: detached, the frame's rounding, morphing out of its button. `tinted`: filled
// like a sheet (the bar's colour on a translucent bar, else the card's); otherwise the card
// paints itself and the box needs no fill.
hero::Spec cardSpec(const PopoutFrame &f, const ms_rect &panel, bool tinted = false);

// A card's node: on the screen at `r`, the frame's rounding and height, its rim and shadow.
Node cardNode(const PopoutFrame &f, const ms_rect &r, uint32_t material);

}  // namespace frame
}  // namespace stillwater::ui
