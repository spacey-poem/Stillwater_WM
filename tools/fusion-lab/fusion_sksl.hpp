// The field shader, SkSL (Skia's runtime effects). Written to port to the compositor's GLSL ES
// 1.00 (crates/compositor/src/render/shaders.rs) line for line: corner_box_sd is SHAPE_FNS' own;
// float2/float4 are vec2/vec4, child.eval(p) is a texture read at p.
//
// The shape is declared by the model (fusion_model.hpp): a closed outline of segments and arcs,
// each running one way in y. The field is the exact signed distance to it: the nearest piece gives
// the distance, the number of pieces a ray to the right crosses gives the side. Away from what
// the popout changes (`near`) it is the bar's own rounded rect, to the value.
//
// The lens (L in the lab) is the compositor's glass lens on this field: within `lens.x` px of the
// edge the backdrop read bends inward along the field's gradient, up to `lens.y` px at the edge.
#pragma once

namespace fusionlab {

constexpr int kMaxPrims = 32;

inline const char *kFieldSkSL = R"SKSL(
uniform shader backdrop;   // the desktop, sharp
uniform shader blurred;    // the desktop, blurred (the glass's blur map)

uniform float4 bar;        // x y w h
uniform float barRadius;
uniform float hasBox;      // the outline below is the shape (else the bar alone)
uniform float4 nearR;      // x y w h: where the outline differs from the bar (and is read)
uniform float4 deep;       // l t r b: deep inside the popout's body
uniform float primCount;
uniform float4 primA[32];  // a.xy b.xy: the piece's ends
uniform float4 primB[32];  // c.xy r side: an arc's circle and half (side 0: a segment)
uniform float4 lens;       // band px, bend px, curve, ring px
uniform float lensOn;
uniform float isoOn;
uniform float2 shadow;     // reach px, drop px
uniform shader content;    // the popout's content, painted once at its final size (its own surface)
uniform float4 contentXf;  // where it sits: x, y, scale (about its top centre), alpha
uniform float cw;          // its width
uniform float4 contentClip; // l t r b: the content shows only within (a closing window's body)
uniform float contentGap;  // px the content keeps clear of the edge (the rim and a sliver of lensed glass)

float corner_box_sd(float2 p, float4 b, float4 r4) {
    float2 h = b.zw * 0.5;
    float2 c = p - b.xy - h;
    float r = c.x < 0.0 ? (c.y < 0.0 ? r4.x : r4.w) : (c.y < 0.0 ? r4.y : r4.z);
    r = clamp(r, 0.0, min(h.x, h.y));
    float2 q = abs(c) - (h - float2(r));
    return length(max(q, float2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}
float bar_full(float2 p) { return corner_box_sd(p, bar, float4(barRadius)); }

// The distance to the outline and its gradient, from the nearest piece's own geometry (a pixel
// exactly on an edge gets the edge's normal, whatever side rounding puts it on). The in/out ray
// runs a hair off the pixel grid, so an edge or a join that lands on a pixel centre (a half-pixel
// line at a fractional scale) is never on it.
float3 outline_sd(float2 p) {
    float d = 1.0e9;
    float2 n = float2(0.0, -1.0);  // the outward normal at the nearest point (geo), or away from it
    float geo = 1.0;
    float cross = 0.0;
    float ry = p.y + 0.00137;
    for (int i = 0; i < 32; i++) {
        if (float(i) >= primCount) break;
        float4 A = primA[i];
        float4 B = primB[i];
        float2 a = A.xy;
        float2 b = A.zw;
        bool spans = (a.y > ry) != (b.y > ry);
        if (B.w == 0.0) {
            float2 e = b - a;
            float t = clamp(dot(p - a, e) / max(dot(e, e), 1e-12), 0.0, 1.0);
            float2 w = p - a - e * t;
            float l = length(w);
            if (l < d) {
                d = l;
                geo = (t > 0.0 && t < 1.0) || l < 1e-4 ? 1.0 : 0.0;
                n = geo > 0.5 ? normalize(float2(e.y, -e.x)) : w / l;
            }
            if (spans && a.x + (ry - a.y) * e.x / e.y > p.x) cross += 1.0;
        } else {
            float side = sign(B.w);
            float2 q = p - B.xy;
            float l = max(length(q), 1e-6);
            float py = B.y + B.z * q.y / l;
            if (side * q.x >= 0.0 && py >= min(a.y, b.y) && py <= max(a.y, b.y)) {
                float m = abs(l - B.z);
                if (m < d) { d = m; n = (q / l) * (abs(B.w) > 1.5 ? -1.0 : 1.0); geo = 1.0; }
            } else {
                float la = length(p - a);
                float lb = length(p - b);
                if (la < d && la > 1e-4) { d = la; n = (p - a) / la; geo = 0.0; }
                if (lb < d && lb > 1e-4) { d = lb; n = (p - b) / lb; geo = 0.0; }
            }
            if (spans) {
                float dy = ry - B.y;
                if (B.x + side * sqrt(max(B.z * B.z - dy * dy, 0.0)) > p.x) cross += 1.0;
            }
        }
    }
    float sgn = fract(cross * 0.5) > 0.25 ? -1.0 : 1.0;
    return float3(d * sgn, geo > 0.5 ? n : n * sgn);
}
bool in_near(float2 p) {
    return p.x >= nearR.x && p.y >= nearR.y && p.x <= nearR.x + nearR.z && p.y <= nearR.y + nearR.w;
}
// Deep inside the popout's body (more than `deep.w` px from its edges, its corners included): only
// "deep" matters there (no lens, no ring, no shadow shows), so the outline is not walked. The iso
// view walks it everywhere (its lines read the depth).
bool in_deep(float2 p) {
    return isoOn < 0.5 && p.x > deep.x && p.x < deep.z && p.y > deep.y && p.y < deep.w;
}
float field(float2 p) {
    if (hasBox < 0.5 || !in_near(p)) return bar_full(p);
    if (in_deep(p)) return -1.0e3;
    return outline_sd(p).x;
}
// The distance and the gradient (the bar's by differences: four cheap reads).
float3 field_n(float2 p) {
    if (hasBox > 0.5 && in_near(p)) {
        if (in_deep(p)) return float3(-1.0e3, 0.0, -1.0);
        return outline_sd(p);
    }
    float sd = bar_full(p);
    float2 g = float2(bar_full(p + float2(0.5, 0.0)) - bar_full(p - float2(0.5, 0.0)),
                      bar_full(p + float2(0.0, 0.5)) - bar_full(p - float2(0.0, 0.5)));
    return float3(sd, dot(g, g) > 1e-8 ? normalize(g) : float2(0.0, -1.0));
}
// The pieces' ends (iso view): the declared joins.
float join_dist(float2 p) {
    float d = 1.0e9;
    for (int i = 0; i < 32; i++) {
        if (float(i) >= primCount) break;
        d = min(d, min(length(p - primA[i].xy), length(p - primA[i].zw)));
    }
    return d;
}

half4 main(float2 p) {
    float3 fn = field_n(p);
    float sd = fn.x;
    float2 n = fn.yz;
    half4 bg = backdrop.eval(p);

    // The shadow: the field moved down, falling to nothing at the reach (read only where the
    // outside shows: not inside the shape).
    half4 outside = bg;
    if (sd > -0.5) {
        float sds = field(p - float2(0.0, shadow.y));
        float sh = 1.0 - smoothstep(-2.0, shadow.x, sds);
        outside = half4(bg.rgb * (1.0 - 0.38 * sh * sh), 1.0);
    }

    half4 col = outside;
    if (sd < 1.0) {
        float t = clamp(1.0 + sd / lens.x, 0.0, 1.0);
        float2 bend = lensOn > 0.5 ? n * (lens.y * pow(t, max(lens.z, 1.0))) : float2(0.0);
        half3 glass = blurred.eval(p - bend).rgb;
        // The bar's glass: darkened and desaturated a little, a faint tint.
        float l = dot(glass, half3(0.2125, 0.7154, 0.0721));
        glass = mix(half3(l), glass, 0.85) * 0.62 + half3(0.035, 0.04, 0.05);
        // The content, uncovered in place (or grown from its 100% picture: contentXf.z). It keeps
        // `contentGap` px clear of the edge, fading in over the next pixel: the rim and the lens's
        // edge run unbroken all round the popout, and a moving edge never cuts it hard.
        float2 cp = (p - contentXf.xy - float2(0.5 * cw, 0.0)) / contentXf.z + float2(0.5 * cw, 0.0);
        float clipK = clamp(min(min(p.x - contentClip.x, contentClip.z - p.x), min(p.y - contentClip.y, contentClip.w - p.y)) + 0.5, 0.0, 1.0);
        half4 cc = content.eval(cp + contentXf.xy) * (contentXf.w * clipK * clamp(-sd - contentGap, 0.0, 1.0));
        glass = cc.rgb + glass * (1.0 - cc.a);
        // The ring: a lit rim, the light from above (over the content's edge, if any).
        float ring = clamp(lens.w + sd + 0.5, 0.0, 1.0);
        float facing = dot(n, float2(0.0, -1.0));
        float lit = 0.10 + 0.55 * pow(max(facing, 0.0), 6.0) + 0.18 * pow(max(-facing, 0.0), 6.0);
        glass = mix(glass, min(glass + half3(lit), half3(1.0)), ring);
        float cov = clamp(0.5 - sd, 0.0, 1.0);
        col = half4(mix(outside.rgb, glass, cov), 1.0);
    }

    if (isoOn > 0.5) {
        // Iso-lines of the field every 8 px (blue inside, orange outside), the edge white, and
        // the outline's joins (where one declared piece ends and the next starts) as pink dots.
        // Outside, only within the shadow's reach: past it the distance is min(bar, box), which
        // a box changes in a cone below it to the screen's edge, and nothing visible reads it
        // there (lines drawn there would need the whole cone as damage).
        float f = abs(fract(sd / 8.0 + 0.5) - 0.5) * 8.0;
        // (Within what the shadow already reads: its reach less its drop, below the bar's top.)
        float shown = sd < shadow.x - shadow.y - 2.0 && p.y > bar.y ? 1.0 : 0.0;
        float line = (1.0 - smoothstep(0.0, 1.0, f)) * shown;
        half3 lc = sd < 0.0 ? half3(0.35, 0.6, 1.0) : half3(1.0, 0.6, 0.25);
        col.rgb = mix(col.rgb, lc, 0.55 * line);
        col.rgb = mix(col.rgb, half3(1.0), 1.0 - smoothstep(0.0, 1.2, abs(sd)));
        if (hasBox > 0.5 && shown > 0.5 && in_near(p)) {
            float jd = join_dist(p);
            col.rgb = mix(col.rgb, half3(1.0, 0.3, 0.8), 1.0 - smoothstep(1.5, 2.5, jd));
        }
    }
    return col;
}
)SKSL";

}  // namespace fusionlab
