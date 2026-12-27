#include "ui/kit/menu.hpp"

#include <algorithm>

#include <include/core/SkCanvas.h>
#include <include/core/SkRRect.h>

#include "ui/kit/fx.hpp"
#include "ui/kit/paint.hpp"

namespace stillwater::ui::kit {

namespace {
constexpr float kPadX = 10.f;       // the bubble's room round the text
constexpr float kEdge = 4.f;        // kept from the canvas edge
constexpr float kOpenMs = 110.f, kCloseMs = 80.f;
}  // namespace

void menuCard(Ui &ui, const std::string &id, Box b, float radius) {
    const Palette &P = ui.pal();
    fx::glow(ui, SkRRect::MakeRectXY(b.sk(), radius, radius), Rgba{0.f, 0.f, 0.f, 0.28f}, 14.f);
    fill(ui, b, radius, P.surfaceContainer);
    stroke(ui, b, radius, 1.f, fade(P.outlineVariant, 0.45f));
    ui.hit(id, b, 0, kNoHover | kWheel);
}

bool unfurl(Ui &ui, const std::string &id, const std::string &str, Box slot, Font font) {
    if (str.empty()) return false;
    const float full = textWidth(ui, str, font);
    const bool cut = full > slot.w + 0.5f;
    const bool over = ui.hovered(id) || ui.ringed(id);
    // Open while the pointer (or the keyboard) is on the region and the text is cut; closing keeps drawing until it is gone.
    const float a = ui.easeLinear("unfurl#" + id, cut && over ? 1.f : 0.f, cut && over ? kOpenMs : kCloseMs);
    if (a <= 0.001f || !cut) return false;

    const SkPoint o = ui.origin();            // later() draws in canvas px
    const float sx = slot.x + o.x(), sy = slot.y + o.y();
    const float h = slot.h + 4.f, y = sy - 2.f;
    const float bw = full + 2 * kPadX;
    const float limit = ui.width() - kEdge;
    // Rightwards from where the text starts; leftwards from where its slot ends when there's no room.
    const bool right = sx - kPadX + bw <= limit;
    float fx0 = right ? sx - kPadX : sx + slot.w + kPadX - bw;
    float fw = bw;
    if (fx0 < kEdge) { fx0 = kEdge; fw = std::min(bw, limit - kEdge); }  // too wide for the canvas: elided
    const Box start{sx - kPadX, y, slot.w + 2 * kPadX, h};
    const Box now{start.x + (fx0 - start.x) * a, y, start.w + (fw - start.w) * a, h};
    const float textX0 = sx, textX1 = fx0 + kPadX;
    const float tx = textX0 + (textX1 - textX0) * a;
    const float alpha = std::min(1.f, a * 1.6f);
    const Palette P = ui.pal();
    const Font f = font;
    const std::string shown = fw < bw ? elided(ui, str, f, fw - 2 * kPadX) : str;

    ui.later([&ui, P, now, tx, y, h, alpha, f, shown] {
        const float r = radiusSm + 2.f;
        const SkRRect rr = SkRRect::MakeRectXY(now.sk(), r, r);
        // The shadow lands on the menu too: this is drawn over everything.
        fx::glow(ui, rr, Rgba{0.f, 0.f, 0.f, 0.38f * alpha}, 12.f);
        fill(ui, now, r, fade(P.inverseSurface, alpha));
        SkCanvas *c = ui.canvas();
        c->save();
        c->clipRRect(rr, true);
        text(ui, shown, tx, midBaseline(ui, f, y, h), f, fade(P.inverseOnSurface, alpha));
        c->restore();
    });
    return true;
}

Box menuRow(Ui &ui, Box b, const MenuItem &it, float radius, float leftPadding) {
    const Box slot = listRow(ui, it.id, b, {
        .icon = it.icon,
        .text = it.label,
        .trailingText = it.shortcut,
        .trailingIcon = it.checked ? "check" : "",
        .checked = it.checked,
        .destructive = it.destructive,
        .radius = radius,
        .leftPadding = leftPadding,
        .flags = kClick,
    });
    (void)slot;
    if (ui.access()) {
        Access a;
        a.role = it.checked ? Role::CheckItem : Role::MenuItem;
        a.name = it.label;
        a.description = it.shortcut;
        a.states = accIf(it.checked, kAccCheckable | kAccChecked);
        ui.describe(it.id, b, std::move(a));
    }
    // Where listRow put the label (kept in step with it)
    float x = b.x + leftPadding, right = b.right() - space3;
    if (!it.checked) {} else right -= 20 + space3;
    if (!it.shortcut.empty()) right -= textWidth(ui, it.shortcut, type::labelMedium) + space3;
    if (!it.icon.empty()) x += 20 + space3;
    unfurl(ui, it.id, it.label, {x, b.y, std::max(0.f, right - x), b.h});
    return b;
}

}  // namespace stillwater::ui::kit
