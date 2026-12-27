#include "shell_ui/base/glass_still.hpp"

#include "ui/skia_gpu.hpp"

#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkShader.h"
#include "include/core/SkSurface.h"
#include "include/core/SkVertices.h"
#include "include/effects/SkImageFilters.h"
#include "include/gpu/ganesh/GrRecordingContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace stillwater::ui {

namespace {
constexpr size_t kLevels = 4;
constexpr size_t kMostPairs = 400000;  // vertices times edge vertices: past this the inside isn't softened
const SkSamplingOptions kSmooth(SkFilterMode::kLinear, SkMipmapMode::kLinear);
const SkSamplingOptions kPlain(SkFilterMode::kLinear);

sk_sp<SkSurface> target(SkCanvas *gpu, int w, int h) {
    return SkSurfaces::RenderTarget(gpu->recordingContext(), skgpu::Budgeted::kYes, SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
}
}  // namespace

GlassStill::~GlassStill() {
    if (!node_) return;
    gpu_.forget(node_);
    host_.nodeDestroy(node_);
}

bool GlassStill::open(ms_handle of, float w, float h, double scale) {
    if (node_ || !of || !host_.canGlassView() || !host_.canCanvas()) return false;
    node_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node_) return false;
    scale_ = scale > 0 ? scale : 1.0;
    const float px = host_.glassView(node_, MS_GLASS_ONLY, of, 0.f);  // the glass's sigma
    if (px <= 0.f) {
        host_.nodeDestroy(node_);
        node_ = 0;
        return false;
    }
    res_ = std::clamp(3.f / px, 0.05f, 0.5f);
    sigma_ = px / float(scale_);
    reach_ = std::ceil(sigma_ * 2.f) + 1.f;
    host_.glassView(node_, MS_GLASS_ONLY, of, reach_);
    host_.nodeSet(node_, Node().screen().rect(0, 0, 1, 1).opacity(1.f).material(MS_MATERIAL_NONE).shadow(false).rim(false).catchPointer(false).instant());
    size(w, h, scale_);
    return true;
}

void GlassStill::size(float w, float h, double scale) {
    if (!node_ || (w == w_ && h == h_ && scale == scale_)) return;
    w_ = w, h_ = h, scale_ = scale > 0 ? scale : 1.0;
    const double k = scale_ * res_;
    host_.canvasSize(node_, std::max(1, int(std::ceil((w_ + 2 * reach_) * k))), std::max(1, int(std::ceil((h_ + 2 * reach_) * k))), false);
}

void GlassStill::damage() {
    if (node_) host_.canvasDamage(node_);
}

void GlassStill::bake(SkCanvas *gpu, const sk_sp<SkImage> &picture, float w, float h) {
    if (!picture || !gpu->recordingContext() || w <= 0 || h <= 0) return;
    std::vector<sk_sp<SkImage>> baked;
    const float s = sigma_ * float(scale_) * res_;
    float k = float(scale_) * res_;
    for (size_t i = 0; i < kLevels; ++i, k /= 2) {
        const int tw = int(std::lround(w * k)), th = int(std::lround(h * k));
        if (i && (tw < 4 || th < 4)) break;
        const sk_sp<SkSurface> small = target(gpu, std::max(1, tw), std::max(1, th)), out = target(gpu, std::max(1, tw), std::max(1, th));
        if (!small || !out) break;
        const SkRect all = SkRect::MakeIWH(small->width(), small->height());
        SkPaint p;
        p.setBlendMode(SkBlendMode::kSrc);
        small->getCanvas()->drawImageRect(picture, all, kSmooth, &p);
        // Its edges carried on outward: where it ends is the shape's to say, drawn soft each time.
        p.setImageFilter(SkImageFilters::Blur(s, s, SkTileMode::kClamp, nullptr));
        out->getCanvas()->drawImageRect(small->makeImageSnapshot(), all, kPlain, &p);
        baked.push_back(out->makeImageSnapshot());
    }
    if (baked.empty()) return;
    baked_ = std::move(baked), srcW_ = w, srcH_ = h, stale_ = false;
}

void GlassStill::paint(const ms_canvas_target &t, const std::function<sk_sp<SkImage>(SkCanvas *)> &picture, float w, float h,
                       const std::function<void(SkCanvas *)> &draw) {
    if (!node_ || t.width <= 0 || t.height <= 0) return;
    gpu_.keepInPlace(node_);  // it samples a core texture, the once
    Gpu::Painting painting(gpu_, node_, t);
    SkCanvas *c = painting.canvas();
    if (!c) return;
    c->clear(SK_ColorTRANSPARENT);
    if ((baked_.empty() || stale_) && picture) bake(c, picture(c), w, h);
    c->save();
    c->scale(float(t.width) / (w_ + 2 * reach_), float(t.height) / (h_ + 2 * reach_));
    c->translate(reach_, reach_);
    draw(c);
    c->restore();
    painting.done();
}

