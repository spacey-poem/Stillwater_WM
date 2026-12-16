// Effects on the content of a canvas: a glow and a shine, drawn by Skia
// where the content changes (a button that pulses, a badge that gleams).
//
// What depends on the scene stays the compositor's: drop shadows, the glass
// rim and its edge bloom (node_bloom animates that in the core, with no
// repaints). These are for light that belongs to the thing drawn.
#pragma once

#include "ui/kit/ui.hpp"

class SkRRect;

namespace stillwater::ui::kit::fx {

// A soft halo of `color` (its alpha the strength) `radius` px wide round `shape`,
// not over its inside (draw the fill after, or let `outsideOnly` cut it out).
// Keep the halo inside the canvas: it is clipped at its edge.
void glow(Ui &ui, const SkRRect &shape, Rgba color, float radius, bool outsideOnly = true);

// A specular band sweeping across `shape` as `t` goes 0..1, lit from the
// direction `toLight` (screen, y down; the compositor's light_params): the
// band lies across that direction and travels along it, added to what is
// there. `width`: the band's share of the shape's extent along the light.
void shine(Ui &ui, const SkRRect &shape, float t, Rgba color, float toLightX = 0.f, float toLightY = -1.f, float width = 0.35f);

}  // namespace stillwater::ui::kit::fx
