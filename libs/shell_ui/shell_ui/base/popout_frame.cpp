#include "shell_ui/base/popout_frame.hpp"

#include "ui/kit/palette.hpp"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::frame {

namespace {
// Beside the islands, a sheet's gap off its island (the water reveal's: it never touches it).
constexpr float kIslandGap = 10.f;

// Beside the islands: a card of its own, up in place out of water (shell_ui/bar/water.hpp), not out of its
// island nor out of the bar: nothing to fuse with, nothing to break out of.
void water(hero::Spec &s, const PopoutFrame &f) {
    if (!f.beside()) return;
    s.water.on = true;
    s.water.scale = float(f.scale);
    s.water.z = f.z;
    const Rgba c = f.theme.windowCard();
    s.water.tint[0] = s.fill[3] > 0.f ? s.fill[0] : c.r;
    s.water.tint[1] = s.fill[3] > 0.f ? s.fill[1] : c.g;
    s.water.tint[2] = s.fill[3] > 0.f ? s.fill[2] : c.b;
    s.water.glass = true;  // (beside the islands every popout's node has glass: Interface::popoutGlass)
    const bool left = f.sideLeft >= 0;
    s.water.clipSide = left ? 2 : 1;
    if (f.attach.node && f.attach.w > 0 && f.attach.h > 0) {
        s.water.from[0] = f.attach.x + f.attach.w * 0.5f;
        s.water.from[1] = f.attach.y + f.attach.h * 0.5f;
        s.water.clipX = left ? f.attach.x + f.attach.w : f.attach.x;
    } else {
        s.water.clipX = left ? f.sideLeft - kIslandGap * 0.5f : f.sideRight + kIslandGap * 0.5f;
    }
    s.detached = true;
    s.island = false;
    s.edge = hero::kEdgeNone;
    s.attach = {};
}
}  // namespace

SheetPlace sheetPlace(const PopoutFrame &f, float w, float h, float underX, float boxH) {
    SheetPlace p;
    p.h = h;
    p.x = std::max(0.f, std::round(f.sideLeft >= 0 ? f.sideLeft : f.sideRight >= 0 ? f.sideRight - w : underX));
    p.y = f.top;
    // Beside the islands, by its island: off its inner side by the gap (it comes up out of water there).
    if (f.beside() && f.attach.node) p.x = f.sideLeft >= 0 ? f.attach.x + f.attach.w + kIslandGap : f.attach.x - w - kIslandGap;
    if (f.fused()) {
        const ms_rect r = hero::barPlace(f.bar, w, h, f.screenWidth, f.screenHeight);
        p.x = float(r.x), p.y = float(r.y);
        if (f.bar.edge == hero::kEdgeBottom) {
            p.h = float(r.h);
            p.off = std::max(0.f, p.h - std::ceil(boxH));
        }
    }
    return p;
}

void sheetTint(hero::Spec &s, const PopoutFrame &f, std::optional<Rgba> detachedTint) {
    // The theme's, not a frame's palette: a popout's kit palette is only set by its first paint,
    // after the sheet starts.
    if (!(s.detached && detachedTint)) return hero::barFill(f.theme, s.fill);  // the bar's material
    const Rgba c = *detachedTint;
    s.fill[0] = c.r, s.fill[1] = c.g, s.fill[2] = c.b, s.fill[3] = c.a * hero::cardAlpha(f.theme);
}

hero::Spec sheetSpec(const PopoutFrame &f, const ms_rect &panel, float boxH, std::optional<Rgba> detachedTint) {
    hero::Spec s;
    s.panel = panel;
    s.radius = f.radius;
    s.strip = f.top;
    s.boxH = boxH;
    s.detached = f.beside();
    hero::fuse(s, f.bar);  // out of a side or bottom bar, in its colour
    sheetTint(s, f, detachedTint);
    s.attach = f.attach;
    water(s, f);
    return s;
}

ms_rect cardPlace(const PopoutFrame &f, float w, float h, const hero::Launch &l, float underX, float underY, float besideY) {
    const float gap = kCardGap;
    const float W = float(f.screenWidth > 0 ? f.screenWidth : 1920), H = float(f.screenHeight > 0 ? f.screenHeight : 1080);
    if (f.fused()) return hero::barCard(f.bar, gap, hasOrigin(l) ? l.origin : ms_rect{}, w, h, int32_t(W), int32_t(H));
    float x = underX, y = underY;
    if (f.sideLeft >= 0) x = f.sideLeft, y = besideY;
    else if (f.sideRight >= 0) x = f.sideRight - w, y = besideY;
    else if (hasOrigin(l) && underY + h > H - gap && float(l.origin.y) - gap - h >= f.below + gap) y = float(l.origin.y) - gap - h;  // no room under its button: over it
    x = std::round(std::clamp(x, gap, std::max(gap, W - w - gap)));
    const float least = f.below + gap;
    y = std::round(std::clamp(y, least, std::max(least, H - h - gap)));
    return {int32_t(x), int32_t(y), int32_t(std::lround(w)), int32_t(std::lround(h))};
}

hero::Spec cardSpec(const PopoutFrame &f, const ms_rect &panel, bool tinted) {
    hero::Spec s;
    s.panel = panel;
    s.radius = f.radius;
    s.detached = true;
    s.attach = f.attach;  // the bar it breaks out of (hero::Sheet: with its button, on a core that can)
    if (tinted) {
        // A card on a translucent bar's screen takes the bar's colour too (one surface).
        hero::barFill(f.theme, s.fill);
    }
    water(s, f);
    return s;
}

Node cardNode(const PopoutFrame &f, const ms_rect &r, uint32_t material) {
    return Node().screen().rect(r.x, r.y, r.w, r.h).radius(f.radius).z(f.z).material(material).rim(true).shadow(true).catchPointer(true).opacity(1.f).instant();
}

}  // namespace stillwater::ui::frame