size_t GlassStill::levels(float k, float &next) const {
    const float l = std::clamp(-std::log2(std::max(k, 1e-3f)), 0.f, float(baked_.size() - 1));
    const size_t i = std::min(size_t(l), baked_.size() - 1);
    next = i + 1 < baked_.size() ? l - float(i) : 0.f;
    return i;
}

void GlassStill::box(SkCanvas *c, const SkRect &clip, float radius, SkColor4f fill, const SkRect &pic, float picAlpha, const SkRect *content) const {
    if (clip.isEmpty()) return;
    const float r = std::min({radius, clip.width() / 2, clip.height() / 2});
    const sk_sp<SkMaskFilter> soft = SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, sigma_);
    // With a frame of the fill round the content: that first, the content over it, both in the box's shape.
    const bool framed = content && (content->fLeft > clip.fLeft + 0.5f || content->fTop > clip.fTop + 0.5f || content->fRight < clip.fRight - 0.5f || content->fBottom < clip.fBottom - 0.5f);
    sk_sp<SkShader> look = SkShaders::Color(framed ? SkColor4f{0, 0, 0, 0} : fill, nullptr);
    if (!baked_.empty() && picAlpha > 0.002f && pic.width() > 0 && pic.height() > 0) {
        float next = 0;
        const size_t i = levels(pic.width() / srcW_, next);
        for (size_t l = i; l <= i + 1 && l < baked_.size(); ++l) {
            const float a = std::min(1.f, picAlpha) * (l == i ? 1.f : next);
            if (a <= 0.002f) continue;
            const sk_sp<SkImage> &img = baked_[l];
            const SkMatrix m = SkMatrix::RectToRect(SkRect::MakeIWH(img->width(), img->height()), pic);
            const float fade[20] = {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, a, 0};
            look = SkShaders::Blend(SkBlendMode::kSrcOver, look, img->makeShader(SkTileMode::kClamp, SkTileMode::kClamp, kPlain, &m)->makeWithColorFilter(SkColorFilters::Matrix(fade)));
        }
    }
    SkPaint p;
    p.setAntiAlias(true);
    if (framed) {
        c->drawColor(fill, SkBlendMode::kSrc);
        p.setShader(look);
        p.setMaskFilter(soft);
        // Where the content comes to the box's own edge, that edge alone is soft.
        auto past = [&](float gap) { return 3 * sigma_ * std::max(0.f, 1.f - std::max(0.f, gap) / sigma_); };
        if (!content->isEmpty())
            c->drawRect(SkRect::MakeLTRB(content->fLeft - past(content->fLeft - clip.fLeft), content->fTop - past(content->fTop - clip.fTop),
                                         content->fRight + past(clip.fRight - content->fRight), content->fBottom + past(clip.fBottom - content->fBottom)), p);
        SkPaint in;
        in.setBlendMode(SkBlendMode::kDstIn);
        c->saveLayer(nullptr, &in);
        p.setShader(nullptr);
        p.setColor(SK_ColorWHITE);
        c->drawRRect(SkRRect::MakeRectXY(clip, r, r), p);
        c->restore();
        return;
    }
    p.setShader(look);
    p.setMaskFilter(soft);
    c->drawRRect(SkRRect::MakeRectXY(clip, r, r), p);
}

