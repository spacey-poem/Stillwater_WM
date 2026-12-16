#include "ui/shot_render.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/encode/SkPngEncoder.h"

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

sk_sp<SkImage> flatten(const sk_sp<SkImage> &image, const SkIRect &crop, const std::vector<Annotation> &annotations, const sk_sp<SkTypeface> &face) {
    if (!image) return nullptr;
    SkIRect r = crop;
    if (r.isEmpty() || !r.intersect(SkIRect::MakeWH(image->width(), image->height()))) r = SkIRect::MakeWH(image->width(), image->height());
    sk_sp<SkSurface> s = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(r.width(), r.height()));
    if (!s) return nullptr;
    SkCanvas *c = s->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    c->translate(-float(r.x()), -float(r.y()));
    c->drawImage(image, 0, 0);
    for (const Annotation &a : annotations) draw(c, a, face);
    return s->makeImageSnapshot();
}

std::string encodePng(const sk_sp<SkImage> &image) {
    if (!image) return {};
    SkPixmap pm;
    sk_sp<SkImage> raster = image->makeRasterImage(nullptr);
    if (!raster || !raster->peekPixels(&pm)) return {};
    SkDynamicMemoryWStream out;
    SkPngEncoder::Options o;
    o.fZLibLevel = 4;  // quick: a screen is large, a few percent of size isn't worth the wait
    if (!SkPngEncoder::Encode(&out, pm, o)) return {};
    sk_sp<SkData> d = out.detachAsData();
    return std::string(static_cast<const char *>(d->data()), d->size());
}

sk_sp<SkImage> prepareForOcr(const sk_sp<SkImage> &image, double imageScale, const SkIRect &crop, int &psm) {
    psm = 3;
    if (!image) return nullptr;
    SkIRect r = crop;
    if (r.isEmpty() || !r.intersect(SkIRect::MakeWH(image->width(), image->height()))) r = SkIRect::MakeWH(image->width(), image->height());
    const double scale = std::max(0.1, imageScale);
    double factor = std::clamp(3.0 / scale, 1.0, 4.0);
    const int longest = std::max(r.width(), r.height());
    if (longest * factor > 8000) factor = std::max(1.0, 8000.0 / longest);
    const int w = int(std::lround(r.width() * factor)), h = int(std::lround(r.height() * factor));
    sk_sp<SkSurface> s = SkSurfaces::Raster(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
    if (!s) return nullptr;
    SkCanvas *c = s->getCanvas();
    c->clear(SK_ColorWHITE);
    c->drawImageRect(image, SkRect::Make(r), SkRect::MakeWH(float(w), float(h)), SkSamplingOptions(SkCubicResampler::Mitchell()), nullptr,
                     SkCanvas::kStrict_SrcRectConstraint);
    SkPixmap pm;
    if (!s->peekPixels(&pm)) return nullptr;
    // Gray (Rec. 601 luma), then inverted if the background is dark: tesseract wants dark on light.
    uint64_t sum = 0;
    for (int y = 0; y < h; ++y) {
        uint8_t *row = static_cast<uint8_t *>(pm.writable_addr(0, y));
        for (int x = 0; x < w; ++x) {
            uint8_t *px = row + 4 * x;
            const uint8_t l = uint8_t((299 * px[0] + 587 * px[1] + 114 * px[2]) / 1000);
            px[0] = px[1] = px[2] = l, px[3] = 255;
            sum += l;
        }
    }
    const uint64_t n = uint64_t(w) * uint64_t(h);
    if (n > 0 && sum / n < 128)
        for (int y = 0; y < h; ++y) {
            uint8_t *row = static_cast<uint8_t *>(pm.writable_addr(0, y));
            for (int x = 0; x < w; ++x) row[4 * x] = row[4 * x + 1] = row[4 * x + 2] = uint8_t(255 - row[4 * x]);
        }
    psm = r.height() / scale <= 40.0 ? 7 : 3;
    return s->makeImageSnapshot();
}

}  // namespace stillwater::ui::shot
