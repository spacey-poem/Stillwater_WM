#include "ui/glass_panel.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/effects/SkImageFilters.h"
#include "include/effects/SkRuntimeEffect.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

namespace {

// `src` is the backdrop, already blurred. The rounded rect's signed distance (negative inside)
// and its outward normal; within lens.x px of the edge the read moves inward along the normal,
// lens.y px at the edge, by the curve lens.z; lens.w the ring's width.
constexpr const char *kSkSL = R"SKSL(
uniform shader src;
uniform float4 box;      // l, t, r, b
uniform float radius;
uniform float4 lens;     // band, bend, curve, ring
uniform float split;
uniform half4 tint;
uniform float chroma;      // saturation multiplier to keep colors rich after lift/tint
uniform float brightness;  // screen-style luminance lift so dark backdrops stay visible
uniform half4 rim;         // the ring's hairline colour (a = its strength)
uniform float light;     // the theme's reflective bloom on the ring (0: none)

float edge(float2 p, out float2 n) {
    float2 c = 0.5 * (box.xy + box.zw);
    float2 h = 0.5 * (box.zw - box.xy);
    float2 d = p - c;
    float2 s = float2(d.x < 0.0 ? -1.0 : 1.0, d.y < 0.0 ? -1.0 : 1.0);
    float2 q = abs(d) - (h - float2(radius));
    if (q.x > 0.0 && q.y > 0.0) {
        float l = length(q);
        n = s * (q / max(l, 1e-4));
        return l - radius;
    }
    n = q.x > q.y ? float2(s.x, 0.0) : float2(0.0, s.y);
    return max(q.x, q.y) - radius;
}

half4 main(float2 p) {
    float2 n;
    float sd = edge(p, n);
    float2 bend = float2(0.0);
    float t = 0.0;
    if (lens.x > 0.0 && lens.y > 0.0) {
        t = clamp(1.0 + sd / lens.x, 0.0, 1.0);
        bend = n * (lens.y * pow(t, max(lens.z, 1.0)));
    }
    half3 g;
    if (split > 0.5 && t > 0.0) {
        // Blue bends more than red (the compositor's 0.22).
        g = half3(src.eval(p - bend * 0.78).r, src.eval(p - bend).g, src.eval(p - bend * 1.22).b);
    } else {
        g = src.eval(p - bend).rgb;
    }
    g = mix(g, tint.rgb, tint.a);
    if (brightness > 0.0) {
        g = clamp(g + (half3(1.0) - g) * brightness, half3(0.0), half3(1.0));
    }
    if (chroma != 1.0) {
        float luma = dot(g, half3(0.2126, 0.7152, 0.0722));
        g = clamp(mix(half3(luma), g, chroma), half3(0.0), half3(1.0));
    }
    if (lens.w > 0.0) {
        float ring = clamp(lens.w + sd + 0.5, 0.0, 1.0);
        g = mix(g, rim.rgb, ring * rim.a);
        if (light > 0.0) {
            float facing = dot(n, float2(0.0, -1.0));
            float lit = light * (0.4 + 2.2 * pow(max(facing, 0.0), 6.0) + 0.7 * pow(max(-facing, 0.0), 6.0));
            g = mix(g, min(g + half3(lit), half3(1.0)), ring);
        }
    }
    return half4(g, 1.0);
}
)SKSL";

const sk_sp<SkRuntimeEffect> &effect() {
    static const sk_sp<SkRuntimeEffect> fx = [] {
        auto r = SkRuntimeEffect::MakeForShader(SkString(kSkSL));
        return r.effect;
    }();
    return fx;
}

}  // namespace

void drawGlassPanel(SkCanvas *canvas, const SkRRect &rr, const Theme &theme, const GlassPanel &style) {
    if (!canvas || style.opacity <= 0.001f || rr.isEmpty()) return;
    const SkRect r = rr.rect();
    const float radius = std::min(rr.getSimpleRadii().fX, 0.5f * std::min(r.width(), r.height()));
    auto blur = SkImageFilters::Blur(style.blur, style.blur, SkTileMode::kClamp, nullptr);
    sk_sp<SkImageFilter> filter = blur;
    const float bend = theme.lensBend;
    if (const auto &fx = effect()) {
        SkRuntimeShaderBuilder b(fx);
        b.uniform("box") = SkV4{r.fLeft, r.fTop, r.fRight, r.fBottom};
        b.uniform("radius") = radius;
        b.uniform("lens") = SkV4{theme.lensBand, bend, theme.lensCurve, style.ring};
        b.uniform("split") = theme.lensRgbSplit ? 1.f : 0.f;
        const Rgba surf = theme.role("surface", theme.dark ? Rgba{0.07f, 0.07f, 0.08f, 1} : Rgba{0.98f, 0.98f, 0.99f, 1});
        b.uniform("tint") = SkV4{surf.r, surf.g, surf.b, std::clamp(style.tint, 0.f, 1.f)};
        b.uniform("chroma") = std::max(0.f, style.chroma);
        b.uniform("brightness") = std::clamp(style.brightness, 0.f, 1.f);
        // A hairline: light on dark glass, dark on light glass.
        b.uniform("rim") = theme.dark ? SkV4{1, 1, 1, 0.14f} : SkV4{0, 0, 0, 0.10f};
        b.uniform("light") = std::clamp(theme.ringLight(), 0.f, 3.f);
        // A read reaches `bend` px (RGB split: 1.22x) from where it's drawn.
        filter = SkImageFilters::RuntimeShader(b, bend * 1.25f + 1.f, "src", blur);
    }
    canvas->save();
    canvas->clipRRect(rr, true);
    SkPaint fade;
    fade.setAlphaf(std::clamp(style.opacity, 0.f, 1.f));
    SkCanvas::SaveLayerRec rec(&r, &fade, filter.get(), 0);
    canvas->saveLayer(rec);
    // A draw that changes nothing (kDst), so partial repaint (kit::FrameDamage) sees the glass in its
    // tiles: a layer with only a backdrop has no op of its own, and where the panel was stayed on screen.
    {
        SkPaint mark;
        mark.setBlendMode(SkBlendMode::kDst);
        canvas->drawPaint(mark);
    }
    if (!effect()) {
        // No runtime effects: the plain tinted blur.
        SkPaint p;
        const Rgba surf = theme.role("surface");
        p.setColor4f({surf.r, surf.g, surf.b, style.tint});
        canvas->drawPaint(p);
    }
    canvas->restore();
    canvas->restore();
}

}  // namespace stillwater::ui
