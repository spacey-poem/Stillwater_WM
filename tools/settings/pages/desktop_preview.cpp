#include "desktop_preview.hpp"

#include "lanes.hpp"
#include "util/tile_capacity.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkRRect.h>
#include <algorithm>
#include <cmath>

namespace settings {
using namespace stillwater::ui::kit;

namespace {
constexpr int kGap = 10;  // between tiles (the interface layer's, roles/capacity.cpp)

// One window, as the theme preview draws it, with only what its size has room for.
void miniWindow(Ui &ui, Box b, const palette::SchemeMap &m, bool dark, int number, float alpha) {
    const auto role = [&](const char *name, float a = 1.f) { return schemeRgba(m, name, a * alpha); };
    const float r = std::clamp(std::min(b.w, b.h) * 0.08f, 3.f, 8.f);
    fill(ui, b.moved(0, 1.5f), r, {0, 0, 0, (dark ? 0.34f : 0.16f) * alpha});
    fill(ui, b, r, role(dark ? "surfaceContainer" : "surfaceContainerLow"));
    const float pad = std::clamp(b.w * 0.04f, 3.f, 6.f), barH = std::clamp(b.h * 0.12f, 6.f, 12.f);
    const float side = b.w >= 90.f ? std::round(b.w * 0.26f) : 0.f;
    if (side > 0) {
        auto *c = ui.canvas();
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(b.sk(), r, r), true);
        fill(ui, {b.x, b.y, side, b.h}, 0, role("surface"));
        fill(ui, {b.x + side - 1.f, b.y, 1.f, b.h}, 0, role("outlineVariant", 0.5f));
        c->restore();
        fill(ui, {b.x + pad, b.y + pad, barH * 0.7f, barH * 0.7f}, barH * 0.22f, role("primary"));
        const float row = 7.f;
        for (int i = 0; i < 4; ++i) {
            const float y = b.y + pad + barH + 4.f + float(i) * row;
            if (y + 4.f > b.bottom() - pad) break;
            if (i == 0) fill(ui, {b.x + pad, y - 1.5f, side - 2 * pad, 6.f}, 3.f, role("secondaryContainer"));
            fill(ui, {b.x + pad + 3.f, y, (side - 2 * pad - 6.f) * (i % 2 ? 0.6f : 0.85f), 3.f}, 1.5f,
                 role(i == 0 ? "colorOnSecondaryContainer" : "colorOnSurfaceVariant", i == 0 ? 0.9f : 0.4f));
        }
    }
    const Box bar{b.x + side + pad, b.y + pad, b.w - side - 2 * pad, barH};
    fill(ui, bar, barH / 2, role(dark ? "surfaceContainerHigh" : "surfaceContainer"));
    const float dot = std::clamp(barH * 0.35f, 2.f, 4.f);
    fill(ui, {bar.x + barH * 0.5f, bar.cy() - dot / 2, bar.w * 0.36f, dot}, dot / 2, role("colorOnSurface", 0.55f));
    fill(ui, {bar.right() - barH * 0.5f - dot * 2.8f, bar.cy() - dot / 2, dot, dot}, dot / 2, role("primary"));
    fill(ui, {bar.right() - barH * 0.5f - dot, bar.cy() - dot / 2, dot, dot}, dot / 2, role("errorColor"));
    stroke(ui, b, r, 1.f, role("outlineVariant", 0.7f));
    // Which one it is, in the order they open.
    const float cx = bar.cx(), cy = (bar.bottom() + b.bottom()) / 2, room = std::min(bar.w, b.bottom() - bar.bottom());
    const float d = std::min(24.f, room - 4.f);
    if (d < 11.f) return;
    circle(ui, cx, cy, d / 2, role("primaryContainer"));
    const Font f{d * 0.52f, 600};
    text(ui, std::to_string(number), cx, midBaseline(ui, f, cy - d / 2, d), f, role("colorOnPrimaryContainer"), Align::Center);
}

// The bar, in the room it keeps from the windows.
void miniBar(Ui &ui, Box area, const DesktopPreview &d, float k, const palette::SchemeMap &m) {
    const int left = d.area.x, top = d.area.y, right = d.screenW - d.area.x - d.area.w, bottom = d.screenH - d.area.y - d.area.h;
    const int most = std::max({left, top, right, bottom});
    if (most < 24) return;  // only the windows' margin: no bar here
    const float in = 2.f, len = std::max(3.f, most * k - 2 * in);
    Box b = area.inset(in);
    const bool tall = most == left || most == right;
    if (tall) b.w = len, b.x = most == left ? area.x + in : area.right() - in - len;
    else b.h = len, b.y = most == top ? area.y + in : area.bottom() - in - len;
    auto piece = [&](float from, float to) {
        const Box p = tall ? Box{b.x, b.y + b.h * from, b.w, b.h * (to - from)} : Box{b.x + b.w * from, b.y, b.w * (to - from), b.h};
        fill(ui, p, std::min(3.f, len / 3), schemeRgba(m, "surface", 0.88f));
        fill(ui, tall ? Box{p.x + p.w * 0.3f, p.cy() - p.h * 0.2f, p.w * 0.4f, p.h * 0.4f} : Box{p.cx() - p.w * 0.2f, p.y + p.h * 0.3f, p.w * 0.4f, p.h * 0.4f},
             1.f, schemeRgba(m, "colorOnSurfaceVariant", 0.5f));
    };
    if (!d.barPieces) return piece(0.f, 1.f);
    piece(0.f, 0.14f);
    piece(0.42f, 0.58f);
    piece(0.93f, 1.f);
}
}  // namespace

