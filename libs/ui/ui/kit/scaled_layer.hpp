// A grow / shrink animation drawn the way a browser animates a CSS transform: what follows
// is drawn at its settled (100%) size into a layer, crisp and hinted exactly as when it has
// landed, and the layer's pixels are then scaled about (ox, oy) and faded as one picture.
//
// Scaling the canvas instead re-rasterizes every frame at a new size: each glyph's shape
// and its position are snapped to the pixel grid separately (subpixel steps along x, whole
// pixels along y), so text crawls and jitters against the rest of the drawing.
//
//   const int n = kit::saveScaledLayer(c, &bounds, ox, oy, k, alpha);
//   ...draw at 100%...
//   c->restoreToCount(n);
//
// `bounds` (local coordinates; nullptr = the clip) is what the drawing covers at 100%, its
// shadow included; a tighter one keeps the layer small. Hit regions are unaffected: they
// stay where the settled drawing puts them.
#pragma once

#include "include/core/SkCanvas.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/effects/SkImageFilters.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::kit {

inline int saveScaledLayer(SkCanvas *c, const SkRect *bounds, float ox, float oy, float k, float alpha) {
    SkPaint p;
    p.setAlphaf(std::clamp(alpha, 0.f, 1.f));
    if (std::fabs(k - 1.f) > 1e-4f) {
        // The filter's matrix is in local coordinates (before the canvas's own output scale).
        SkMatrix m = SkMatrix::Translate(ox, oy);
        m.preScale(k, k);
        m.preTranslate(-ox, -oy);
        p.setImageFilter(SkImageFilters::MatrixTransform(m, SkSamplingOptions(SkFilterMode::kLinear), nullptr));
    }
    return c->saveLayer(SkCanvas::SaveLayerRec(bounds, &p));
}

}  // namespace stillwater::ui::kit
