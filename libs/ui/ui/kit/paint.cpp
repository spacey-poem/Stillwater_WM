#include "ui/kit/paint.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/icon.hpp"

#include "ui/draw_util.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkTextBlob.h"
#include "include/effects/SkGradient.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace stillwater::ui::kit {

SkFont skFont(Gpu &gpu, Font f, bool smooth) {
    SkFont font(gpu.ui(f.weight), f.size);
    font.setSubpixel(true);
    // Text over glass is grayscale (LCD coverage needs the final background,
    // which the compositor blends later). Slight hinting snaps stems to the
    // pixel rows only, so small sizes stay crisp where baselines are snapped.
    font.setHinting(smooth ? SkFontHinting::kNone : SkFontHinting::kSlight);
    font.setLinearMetrics(smooth);
    font.setEdging(SkFont::Edging::kAntiAlias);
    return font;
}

namespace {
SkFont skFont(Ui &ui, Font f) { return kit::skFont(ui.gpu(), f, ui.smoothText()); }
}  // namespace

SkMatrix deviceMatrix(Ui &ui) {
    SkMatrix m = ui.canvas()->getTotalMatrix();
    if (ui.pixelScale() != 1.f) m.postScale(ui.pixelScale(), ui.pixelScale());
    return m;
}

namespace {
// A logical y on the device pixel grid (the canvas carries the output scale).
float snapY(Ui &ui, float y) {
    const SkMatrix m = deviceMatrix(ui);
    const float s = m.getScaleY(), ty = m.getTranslateY();
    if (ui.smoothText() || s <= 0 || m.getSkewX() != 0 || m.getSkewY() != 0) return y;
    return (std::round(ty + y * s) - ty) / s;
}
SkPaint paintOf(Rgba c) {
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor4f(sk(c));
    return p;
}
}  // namespace

float pixelOffset(Ui &ui, float v) {
    if (!ui.canvas()) return v;
    const SkMatrix m = deviceMatrix(ui);
    const float s = m.getScaleY();
    if (s <= 0 || m.getSkewX() != 0 || m.getSkewY() != 0) return v;
    return std::round(v * s) / s;
}

SkPoint devicePoint(Ui &ui, float x, float y) {
    if (!ui.canvas()) return {x, y};
    const SkMatrix m = deviceMatrix(ui);
    const float sx = m.getScaleX(), sy = m.getScaleY();
    if (sx <= 0 || sy <= 0 || m.getSkewX() != 0 || m.getSkewY() != 0) return {x, y};
    const float tx = m.getTranslateX(), ty = m.getTranslateY();
    return {(std::round(tx + x * sx) - tx) / sx, (std::round(ty + y * sy) - ty) / sy};
}

