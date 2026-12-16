// How a menu (or any card that pops up from a point) enters and leaves. Two styles:
//
//   Reveal (preferred)  as a window spawns or is restored: the card is revealed from the origin
//                       (the pointer, or the button it came from) as a rounded box growing from
//                       nothing to the whole card, with its shadow, while the content zooms from
//                       85% to 100% about the same point. Leaving runs it backwards into the point.
//   Pop                 fades in while growing from 85% to 100% about the origin; leaving fades
//                       out while shrinking back to 85%.
//
// Both draw the content at its settled size into a scaled layer (scaled_layer.hpp), so text stays
// as crisp and still as on the landed card. `t` is the progress, 0 (gone) to 1 (settled): give it
// the system's hero spring (Ui::easeHero) and keep drawing while it is above 0.
//
//   const auto m = kit::beginMenuMotion(ui, kit::MenuMotion::Reveal, box, radiusMd, {ox, oy}, t);
//   ...draw the card and its rows at 100%...
//   kit::endMenuMotion(ui, m);
//
// `box` is the settled card (local px), `radius` its corners; `origin` is clamped into it. With
// no box yet (the first frame of an open, before the card was placed) pass hasBox = false: at
// t ~ 0 nothing shows anyway. The shadow of the growing box is drawn here (outside the clip);
// `shadowAtRest` also draws the card's shadow once it has landed, for a card whose drawing has
// none of its own (menuCard draws its own: leave it false). Hit regions stay where the settled
// card puts them.
#pragma once

#include "ui/kit/controls.hpp"
#include "ui/kit/fx.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/scaled_layer.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkRRect.h"

#include <algorithm>

namespace stillwater::ui::kit {

enum class MenuMotion { Reveal, Pop };

struct MenuMotionState {
    int count = 0;         // to restore to
    bool revealing = false;
    SkRRect edge;          // the revealed box (Reveal, mid-way)
};

inline MenuMotionState beginMenuMotion(Ui &ui, MenuMotion style, Box box, float radius, SkPoint origin, float t,
                                       bool hasBox = true, bool shadowAtRest = false) {
    SkCanvas *c = ui.canvas();
    t = std::clamp(t, 0.f, 1.f);
    const float k = 0.85f + 0.15f * t;
    const SkRect card = box.sk();
    const float ox = hasBox ? std::clamp(origin.x(), card.fLeft, card.fRight) : origin.x();
    const float oy = hasBox ? std::clamp(origin.y(), card.fTop, card.fBottom) : origin.y();
    const SkRect bounds = card.makeOutset(48.f, 48.f);  // the card and its shadow

    MenuMotionState s;
    if (style == MenuMotion::Pop) {
        s.count = saveScaledLayer(c, hasBox ? &bounds : nullptr, ox, oy, k, t);
        return s;
    }
    s.count = saveScaledLayer(c, hasBox ? &bounds : nullptr, ox, oy, k, 1.f);
    if (t >= 0.999f) {  // landed: the card as it is
        if (shadowAtRest && hasBox)
            fx::glow(ui, SkRRect::MakeRectXY(card, radius, radius), Rgba{0.f, 0.f, 0.f, 0.28f}, 14.f);
        return s;
    }
    if (!hasBox) {
        c->clipRect(SkRect::MakeEmpty());
        return s;
    }
    // The box grows from the origin point to the card, its corners never rounder than it is.
    const SkRect r = SkRect::MakeLTRB(ox + (card.fLeft - ox) * t, oy + (card.fTop - oy) * t,
                                      ox + (card.fRight - ox) * t, oy + (card.fBottom - oy) * t);
    const float rad = std::min({radius, r.width() / 2.f, r.height() / 2.f});
    s.edge = SkRRect::MakeRectXY(r, rad, rad);
    s.revealing = true;
    // The shadow of the revealed box (a card's own, drawn at the full card, is clipped away).
    fx::glow(ui, s.edge, Rgba{0.f, 0.f, 0.f, 0.28f * t}, 14.f);
    c->save();
    c->clipRRect(s.edge, true);
    return s;
}

inline void endMenuMotion(Ui &ui, const MenuMotionState &s) {
    SkCanvas *c = ui.canvas();
    if (s.revealing) {
        c->restore();  // the reveal's clip
        // The card's outline rides the revealed box's edge.
        const SkRect r = s.edge.rect();
        stroke(ui, Box{r.fLeft, r.fTop, r.width(), r.height()}, s.edge.getSimpleRadii().fX, 1.f,
               fade(ui.pal().outlineVariant, 0.45f));
    }
    c->restoreToCount(s.count);
}

}  // namespace stillwater::ui::kit