std::vector<TileArea> previewTiles(const DesktopPreview &d) {
    namespace tiling = stillwater::tiling;
    namespace tiles = stillwater::tiles;
    tiling::Space s;  // as Interface::tileSpace
    s.area = {d.area.x, d.area.y, d.area.w, d.area.h};
    s.gap = kGap;
    s.rules.least = {tiles::kFitW - kGap, tiles::kFitH - kGap};
    s.rules.limit = std::max(1, d.windows);
    std::vector<TileArea> out;
    if (d.area.w <= 0 || d.area.h <= 0) return out;
    tiling::Lanes t;
    for (int i = 1; i <= d.windows && t.place(uint64_t(i), s); ++i) {}
    out.resize(size_t(t.count()));
    for (auto &[id, r] : t.layout(s)) out[size_t(id - 1)] = {r.x, r.y, r.w, r.h};
    return out;
}

void drawDesktopPreview(Ui &ui, const std::string &key, Box area, const DesktopPreview &d, const palette::SchemeMap &m, bool dark,
                        const sk_sp<SkImage> &wallpaper) {
    if (d.screenW <= 0 || d.screenH <= 0) return;
    const float k = area.w / float(d.screenW);
    auto *c = ui.canvas();
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(area.sk(), 10, 10), true);
    if (wallpaper && wallpaper->width() > 0 && wallpaper->height() > 0) {
        const float iw = float(wallpaper->width()), ih = float(wallpaper->height()), s = std::max(area.w / iw, area.h / ih);
        SkPaint paint;
        c->drawImageRect(wallpaper, SkRect::MakeXYWH(area.cx() - iw * s / 2, area.cy() - ih * s / 2, iw * s, ih * s),
                         SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
    } else {
        drawVividBackdrop(ui, area, m);
    }
    miniBar(ui, area, d, k, m);
    const auto tiles = previewTiles(d);
    for (int i = 0; i < stillwater::tiles::kMostTiles; ++i) {
        const std::string id = key + "/" + std::to_string(i);
        const bool on = size_t(i) < tiles.size();
        const float alpha = ui.ease(id + "#a", on ? 1.f : 0.f, "fade");
        if (!on && alpha <= 0.f) continue;
        // Moves to its new place; one that wasn't there comes up where it opens.
        const bool fresh = on && ui.memo(id).i[0] == 0;
        auto &was = ui.memo(id);
        if (on) was.f[0] = float(tiles[size_t(i)].x), was.f[1] = float(tiles[size_t(i)].y), was.f[2] = float(tiles[size_t(i)].w), was.f[3] = float(tiles[size_t(i)].h);
        was.i[0] = on;
        float at[4];
        for (int j = 0; j < 4; ++j) {
            const std::string ek = id + "#" + std::to_string(j);
            if (fresh) ui.snap(ek, was.f[j]);
            at[j] = ui.easeHero(ek, was.f[j]);
        }
        const Box b{area.x + at[0] * k, area.y + at[1] * k, at[2] * k, at[3] * k};
        miniWindow(ui, b.scaled(0.9f + 0.1f * alpha), m, dark, i + 1, alpha);
    }
    c->restore();
    stroke(ui, area, 10, 1.f, fade(ui.pal().outlineVariant, 0.8f));
}

}  // namespace settings
