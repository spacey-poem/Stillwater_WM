#include "edge_rim.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkPaint.h"
#include "include/effects/SkImageFilters.h"
#include "include/effects/SkRuntimeEffect.h"
#include "include/gpu/ganesh/GrRecordingContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"

#include <algorithm>
#include <cmath>

namespace settings {

namespace {

// Subtle glass rim shader:
// 1. Lens refraction: thick glass pulls the blur map inward near the edge.
// 2. Subtle split ring: transmitted toned backdrop under specular reflection highlight.
// 3. Subtle edge bloom: exponential falloff light off the edge (specular + transmitted glow).
constexpr const char *kGlassRim = R"(
uniform shader backdrop;
uniform float4 box;           // x, y, w, h (logical px)
uniform float rad;            // corner radius (logical px)
uniform float scale;          // device scale
uniform float2 origin;        // backdrop origin in logical px: (area.left - tx)/scale, (area.top - ty)/scale
uniform float2 to_light;      // light direction
uniform float4 light;         // specular, shininess, back_light, lift
uniform float4 lens;          // band px, bend px, curve, ring px
uniform float4 bloom;         // strength, reach px, tail, back_glow
uniform float3 bloom_tx;      // reflect scale, all_sides, lens_rgb_split
uniform float alpha;

float highlight(float facing, float specular, float shininess, float back) {
    return clamp(specular * (pow(max(facing, 0.0), shininess) + back * pow(max(-facing, 0.0), shininess)), 0.0, 1.0);
}

float through(float s, float lift) {
    float ta = clamp(lift, 0.0, 0.999);
    return clamp((1.0 - s) * (1.0 - ta) / max(1.0 - ta * (1.0 - s), 1e-4), 0.0, 1.0);
}

float3 tone(float3 c) {
    float l = dot(c, float3(0.2125, 0.7154, 0.0721));
    return clamp(mix(float3(l), c, 1.35) * 1.08, 0.0, 1.0);
}

half4 main(float2 p) {
    float2 h = box.zw * 0.5;
    float2 pc = p - box.xy - h;
    float r = min(rad, min(h.x, h.y));
    float2 q = abs(pc) - (h - float2(r));
    float sd = length(max(q, float2(0.0))) + min(max(q.x, q.y), 0.0) - r;
    float2 n = (q.x > 0.0 && q.y > 0.0) ? normalize(q) : (q.x > q.y ? float2(1.0, 0.0) : float2(0.0, 1.0));
    n *= float2(pc.x < 0.0 ? -1.0 : 1.0, pc.y < 0.0 ? -1.0 : 1.0);

    // The lens: bend backdrop inward near the edge.
    float band = max(lens.x, 1e-3);
    float t = clamp(1.0 + sd / band, 0.0, 1.0);
    float2 lens_offset = (lens.y > 0.0 && lens.x > 0.0) ? -n * (lens.y * pow(t, max(lens.z, 1.0))) : float2(0.0);
    float2 lens_px = (p + lens_offset - origin) * scale;
    half4 c = backdrop.eval(lens_px);
    if (bloom_tx.z > 0.5 && t > 0.0 && lens.y > 0.0) {
        const float disp = 0.22;
        half4 cr = backdrop.eval((p + lens_offset * (1.0 - disp) - origin) * scale);
        half4 cb = backdrop.eval((p + lens_offset * (1.0 + disp) - origin) * scale);
        c = half4(cr.r, c.g, cb.b, c.a);
    }

    // The ring: subtle split ring (transmitted + specular reflection).
    float2 tl = dot(to_light, to_light) > 1e-4 ? normalize(to_light) : float2(0.0, -1.0);
    float facing = dot(n, tl);
    float s = highlight(facing, light.x, light.y, light.z);
    float lift = light.w;
    float ringw = lens.w;
    float cover = clamp(0.5 - sd, 0.0, 1.0);
    float ring_band = ringw > 0.0 ? cover * clamp(ringw + sd + 0.5, 0.0, 1.0) : 0.0;
    float3 transmitted = tone(float3(c.rgb)) * (1.0 - lift) * (1.0 - s) + float3(lift * (1.0 - s));
    float3 ring_c = transmitted + float3(s);

    // The bloom: light off the edge, exponential falloff.
    float3 glow = float3(0.0);
    float strength = bloom.x;
    float reach = max(bloom.y, 1.0);
    float tail = clamp(bloom.z, 0.0, 1.0);
    float back_glow = bloom.w;
    float lambda = reach * (0.12 + 0.5 * tail);
    float fall_floor = exp(-reach / lambda);
    float d = abs(sd + 0.5);
    if (strength > 0.0 && d < reach) {
        float f = max(0.0, (exp(-d / lambda) - fall_floor) / (1.0 - fall_floor));
        float2 e = (p - n * (sd + 1.5) - origin) * scale;
        float3 under = tone(float3(backdrop.eval(e).rgb));
        float spec = max(light.x, 1e-4);
        float s_front = clamp(light.x * pow(max(facing, 0.0), light.y), 0.0, 1.0);
        float lit = bloom_tx.y > 0.5 ? back_glow : (s / spec * (facing < 0.0 ? back_glow : 1.0));
        float3 glow_c = light.x * (bloom_tx.x * (1.0 - through(s_front, lift)) * float3(1.0) + lit * through(s, lift) * under);
        glow = glow_c * strength * f;
    }

    return half4(half3(ring_c * ring_band + glow) * half(alpha), half(ring_band * alpha));
}
)";

const sk_sp<SkRuntimeEffect> &glassRimFx() {
    static auto e = []() {
        auto [effect, err] = SkRuntimeEffect::MakeForShader(SkString(kGlassRim));
        if (!effect) fprintf(stderr, "settings/edge_rim: %s\n", err.c_str());
        return effect;
    }();
    return e;
}

}  // namespace

