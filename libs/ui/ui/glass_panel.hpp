// Glass an app draws over its own pixels (a viewer's floating toolbar, say): the compositor's
// glass can't be had there, its boxes are only square-cornered window parts. What is under the
// panel on the canvas is blurred and read bent inward near the edge by the theme's lens (the
// compositor's lens, same band, bend, curve and RGB split: Settings > Windows > Glass lens), then
// tinted and given a ring lit from above, as tools/fusion-lab draws the bar's glass.
#pragma once

#include "ui/bar_theme.hpp"

#include "include/core/SkRRect.h"

class SkCanvas;

namespace stillwater::ui {

struct GlassPanel {
    float opacity = 1.f;            // the whole panel, faded in over what is under it
    float blur = 10.f;              // blur sigma, canvas px
    float tint = 0.35f;             // the theme's surface over the blurred, bent backdrop (mode-aware)
    float ring = 1.f;               // the ring's width, canvas px (0: none); lit only by the theme's bloom
    float chroma = 1.f;             // saturation multiplier to keep colors rich (1: unchanged)
    float brightness = 0.f;         // screen-style luminance lift (0..1) so dark backdrops stay readable
};

// Over `rr` on `canvas` (its current transform: the lens's px scale with it).
void drawGlassPanel(SkCanvas *canvas, const SkRRect &rr, const Theme &theme, const GlassPanel &style = {});

}  // namespace stillwater::ui