void GlassStill::mesh(SkCanvas *c, const std::vector<StillVertex> &in, const std::vector<uint16_t> &idx, float alpha) const {
    const size_t n = in.size();
    if (baked_.empty() || !n || idx.size() < 3 || alpha <= 0.002f) return;
    // Its edge: the sides only one triangle has. (By place: a mesh may give a corner twice.)
    std::map<std::pair<int, int>, uint32_t> places;
    std::vector<uint32_t> at(n);
    for (size_t i = 0; i < n; ++i)
        at[i] = places.try_emplace({int(std::lround(in[i].x * 64)), int(std::lround(in[i].y * 64))}, uint32_t(i)).first->second;
    struct Side {
        uint32_t a, b, third;
        int count;
    };
    std::map<std::pair<uint32_t, uint32_t>, Side> sides;
    double area = 0;
    for (size_t k = 0; k + 2 < idx.size(); k += 3) {
        if (idx[k] >= n || idx[k + 1] >= n || idx[k + 2] >= n) return;
        const uint32_t t[3] = {at[idx[k]], at[idx[k + 1]], at[idx[k + 2]]};
        const double twice = std::fabs(double(in[t[1]].x - in[t[0]].x) * (in[t[2]].y - in[t[0]].y) - double(in[t[2]].x - in[t[0]].x) * (in[t[1]].y - in[t[0]].y));
        area += twice / 2;
        if (twice < 1e-6) continue;  // no width: it has no side
        for (int s = 0; s < 3; ++s) {
            const uint32_t a = t[s], b = t[(s + 1) % 3];
            auto [it, fresh] = sides.try_emplace({std::min(a, b), std::max(a, b)}, Side{a, b, t[(s + 2) % 3], 0});
            ++it->second.count;
        }
    }
    if (area < 1) return;
    std::map<uint32_t, SkVector> rim;  // edge vertex -> outward
    std::vector<std::pair<uint32_t, uint32_t>> skirt;
    for (const auto &[key, s] : sides) {
        if (s.count != 1) continue;
        const StillVertex &a = in[s.a], &b = in[s.b], &o = in[s.third];
        SkVector out{b.y - a.y, a.x - b.x};
        if (out.fX * (o.x - a.x) + out.fY * (o.y - a.y) > 0) out = {-out.fX, -out.fY};
        if (!out.normalize()) continue;
        rim[s.a] += out, rim[s.b] += out;
        skirt.emplace_back(s.a, s.b);
    }
    if (n + rim.size() > 65535) return;
    // Half there on the edge, as a blurred edge is, gone 1.5 sigma out, whole as far in.
    const float soft = 1.5f * sigma_;
    const bool inside = n * rim.size() <= kMostPairs;
    std::vector<float> cover(n, 1.f);
    for (size_t i = 0; i < n; ++i) {
        if (rim.count(at[i])) {
            cover[i] = 0.5f;
            continue;
        }
        if (!inside) continue;
        float d2 = soft * soft;
        for (const auto &[r, out] : rim) {
            const float dx = in[i].x - in[r].x, dy = in[i].y - in[r].y;
            d2 = std::min(d2, dx * dx + dy * dy);
        }
        cover[i] = 0.5f + 0.5f * std::sqrt(d2) / soft;
    }
    std::map<uint32_t, uint16_t> outer;
    uint16_t next16 = uint16_t(n);
    for (auto &[i, out] : rim) {
        out.normalize();
        outer[i] = next16++;
    }
    float over = 0;
    const size_t first = levels(std::sqrt(float(area) / std::max(1.f, srcW_ * srcH_)), over);
    for (size_t l = first; l <= first + 1 && l < baked_.size(); ++l) {
        const float a = std::min(1.f, alpha) * (l == first ? 1.f : over);
        if (a <= 0.002f) continue;
        const sk_sp<SkImage> &img = baked_[l];
        const float iw = float(img->width()), ih = float(img->height());
        SkVertices::Builder b(SkVertices::kTriangles_VertexMode, int(n + rim.size()), int(idx.size() + skirt.size() * 6),
                              SkVertices::kHasColors_BuilderFlag | SkVertices::kHasTexCoords_BuilderFlag);
        if (!b.isValid()) return;
        for (size_t i = 0; i < n; ++i) {
            b.positions()[i] = {in[i].x, in[i].y};
            b.texCoords()[i] = {in[i].u * iw, in[i].v * ih};
            b.colors()[i] = SkColorSetA(SK_ColorWHITE, U8CPU(std::lround(cover[i] * 255)));
        }
        for (const auto &[i, o] : outer) {
            const SkVector &out = rim[i];
            b.positions()[o] = {in[i].x + out.fX * soft, in[i].y + out.fY * soft};
            b.texCoords()[o] = {in[i].u * iw, in[i].v * ih};
            b.colors()[o] = SkColorSetA(SK_ColorWHITE, 0);
        }
        uint16_t *to = std::copy(idx.begin(), idx.end(), b.indices());
        for (const auto &[p, q] : skirt)
            for (const uint16_t v : {uint16_t(p), uint16_t(q), outer[q], uint16_t(p), outer[q], outer[p]}) *to++ = v;
        SkPaint p;
        p.setAlphaf(a);
        p.setShader(img->makeShader(SkTileMode::kClamp, SkTileMode::kClamp, kPlain));
        c->drawVertices(b.detach(), SkBlendMode::kModulate, p);
    }
}

}  // namespace stillwater::ui