void EdgeRim::gather(SkCanvas *c, const std::string &key, const SkRRect &rr) {
    SkSurface *target = c->getSurface();
    if (!target) return;
    const SkMatrix m = c->getTotalMatrix();
    const float scale = m.getScaleX();
    if (scale <= 0.001f) return;
    const SkRect dev = m.mapRect(rr.rect());
    const int margin = int(std::ceil(36.f * scale));
    SkIRect area = dev.roundOut().makeOutset(margin, margin);
    if (!area.intersect(SkIRect::MakeWH(target->width(), target->height()))) return;
    sk_sp<SkImage> under = target->makeImageSnapshot(area);
    if (!under) return;

    Strip &s = strips_[key];
    s.used = true;
    s.area = area;
    s.matrix = m;

    const int w = area.width();
    const int h = area.height();
    auto *rc = c->recordingContext();
    if (s.w != w || s.h != h || !s.surf) {
        const SkImageInfo info = SkImageInfo::MakeN32Premul(w, h);
        if (rc) {
            s.surf = SkSurfaces::RenderTarget(rc, skgpu::Budgeted::kYes, info);
        } else {
            s.surf = SkSurfaces::Raster(info);
        }
        s.w = w;
        s.h = h;
    }
    if (!s.surf) return;

    SkPaint bp;
    bp.setImageFilter(SkImageFilters::Blur(12.f * scale, 12.f * scale, SkTileMode::kClamp, nullptr));
    bp.setBlendMode(SkBlendMode::kSrc);
    s.surf->getCanvas()->drawImage(under, 0, 0, SkSamplingOptions(), &bp);
    s.blurred = s.surf->makeImageSnapshot();
}

void EdgeRim::ring(SkCanvas *c, const std::string &key, const SkRRect &rr, float alpha, const Params &params) {
    auto it = strips_.find(key);
    if (it == strips_.end() || !it->second.blurred || !glassRimFx()) return;
    const Strip &s = it->second;
    const SkMatrix m = c->getTotalMatrix();
    const float scale = m.getScaleX();
    if (scale <= 0.001f) return;

    const SkRect r = rr.rect();
    const float reach = std::max(params.bloomPx, 1.f);
    const float strength = std::max(params.bloomStrength, 0.f);

    const float ox = (float(s.area.x()) - m.getTranslateX()) / scale;
    const float oy = (float(s.area.y()) - m.getTranslateY()) / scale;

    SkRuntimeShaderBuilder b(glassRimFx());
    b.uniform("box") = SkV4{r.x(), r.y(), r.width(), r.height()};
    b.uniform("rad") = rr.getSimpleRadii().fX;
    b.uniform("scale") = scale;
    b.uniform("origin") = SkV2{ox, oy};
    b.uniform("to_light") = SkV2{params.toLightX, params.toLightY};
    b.uniform("light") = SkV4{params.specular, std::max(params.shininess, 0.01f), params.backLight, std::clamp(params.lift, 0.f, 0.999f)};
    b.uniform("lens") = SkV4{params.lensBandPx, params.lensBendPx, params.lensCurve, params.ringPx};
    b.uniform("bloom") = SkV4{strength, reach, params.bloomTail, params.bloomBack};
    b.uniform("bloom_tx") = SkV3{params.bloomReflect, params.bloomAllSides ? 1.f : 0.f, params.lensRgbSplit ? 1.f : 0.f};
    b.uniform("alpha") = alpha;
    b.child("backdrop") = s.blurred->makeShader(SkTileMode::kClamp, SkTileMode::kClamp, SkSamplingOptions(SkFilterMode::kLinear));

    SkPaint p;
    p.setShader(b.makeShader());
    p.setAntiAlias(true);

    const float out = (strength > 0.f ? reach : 0.f) + 1.f;
    const float in = std::max(params.ringPx, strength > 0.f ? reach : 0.f) + 1.5f;
    SkRRect outer = rr;
    outer.outset(out, out);
    SkRRect inner = rr;
    inner.inset(in, in);
    if (inner.isEmpty()) c->drawRRect(outer, p);
    else c->drawDRRect(outer, inner, p);
}

void EdgeRim::sweep() {
    for (auto it = strips_.begin(); it != strips_.end();) {
        if (!it->second.used) it = strips_.erase(it);
        else { it->second.used = false; ++it; }
    }
}

}  // namespace settings
