#include "ui/kit/fx.hpp"

#include <algorithm>
#include <cmath>

#include "include/core/SkBlendMode.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkGradient.h"
#include "ui/draw_util.hpp"

namespace stillwater::ui::kit::fx {

void glow(Ui &ui, const SkRRect &shape, Rgba color, float radius, bool outsideOnly) {
    if (color.a <= 0.002f || radius <= 0.1f) return;
    SkCanvas *c = ui.canvas();
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor4f(sk(color));
    // Skia's blur sigma is about half the visible reach.
    p.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, radius / 2.f));
    c->save();
    if (outsideOnly) c->clipRRect(shape, SkClipOp::kDifference, true);
    c->drawRRect(shape, p);
    c->restore();
}

void shine(Ui &ui, const SkRRect &shape, float t, Rgba color, float toLightX, float toLightY, float width) {
    if (color.a <= 0.002f || t <= 0.f || t >= 1.f) return;
    float len = std::hypot(toLightX, toLightY);
    if (len < 1e-4f) toLightX = 0, toLightY = -1, len = 1;
    const float dx = toLightX / len, dy = toLightY / len;
    const SkRect b = shape.rect();
    // The shape's extent along the light, and the band's centre on it.
    const float extent = std::fabs(dx) * b.width() + std::fabs(dy) * b.height();
    const float half = std::max(extent * width, 1.f) / 2.f;
    // It travels from the far side toward the light; t = 0 and 1 are fully outside.
    const float along = (t - 0.5f) * (extent + 2 * half);
    const float cx = b.centerX() + dx * along, cy = b.centerY() + dy * along;
    const SkPoint pts[2] = {{cx - dx * half, cy - dy * half}, {cx + dx * half, cy + dy * half}};
    // Fades in and out at the ends of its run so it never pops.
    const float env = std::sin(t * 3.14159265f);
    const SkColor4f mid = sk({color.r, color.g, color.b, color.a * env});
    const SkColor4f cols[3] = {{mid.fR, mid.fG, mid.fB, 0.f}, mid, {mid.fR, mid.fG, mid.fB, 0.f}};
    const float pos[3] = {0.f, 0.5f, 1.f};
    SkPaint p;
    p.setAntiAlias(true);
    p.setBlendMode(SkBlendMode::kPlus);
    p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {})));
    SkCanvas *c = ui.canvas();
    c->save();
    c->clipRRect(shape, true);
    c->drawPaint(p);
    c->restore();
}

}  // namespace stillwater::ui::kit::fx
