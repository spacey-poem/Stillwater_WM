#include "shell_ui/capture/shot_render.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::shot {

namespace {
std::vector<std::string> splitLines(const std::string &s) {
    std::vector<std::string> out;
    size_t from = 0;
    for (;;) {
        const size_t nl = s.find('\n', from);
        out.push_back(s.substr(from, nl == std::string::npos ? std::string::npos : nl - from));
        if (nl == std::string::npos) break;
        from = nl + 1;
    }
    return out;
}

void drawText(SkCanvas *c, const Annotation &a, const sk_sp<SkTypeface> &face) {
    if (a.text.empty() || a.pts.empty()) return;
    const SkFont f = textFont(face, a.size);
    const TextMetrics m = metrics(f);
    const std::vector<std::string> lines = splitLines(a.text);
    const float x = a.pts[0].x(), y = a.pts[0].y() + m.ascent;
    SkPaint halo;
    halo.setAntiAlias(true);
    halo.setColor(a.halo);
    halo.setAlphaf(0.55f);
    halo.setStyle(SkPaint::kStroke_Style);
    halo.setStrokeWidth(a.size / 6);
    halo.setStrokeJoin(SkPaint::kRound_Join);
    halo.setStrokeCap(SkPaint::kRound_Cap);
    SkPaint fill;
    fill.setAntiAlias(true);
    fill.setColor(a.color);
    for (size_t i = 0; i < lines.size(); ++i)
        c->drawSimpleText(lines[i].data(), lines[i].size(), SkTextEncoding::kUTF8, x, y + float(i) * m.spacing, f, halo);
    for (size_t i = 0; i < lines.size(); ++i)
        c->drawSimpleText(lines[i].data(), lines[i].size(), SkTextEncoding::kUTF8, x, y + float(i) * m.spacing, f, fill);
}
}  // namespace

SkColor haloFor(SkColor c) {
    const float l = (0.299f * SkColorGetR(c) + 0.587f * SkColorGetG(c) + 0.114f * SkColorGetB(c)) / 255.f;
    return l < 0.2f ? SK_ColorWHITE : SK_ColorBLACK;
}

SkFont textFont(const sk_sp<SkTypeface> &face, float size) {
    SkFont f(face, size);
    f.setSubpixel(true);
    f.setEdging(SkFont::Edging::kAntiAlias);
    f.setEmbolden(!face || face->fontStyle().weight() < 600);  // no bold face: a synthetic one
    return f;
}

TextMetrics metrics(const SkFont &f) {
    SkFontMetrics fm;
    const float spacing = f.getMetrics(&fm);
    return {-fm.fAscent, spacing};
}

float advance(const SkFont &f, const std::string &s) { return s.empty() ? 0.f : f.measureText(s.data(), s.size(), SkTextEncoding::kUTF8); }

void measure(Annotation &a, const sk_sp<SkTypeface> &face) {
    const SkFont f = textFont(face, a.size);
    const std::vector<std::string> lines = splitLines(a.text);
    float w = 0;
    for (const std::string &l : lines) w = std::max(w, advance(f, l));
    a.w = w;
    a.h = float(lines.size()) * metrics(f).spacing;
}

// ImageEditorView.qml's drawOne(): pen and highlighter paths (the highlighter at 0.4 with
// square caps), a rectangle's outline, an arrow with a filled head max(16, 5 * width) long.
void draw(SkCanvas *c, const Annotation &a, const sk_sp<SkTypeface> &face) {
    if (a.kind == Kind::Text) {
        drawText(c, a, face);
        return;
    }
    if (a.pts.size() < 2) return;
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(a.color);
    p.setStyle(SkPaint::kStroke_Style);
    p.setStrokeWidth(a.width);
    const SkPoint p0 = a.pts.front(), p1 = a.pts.back();
    switch (a.kind) {
    case Kind::Pen:
    case Kind::Highlighter: {
        if (a.kind == Kind::Highlighter) p.setAlphaf(0.4f);
        p.setStrokeCap(a.kind == Kind::Highlighter ? SkPaint::kSquare_Cap : SkPaint::kRound_Cap);
        p.setStrokeJoin(SkPaint::kRound_Join);
        SkPathBuilder b;
        b.moveTo(p0);
        for (size_t i = 1; i < a.pts.size(); ++i) b.lineTo(a.pts[i]);
        // A bare click is a dot: a zero-length line with round (or square) caps.
        if (a.pts.size() == 2 && p0 == p1) b.lineTo(p1.x() + 0.01f, p1.y());
        c->drawPath(b.detach(), p);
        break;
    }
    case Kind::Rect:
        p.setStrokeJoin(SkPaint::kMiter_Join);
        c->drawRect(SkRect::MakeLTRB(std::min(p0.x(), p1.x()), std::min(p0.y(), p1.y()), std::max(p0.x(), p1.x()), std::max(p0.y(), p1.y())), p);
        break;
    case Kind::Arrow: {
        const float dx = p1.x() - p0.x(), dy = p1.y() - p0.y();
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1) break;
        const float head = std::max(16.f, a.width * 5);
        const float ux = dx / len, uy = dy / len;
        const float bx = p1.x() - ux * head, by = p1.y() - uy * head;
        p.setStrokeCap(SkPaint::kRound_Cap);
        c->drawLine(p0.x(), p0.y(), bx, by, p);
        SkPathBuilder b;
        b.moveTo(p1);
        b.lineTo(bx - uy * head * 0.5f, by + ux * head * 0.5f);
        b.lineTo(bx + uy * head * 0.5f, by - ux * head * 0.5f);
        b.close();
        SkPaint f;
        f.setAntiAlias(true);
        f.setColor(a.color);
        c->drawPath(b.detach(), f);
        break;
    }
    case Kind::Text: break;
    }
}

sk_sp<SkImage> layer(const SkIRect &crop, const std::vector<Annotation> &annotations, const sk_sp<SkTypeface> &face, SkIRect &at) {
    SkRect all = SkRect::MakeEmpty();
    for (const Annotation &a : annotations) {
        if (a.pts.empty()) continue;
        SkRect r = SkRect::MakeXYWH(a.pts[0].x(), a.pts[0].y(), 0, 0);
        for (const SkPoint &p : a.pts) r = SkRect::MakeLTRB(std::min(r.left(), p.x()), std::min(r.top(), p.y()), std::max(r.right(), p.x()), std::max(r.bottom(), p.y()));
        if (a.kind == Kind::Text) r = SkRect::MakeLTRB(r.left(), r.top(), r.right() + a.w, r.bottom() + a.h);
        // Its strokes, an arrow's head, a halo and what a letter has past its place.
        const float more = a.kind == Kind::Text ? a.size : std::max(18.f, a.width * 5 + 2);
        r.outset(more, more);
        all = all.isEmpty() ? r : SkRect::MakeLTRB(std::min(all.left(), r.left()), std::min(all.top(), r.top()), std::max(all.right(), r.right()), std::max(all.bottom(), r.bottom()));
    }
    at = all.roundOut();
    if (all.isEmpty() || !at.intersect(crop)) return nullptr;
    sk_sp<SkSurface> s = SkSurfaces::Raster(SkImageInfo::Make(at.width(), at.height(), kRGBA_8888_SkColorType, kPremul_SkAlphaType), size_t(at.width()) * 4, nullptr);
    if (!s) return nullptr;
    SkCanvas *c = s->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    c->translate(-float(at.x()), -float(at.y()));
    for (const Annotation &a : annotations) draw(c, a, face);
    return s->makeImageSnapshot();
}

}  // namespace stillwater::ui::shot