std::string clockSpan(double seconds) {
    const int t = int(std::max(0.0, seconds));
    char b[24];
    if (t >= 3600) std::snprintf(b, sizeof b, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else std::snprintf(b, sizeof b, "%d:%02d", t / 60, t % 60);
    return b;
}

float textWidth(Ui &ui, const std::string &s, Font f) {
    if (s.empty()) return 0.f;
    return ui.gpu().shapeText(s, skFont(ui, f)).advance;
}

void text(Ui &ui, const std::string &s, float x, float baseline, Font f, Rgba color, Align align) {
    if (s.empty() || color.a <= 0.002f) return;
    align = resolveAlign(align);
    const SkFont font = skFont(ui, f);
    auto shaped = ui.gpu().shapeText(s, font);
    if (!shaped.blob) return;
    if (align != Align::Left) {
        x -= align == Align::Center ? shaped.advance / 2.f : shaped.advance;
    }
    ui.canvas()->drawTextBlob(shaped.blob, x, snapY(ui, baseline), paintOf(color));
    if (ui.access() && color.a > 0.05f) ui.noteText(s, x, baseline, shaped.advance, f.size);
}

float lineHeight(Ui &ui, Font f) {
    SkFontMetrics fm;
    skFont(ui, f).getMetrics(&fm);
    return std::ceil(fm.fDescent - fm.fAscent);
}

float midBaseline(Ui &ui, Font f, float y, float h) {
    SkFontMetrics fm;
    skFont(ui, f).getMetrics(&fm);
    const float cap = fm.fCapHeight > 0 ? fm.fCapHeight : -fm.fAscent * 0.7f;
    return y + h / 2 + cap / 2;
}

void label(Ui &ui, const std::string &s, Box b, Font f, Rgba color, Align align) {
    align = resolveAlign(align);
    const std::string e = elided(ui, s, f, b.w);
    const float x = align == Align::Left ? b.x : align == Align::Center ? b.cx() : b.right();
    text(ui, e, x, midBaseline(ui, f, b.y, b.h), f, color, align);
}

std::string elided(Ui &ui, const std::string &s, Font f, float maxW) {
    const SkFont font = skFont(ui, f);
    if (!ui.access()) return ui.gpu().elide(s, font, maxW);
    std::string cut = ui.gpu().elide(s, font, maxW);
    ui.noteCut(cut, s);
    return cut;
}

std::vector<std::string> wrap(Ui &ui, const std::string &s, Font f, float maxW, int maxLines) {
    return ui.gpu().wrap(s, skFont(ui, f), maxW, maxLines);
}

float lines(Ui &ui, const std::vector<std::string> &ls, float x, float firstBaseline, float lineHeight, Font f, Rgba color, Align align) {
    float b = firstBaseline;
    for (const std::string &l : ls) {
        text(ui, l, x, b, f, color, align);
        b += lineHeight;
    }
    return b - lineHeight;
}

void glyph(Ui &ui, const std::string &name, float cx, float cy, float size, Rgba color, float fill, int weight, float rotation, float scale) {
    if (name.empty() || color.a <= 0.002f || scale <= 0.001f) return;
    if (ui.access()) ui.noteGlyph(name, cx, cy, size);
    if (name.front() == '/') {
        // A picture instead of a glyph (a plugin package's own icon, resolved to a file by its
        // host): drawn in its own colours, fitted to the glyph's box, only the alpha taken.
        const float sz = size * scale;
        const float dev = std::max(1.f, std::abs(deviceMatrix(ui).getScaleX()));
        const int px = std::clamp(int(std::ceil(sz * dev / 16.f)) * 16, 16, 256);  // a few sizes, cached
        sk_sp<SkImage> img = iconImage(name, px);
        if (!img || img->width() <= 0 || img->height() <= 0) return;
        const float k = std::min(sz / float(img->width()), sz / float(img->height()));
        const float w = float(img->width()) * k, h = float(img->height()) * k;
        SkPaint p;
        p.setAlphaf(std::clamp(color.a, 0.f, 1.f));
        SkCanvas *c = ui.canvas();
        c->save();
        c->translate(cx, cy);
        if (rotation != 0) c->rotate(rotation);
        c->drawImageRect(img, SkRect::MakeXYWH(-w / 2, -h / 2, w, h), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p);
        c->restore();
        return;
    }
    if (name == "playing_eq" || name == "equalizer_anim") {
        const float sz = size * scale;
        drawPlayingBars(ui, Box{cx - sz * 0.5f, cy - sz * 0.5f, sz, sz}, color, true);
        return;
    }
    if (name == "playing_eq_paused") {
        const float sz = size * scale;
        drawPlayingBars(ui, Box{cx - sz * 0.5f, cy - sz * 0.5f, sz, sz}, color, false);
        return;
    }
    if (name == "tailscale") {
        // Tailscale's mark, as the notification strip draws it: a 3x3 of dots, the lit ones solid.
        static const bool on[9] = {false, false, false, true, true, true, false, true, false};
        const float sz = size * 0.83f * scale, dot = sz * 0.24f, gap = (sz - 3 * dot) / 2;
        for (int k = 0; k < 9; ++k)
            kit::fill(ui, Box{cx - sz / 2 + float(k % 3) * (dot + gap), cy - sz / 2 + float(k / 3) * (dot + gap), dot, dot}, dot / 2,
                 Rgba{color.r, color.g, color.b, color.a * (on[k] ? 1.f : 0.3f)});
        return;
    }
    SkFont font(ui.gpu().icons(fill, float(weight)), size);
    font.setSubpixel(true);
    font.setEdging(SkFont::Edging::kAntiAlias);
    sk_sp<SkTextBlob> blob = ui.gpu().icon(name, font);
    if (!blob) return;
    // The icon font's em box is not centred on the baseline: place the glyph by
    // where a symmetric reference glyph ("circle") really lands, as the top bar does.
    float dy = size / 2;
    if (sk_sp<SkTextBlob> ref = ui.gpu().icon("circle", font)) dy = -ref->bounds().centerY();
    SkCanvas *c = ui.canvas();
    const bool transformed = rotation != 0 || scale != 1;
    if (transformed) {
        c->save();
        c->translate(cx, cy);
        c->rotate(rotation);
        c->scale(scale, scale);
        c->drawTextBlob(blob, -size / 2, dy, paintOf(color));
        c->restore();
    } else {
        c->drawTextBlob(blob, cx - size / 2, snapY(ui, cy + dy), paintOf(color));
    }
}

void fill(Ui &ui, Box b, float radius, Rgba color) {
    if (color.a <= 0.002f || b.w <= 0 || b.h <= 0) return;
    const float r = std::max(0.f, std::min(radius, std::min(b.w, b.h) / 2));
    ui.canvas()->drawRRect(SkRRect::MakeRectXY(b.sk(), r, r), paintOf(color));
}

void stroke(Ui &ui, Box b, float radius, float width, Rgba color) {
    if (color.a <= 0.002f || width <= 0 || b.w <= 0 || b.h <= 0) return;
    SkPaint p = paintOf(color);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(width);
    const float in = width / 2;  // inside the box, as a Rectangle's border
    const Box i = b.inset(in);
    const float r = std::max(0.f, std::min(radius - in, std::min(i.w, i.h) / 2));
    ui.canvas()->drawRRect(SkRRect::MakeRectXY(i.sk(), r, r), p);
}

void lightEdge(Ui &ui, Box b, float radius, Rgba color) {
    if (color.a <= 0.002f || b.w <= 1 || b.h <= 1) return;
    const Box i = b.inset(0.5f);
    const float r = std::max(0.f, std::min(radius - 0.5f, std::min(i.w, i.h) / 2));
    const SkPoint pts[2] = {{0, b.y}, {0, b.bottom()}};
    const auto at = [&](float k) { return SkColor4f{color.r, color.g, color.b, color.a * k}; };
    const SkColor4f cols[] = {at(1), at(0.35f), at(0.15f), at(0.4f)};
    const float pos[] = {0, 0.3f, 0.7f, 1};
    SkPaint p;
    p.setAntiAlias(true);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(1);
    p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {})));
    ui.canvas()->drawRRect(SkRRect::MakeRectXY(i.sk(), r, r), p);
}

void rect(Ui &ui, Box b, float radius, Rgba color, float border, Rgba borderColor) {
    fill(ui, b, radius, color);
    if (border > 0) stroke(ui, b, radius, border, borderColor);
}

void circle(Ui &ui, float cx, float cy, float r, Rgba color) {
    if (color.a <= 0.002f || r <= 0) return;
    ui.canvas()->drawCircle(cx, cy, r, paintOf(color));
}

}  // namespace stillwater::ui::kit
