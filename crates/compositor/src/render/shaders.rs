//! The effect shaders. GLSL ES 1.00, as smithay's GlesRenderer compiles
//! custom programs: texture shaders carry the `//_DEFINES_` line, pixel
//! shaders get `v_coords` (0..1 over the element) and `size` (its logical
//! size).
//!
//! What they reproduce, from the original:
//!  - rounded corners: SceneFX's corner clip, here per surface texture;
//!  - shadows: SceneFX's analytic rounded-box shadow, fed by the light model
//!    (shadow_model.hpp) — drop shadow plus ambient-occlusion crease;
//!  - blur: a separable gaussian (render/blur.rs), toned with SceneFX's blur_data defaults;
//!  - the glass's edge: a lens and glass_rim.cpp's RimStyle ring in the
//!    glass's own draw, and scenefx-edge-bloom.patch's glow off the lit
//!    edges as a pass of its own, both from the blur map.

use smithay::backend::renderer::gles::{
    GlesError, GlesPixelProgram, GlesRenderer, GlesTexProgram, UniformName, UniformType,
};

const TEX_HEADER: &str = r#"
//_DEFINES_
#if defined(EXTERNAL)
#extension GL_OES_EGL_image_external : require
#endif
precision highp float;
#if defined(EXTERNAL)
uniform samplerExternalOES tex;
#else
uniform sampler2D tex;
#endif
uniform float alpha;
varying vec2 v_coords;
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif

vec4 sample_tex(vec2 uv) {
    vec4 c = texture2D(tex, uv);
#if defined(NO_ALPHA)
    c = vec4(c.rgb, 1.0);
#endif
    return c;
}
"#;

const ROUNDING: &str = r#"
// Coverage of a rounded rect of `size` (px, origin top-left) at `p`.
float rounded_cover(vec2 p, vec2 size, float radius) {
    vec2 h = size * 0.5;
    float r = min(radius, min(h.x, h.y));
    vec2 q = abs(p - h) - (h - vec2(r));
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
    return clamp(0.5 - d, 0.0, 1.0);
}
"#;

/// An outline beyond one radius (ms_outline), for the SHAPED variants: the
/// box with its own radius per corner, flowing into a second box (`join`)
/// through a round fillet; with the join cut, that box itself is not part
/// of the shape, it only lends the fillets (a sheet hanging from a bar).
/// All in element px. `shape_sd` is the signed distance (negative inside).
const SHAPE_FNS: &str = r#"
// A box's signed distance (negative inside), its own radius per corner
// (top-left, top-right, bottom-right, bottom-left).
float corner_box_sd(vec2 p, vec4 b, vec4 r4) {
    vec2 h = b.zw * 0.5;
    vec2 c = p - b.xy - h;
    float r = c.x < 0.0 ? (c.y < 0.0 ? r4.x : r4.w) : (c.y < 0.0 ? r4.y : r4.z);
    r = clamp(r, 0.0, min(h.x, h.y));
    vec2 q = abs(c) - (h - vec2(r));
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}
// The union of two shapes with a circular fillet `f` where they meet
// (hg_sdf's fOpUnionRound).
float round_union(float d, float j, float f) {
    vec2 u = max(vec2(f - d, f - j), vec2(0.0));
    return max(f, min(d, j)) - length(u);
}
#if defined(SHAPED)
// A declared outline (node_edge_outline; fusion lab's field): pieces of one
// closed outline, two per matrix: columns (a.xy b.xy) and (c.xy r side), side
// 0 a segment, +-1 an arc's half of its circle, +-2 a concave one. Its exact
// distance is the edge (lens, ring, bloom) of every item it is given to;
// `ep_info.y` > 0.5: the item's cover too, less the rounded box `ep_cut`.
uniform mat4 ep[16];
uniform vec4 ep_info;  // pieces, cover, content gap px, cut radius
uniform vec4 ep_cut;   // the cut's box (w 0: none)
bool has_ep() { return ep_info.x > 0.5; }
void ep_piece(vec2 p, float ry, vec4 A, vec4 B, inout float d, inout vec2 n, inout float geo, inout float crs) {
    vec2 a = A.xy;
    vec2 b = A.zw;
    bool spans = (a.y > ry) != (b.y > ry);
    if (B.w == 0.0) {
        vec2 e = b - a;
        float t = clamp(dot(p - a, e) / max(dot(e, e), 1e-12), 0.0, 1.0);
        vec2 w = p - a - e * t;
        float l = length(w);
        if (l < d) {
            d = l;
            geo = (t > 0.0 && t < 1.0) || l < 1e-4 ? 1.0 : 0.0;
            n = geo > 0.5 ? normalize(vec2(e.y, -e.x)) : w / l;
        }
        if (spans && a.x + (ry - a.y) * e.x / e.y > p.x) crs += 1.0;
    } else {
        float side = sign(B.w);
        vec2 q = p - B.xy;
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
            if (B.x + side * sqrt(max(B.z * B.z - dy * dy, 0.0)) > p.x) crs += 1.0;
        }
    }
}
// The signed distance (x) and the outward normal (yz): the nearest piece
// gives both, the pieces a ray to the right crosses the side (a hair off the
// pixel grid: an edge on a pixel centre is never on the ray).
vec3 ep_eval(vec2 p) {
    float d = 1.0e9;
    vec2 n = vec2(0.0, -1.0);
    float geo = 1.0;
    float crs = 0.0;
    float ry = p.y + 0.00137;
    // Bounded by the uniform, not a constant: not unrolled (every shaped
    // program inlines this; unrolled, they compiled seconds slower).
    int count = int(min(ep_info.x, 32.0) + 0.5);
    for (int j = 0; j < count; j++) {
        mat4 m = ep[j / 2];
        bool odd = j - 2 * (j / 2) == 1;
        ep_piece(p, ry, odd ? m[2] : m[0], odd ? m[3] : m[1], d, n, geo, crs);
    }
    float sgn = fract(crs * 0.5) > 0.25 ? -1.0 : 1.0;
    return vec3(d * sgn, geo > 0.5 ? n : n * sgn);
}
float ep_cut_sd(vec2 p) { return corner_box_sd(p, ep_cut, vec4(ep_info.w)); }
// The cover's distance from the outline's `s`: the outline less the cut.
float ep_cover_of(float s, vec2 p) { return ep_cut.z > 0.0 ? max(s, -ep_cut_sd(p)) : s; }
float ep_cover_sd(vec2 p) { return ep_cover_of(ep_eval(p).x, p); }
// The share of the edge at e (half a pixel in) this item glows: a covering
// item, what is not its cut (the neighbour glows its own side); else what is
// inside its own box `b` (radius r).
float ep_owns(vec2 e, vec4 b, float r) {
    if (ep_info.y > 0.5) return ep_cut.z > 0.0 ? clamp(ep_cut_sd(e) + 0.5, 0.0, 1.0) : 1.0;
    return clamp(0.5 - corner_box_sd(e, b, vec4(r)), 0.0, 1.0);
}
uniform vec4 sh_body;    // the box: x, y, w, h
uniform vec4 sh_corners; // its radii: top-left, top-right, bottom-right, bottom-left
uniform vec4 sh_join;    // the box it flows into (w or h 0: none)
uniform vec2 sh_fillet;  // fillet radius; y > 0.5: the join box cut out (> 1.5: with a lip)
bool has_join() { return sh_join.z > 0.0 && sh_join.w > 0.0; }
float join_sd(vec2 p) { return corner_box_sd(p, sh_join, vec4(0.0)); }
float joined_sd(vec2 p, float d, float j) { return round_union(d, j, sh_fillet.x); }
float union_sd(vec2 p) {
    float d = corner_box_sd(p, sh_body, sh_corners);
    return joined_sd(p, d, join_sd(p));
}
float shape_sd(vec2 p) {
    if (!has_join()) return corner_box_sd(p, sh_body, sh_corners);
    float un = union_sd(p);
    if (sh_fillet.y < 0.5) return un;
    if (sh_fillet.y < 1.5) return max(un, -join_sd(p));
    // Cut with a lip (the fill), the shape still reaches a pixel into the
    // box, over the body and its fillets: two antialiased edges on one line
    // leak what is under both (the bar's edge band, between bar and sheet).
    // The lip overlaps the body a pixel too (one sharing the cut's edge
    // leaks the same way), never past it: a sheet with no height has none.
    // (Glass and rim stop at the cut, under the fill's solid lip.)
    // (Which side of the body the box is on: it can be far wider.)
    float f = sh_fillet.x;
    bool above = sh_join.y + sh_join.w <= sh_body.y + 0.5;
    bool below = sh_join.y >= sh_body.y + sh_body.w - 0.5;
    bool vert = above || below;
    float o = min(1.0, vert ? sh_body.w : sh_body.z);
    if (o <= 0.0) return max(un, -join_sd(p));
    bool left = sh_join.x + sh_join.z <= sh_body.x + 0.5;
    vec4 lip = vert
        ? vec4(sh_body.x - f, above ? sh_body.y - 1.0 : sh_body.y + sh_body.w - o, sh_body.z + 2.0 * f, 1.0 + o)
        : vec4(left ? sh_body.x - 1.0 : sh_body.x + sh_body.z - o, sh_body.y - f, 1.0 + o, sh_body.w + 2.0 * f);
    return max(un, min(-join_sd(p), corner_box_sd(p, lip, vec4(0.0))));
}
// A cut sheet and the item it hangs from as one slab, for the lens, the
// ring and the bloom: the body open toward the join (no edge on the line
// they share), round-joined to everything past that line (the item, its
// far sides open too). Only zoomed out, where nothing reports fused edges
// (spans_sd in CAST_FNS reads them otherwise).
bool slab_cut() { return has_join() && sh_fillet.y > 0.5; }
// How far p is past the line the sheet hangs from, toward the sheet
// (negative on the item's side).
float slab_line(vec2 p) {
    vec4 b = sh_body;
    if (sh_join.y + sh_join.w <= b.y + 0.5) return p.y - b.y;
    if (sh_join.y >= b.y + b.w - 0.5) return b.y + b.w - p.y;
    if (sh_join.x + sh_join.z <= b.x + 0.5) return p.x - b.x;
    return b.x + b.z - p.x;
}
float slab_sd(vec2 p) {
    const float big = 1.0e4;
    vec4 b = sh_body;
    if (sh_join.y + sh_join.w <= b.y + 0.5) b = vec4(b.x, b.y - big, b.z, b.w + big);
    else if (sh_join.y >= b.y + b.w - 0.5) b.w += big;
    else if (sh_join.x + sh_join.z <= b.x + 0.5) b = vec4(b.x - big, b.y, b.z + big, b.w);
    else b.z += big;
    return joined_sd(p, corner_box_sd(p, b, sh_corners), slab_line(p));
}
float shape_cover(vec2 p) { return clamp(0.5 - shape_sd(p), 0.0, 1.0); }
// What the item covers: its declared outline when it covers (less the
// cut), else its shape. Mesa inlines every call (the outline's loop with
// it): one call per program, sd reused.
bool ep_covers() { return has_ep() && ep_info.y > 0.5; }
float cover_sd(vec2 p) { return ep_covers() ? ep_cover_sd(p) : shape_sd(p); }
float item_cover(vec2 p) { return clamp(0.5 - cover_sd(p), 0.0, 1.0); }
// The content's cover from cover_sd: a declared outline keeps it
// `ep_info.z` px clear of the edge (the ring and a sliver of glass
// between), fading in over a pixel.
float content_k(float sd) { return ep_covers() ? clamp(-sd - ep_info.z, 0.0, 1.0) : clamp(0.5 - sd, 0.0, 1.0); }
#endif
"#;

/// `#define SHAPED` for a program's outline variant (after the header: a
/// texture shader's `//_DEFINES_` line must stay first).
fn shaped_def(shaped: bool) -> &'static str {
    if shaped { "\n#define SHAPED\n" } else { "" }
}

/// `sample_tex` for a picture drawn smaller than it is (a window in the
/// overview, shrinking into its card): one linear tap reads 2x2 texels, so
/// past 1:1 it skips some, and text and thin lines shimmer as the scale
/// changes. `taps` (elements.rs, `minify_taps`): xy the tap offset (uv), z
/// the grid: 0 four taps, 1 sixteen. The offset grows from nothing at 1:1,
/// so a motion lands in the sharp picture without a step. Zero: one tap.
const MINIFY: &str = r#"
uniform vec3 taps;
vec4 tap_at(vec2 uv) { return sample_tex(clamp(uv, 0.0, 1.0)); }
vec4 tap4(vec2 uv, vec2 o) {
    return (tap_at(uv - o) + tap_at(uv + o) + tap_at(uv + vec2(o.x, -o.y)) + tap_at(uv + vec2(-o.x, o.y))) * 0.25;
}
vec4 sample_area(vec2 uv) {
    if (taps.x + taps.y <= 0.0) return sample_tex(uv);
    if (taps.z < 0.5) return tap4(uv, taps.xy);
    vec2 h = taps.xy * 0.5;
    vec2 c = taps.xy;
    return (tap4(uv - c, h) + tap4(uv + c, h) + tap4(uv + vec2(c.x, -c.y), h) + tap4(uv + vec2(-c.x, c.y), h)) * 0.25;
}
"#;

/// How much of the pixel at `p` (clip box px) the element's own exact box
/// `own` (x0, y0, x1, y1, clip box px) covers: drawn between pixels while
/// it moves, its edges antialiased instead of the texture's edge texels
/// smeared over the whole pixel it was widened to.
const OWN_COVER: &str = r#"
uniform vec4 own;
float own_cover(vec2 p) {
    vec2 a = clamp(min(p - own.xy, own.zw - p) + 0.5, 0.0, 1.0);
    return a.x * a.y;
}
"#;

/// A client surface clipped to its window's rounded rectangle. `xform` maps
/// texture coordinates to the clip box, normalized (xy scale, zw offset).
/// The clip's own edge is antialiased by its cover (no cut at the box: a
/// box between pixels needs its edge pixels part covered).
fn clipped_surface_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "{TEX_HEADER}{MINIFY}{def}{ROUNDING}{SHAPE_FNS}{OWN_COVER}
uniform vec2 geo_size;
uniform float radius;
uniform vec4 xform;
void main() {{
    vec2 g = v_coords * xform.xy + xform.zw;
    vec4 color = sample_area(v_coords);
    vec2 p = g * geo_size;
#if defined(SHAPED)
    float k = content_k(cover_sd(p));
#else
    float k = rounded_cover(p, geo_size, radius);
#endif
    k *= own_cover(p);
    color *= alpha * k;
#if defined(DEBUG_FLAGS)
    if (tint == 1.0) color = vec4(0.0, 0.2, 0.0, 0.2) + color * 0.8;
#endif
    gl_FragColor = color;
}}
"
    )
}

/// A single-pixel buffer (wp_single_pixel_buffer: smithay draws it as a
/// plain solid fill, which the texture override never reaches) clipped the
/// same way: `color` premultiplied, `xform` maps the element to the clip box.
fn clipped_solid_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "precision highp float;{def}
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform vec4 color;
uniform vec2 geo_size;
uniform float radius;
uniform vec4 xform;
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif
{ROUNDING}{SHAPE_FNS}{OWN_COVER}
void main() {{
    vec2 g = v_coords * xform.xy + xform.zw;
    vec2 p = g * geo_size;
#if defined(SHAPED)
    float k = item_cover(p);
#else
    float k = rounded_cover(p, geo_size, radius);
#endif
    gl_FragColor = color * alpha * k * own_cover(p);
}}
"
    )
}

/// A blurred backdrop crop (or a snapshot) shown through the rounded shape,
/// toned as SceneFX tones every blur (brightness, contrast, saturation,
/// noise). `tone.w` > 0 turns the tone on. `edge` > 0 (texture uv per
/// side): zoomed out in the overview, the picture gets a cap past each of
/// its four edges, `edge` wide, mirrored and fading out. `bx` (element px):
/// the exact box it is rounded and cut to, between pixels while it moves.
fn backdrop_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "{TEX_HEADER}{MINIFY}{def}{ROUNDING}{SHAPE_FNS}
uniform vec4 bx;
uniform vec2 geo_size;
uniform float radius;
uniform vec4 xform;
uniform vec4 tone;
uniform float noise;
uniform vec2 edge;
float rand(vec2 co) {{ return fract(sin(dot(co, vec2(12.9898, 78.233))) * 43758.5453); }}
void main() {{
    vec2 g = v_coords * xform.xy + xform.zw;
    float e = 1.0;
    vec4 color;
    if (edge.x > 0.0) {{
        // A cap past each of the picture's four edges, the blur's reach
        // wide: the picture mirrored across the edge (a clamped read
        // smears the edge texels into streaks), fading out to nothing,
        // round at the corners.
        // Centred on the edge, as a blurred edge is: from half the reach inside.
        vec2 d = max(max(-v_coords, v_coords - 1.0) / edge + 0.5, 0.0);
        e = 1.0 - smoothstep(0.0, 1.0, length(d));
        color = e > 0.0 ? sample_tex(clamp(1.0 - abs(1.0 - abs(v_coords)), 0.0, 1.0)) : vec4(0.0);
    }} else {{
        color = sample_area(v_coords);
    }}
    if (tone.w > 0.0 && color.a > 0.001) {{
        vec3 c = color.rgb / color.a;
        c *= tone.x;
        float l = dot(c, vec3(0.2125, 0.7154, 0.0721));
        c = mix(vec3(l), c, tone.z);
        c += (rand(gl_FragCoord.xy) - 0.5) * noise;
        color = vec4(clamp(c, 0.0, 1.0) * color.a, color.a);
    }}
#if defined(SHAPED)
    float k = item_cover(g * geo_size);
#else
    float k = rounded_cover(g * geo_size - bx.xy, bx.zw, radius);
#endif
    gl_FragColor = color * alpha * k * e;
}}
"
    )
}

/// A fused reveal sheet: the fill (with join lip) under the canvas content,
/// both clipped to the SHAPED outline. Used for drop popouts (hero sheets).
/// `fill` is premultiplied. `tone.w` > 0 turns the blur tone on.
fn sheet_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "{TEX_HEADER}{MINIFY}{def}{ROUNDING}{SHAPE_FNS}
uniform vec2 geo_size;
uniform float radius;
uniform vec4 xform;
uniform vec4 tone;
uniform float noise;
uniform vec2 edge;
uniform vec4 fill;      // premultiplied fill color (rgba)
float rand(vec2 co) {{ return fract(sin(dot(co, vec2(12.9898, 78.233))) * 43758.5453); }}
void main() {{
    vec2 g = v_coords * xform.xy + xform.zw;
    float e = 1.0;
    vec4 color;
    if (edge.x > 0.0) {{
        // A cap past each of the picture's four edges, the blur's reach
        // wide: the picture mirrored across the edge (a clamped read
        // smears the edge texels into streaks), fading out to nothing,
        // round at the corners.
        // Centred on the edge, as a blurred edge is: from half the reach inside.
        vec2 d = max(max(-v_coords, v_coords - 1.0) / edge + 0.5, 0.0);
        e = 1.0 - smoothstep(0.0, 1.0, length(d));
        color = e > 0.0 ? sample_tex(clamp(1.0 - abs(1.0 - abs(v_coords)), 0.0, 1.0)) : vec4(0.0);
    }} else {{
        bool in_canvas = v_coords.x >= -0.0001 && v_coords.x <= 1.0001 && v_coords.y >= -0.0001 && v_coords.y <= 1.0001;
        color = in_canvas ? sample_area(clamp(v_coords, 0.0, 1.0)) : vec4(0.0);
    }}
    if (tone.w > 0.0 && color.a > 0.001) {{
        vec3 c = color.rgb / color.a;
        c *= tone.x;
        float l = dot(c, vec3(0.2125, 0.7154, 0.0721));
        c = mix(vec3(l), c, tone.z);
        c += (rand(gl_FragCoord.xy) - 0.5) * noise;
        color = vec4(clamp(c, 0.0, 1.0) * color.a, color.a);
    }}
#if defined(SHAPED)
    float sd = cover_sd(g * geo_size);
    float k = clamp(0.5 - sd, 0.0, 1.0);
    float kc = content_k(sd);
#else
    float k = rounded_cover(g * geo_size, geo_size, radius);
    float kc = k;
#endif
    vec4 c_content = color * (alpha * e * kc);
    vec4 c_fill = fill * (alpha * k);
    gl_FragColor = c_content + c_fill * (1.0 - c_content.a);
}}
"
    )
}

/// One direction of a separable gaussian: `dir` is one texel along the
/// pass (in uv), `sigma` in texels. Taps go in pairs, each pair one linear
/// sample between two texels weighted by both (half the fetches), out to
/// 3 sigma; weights are normalised by their sum. 16 pairs reach sigma ~10;
/// the caller downscales for more (as Skia does).
fn gauss_src() -> String {
    format!(
        "{TEX_HEADER}
uniform vec2 dir;
uniform float sigma;
uniform vec2 uv_max;
vec4 tap(vec2 uv) {{
    return sample_tex(min(uv, uv_max));
}}
void main() {{
    float n = ceil(3.0 * sigma);
    float s2 = 2.0 * sigma * sigma;
    vec4 sum = tap(v_coords);
    float wsum = 1.0;
    for (int i = 0; i < 16; i++) {{
        float k = 1.0 + 2.0 * float(i);
        if (k > n) break;
        float w1 = exp(-k * k / s2);
        float w2 = exp(-(k + 1.0) * (k + 1.0) / s2);
        float w = w1 + w2;
        float o = (k * w1 + (k + 1.0) * w2) / w;
        sum += (tap(v_coords + dir * o) + tap(v_coords - dir * o)) * w;
        wsum += 2.0 * w;
    }}
    gl_FragColor = sum / wsum;
}}
"
    )
}

/// A picture over a box that is turned about the middle of the screen (turn.rs), its edge antialiased.
fn turned_src() -> String {
    format!(
        "{TEX_HEADER}
uniform vec2 screen;
uniform vec2 box;
uniform vec2 turn;
void main() {{
    vec2 p = (v_coords - 0.5) * screen;
    vec2 q = vec2(p.x * turn.x + p.y * turn.y, p.y * turn.x - p.x * turn.y);
    vec2 d = 0.5 * box - abs(q);
    float k = min(clamp(d.x + 0.5, 0.0, 1.0), clamp(d.y + 0.5, 0.0, 1.0));
    if (k <= 0.0) discard;
    gl_FragColor = sample_tex(clamp(q / box + 0.5, 0.0, 1.0)) * k * alpha;
}}
"
    )
}

/// Drop shadow + ambient occlusion of a rounded box (Evan Wallace's
/// closed-form gaussian of a rounded rectangle — what SceneFX's box shadow
/// approximates). Cut out under the caster so glass shows no shadow through
/// itself.
///
/// Variable penumbra: up to four receivers (items under the caster, highest
/// first) each get the shadow at their own height difference, inside their
/// rounded box; elsewhere it falls on the desktop (`drop`, `ao`).
/// The analytic rounded-box shadow, shared by the shadow and the rim.
const SHADOW_FNS: &str = r#"
float gaussian(float x, float sigma) {
    return exp(-(x * x) / (2.0 * sigma * sigma)) / (2.50662827 * sigma);
}
vec2 erf2(vec2 x) {
    vec2 s = sign(x), a = abs(x);
    x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    x *= x;
    return s - s / (x * x);
}
float shadow_x(float x, float y, float sigma, float corner, vec2 half_size) {
    float delta = min(half_size.y - corner - abs(y), 0.0);
    float curved = half_size.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
    vec2 integral = 0.5 + 0.5 * erf2((x + vec2(-curved, curved)) * (0.70710678 / sigma));
    return integral.y - integral.x;
}
float box_shadow(vec2 lower, vec2 upper, vec2 p, float sigma, float corner) {
    vec2 center = (lower + upper) * 0.5;
    vec2 half_size = (upper - lower) * 0.5;
    p -= center;
    float low = p.y - half_size.y;
    float high = p.y + half_size.y;
    float start = clamp(-3.0 * sigma, low, high);
    float end = clamp(3.0 * sigma, low, high);
    float step = (end - start) / 4.0;
    float y = start + step * 0.5;
    float value = 0.0;
    for (int i = 0; i < 4; i++) {
        value += shadow_x(p.x, p.y - y, sigma, corner, half_size) * gaussian(y, sigma) * step;
        y += step;
    }
    return value;
}
float inside(vec2 p, vec4 box, float r) {
    vec2 h = box.zw * 0.5;
    float rr = min(r, min(h.x, h.y));
    vec2 q = abs(p - box.xy - h) - (h - vec2(rr));
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - rr;
    return clamp(0.5 - d, 0.0, 1.0);
}
// look: drop sigma, drop offset (px, away from the light), drop alpha, ao sigma.
float cast_on(vec2 p, vec2 lo, vec2 hi, float corner, vec4 look, float ao_alpha, vec2 to_light) {
    float a = 0.0;
    if (look.z > 0.0) {
        vec2 o = -to_light * look.y;
        a += look.z * box_shadow(lo + o, hi + o, p, max(look.x, 0.5), corner);
    }
    if (ao_alpha > 0.0) {
        a += ao_alpha * box_shadow(lo, hi, p, max(look.w, 0.5), corner);
    }
    return a;
}
// Coverage of the band from `inner` px inside a rounded box's edge to
// `outer` px outside it.
float edge_band(vec2 p, vec4 box, float r, float inner, float outer) {
    vec2 h = box.zw * 0.5;
    float rr = min(r, min(h.x, h.y));
    vec2 q = abs(p - box.xy - h) - (h - vec2(rr));
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - rr;
    return clamp(outer - d + 0.5, 0.0, 1.0) * clamp(d + inner + 0.5, 0.0, 1.0);
}
"#;

/// A baked shadow (render/shadow_cache.rs) drawn with its peers cut out:
/// the bake leaves them out (they move against it in a slide: the bar's
/// islands over a sliding window), so a peer moving costs this cheap test,
/// not a bake. `px` turns v_coords into element px.
fn shadow_cut_src() -> String {
    format!(
        "{TEX_HEADER}{SHADOW_FNS}
uniform vec2 px;
uniform float two_level;
uniform float nrecv;
uniform vec4 recv0;
uniform vec4 recv1;
uniform vec4 recv2;
uniform vec4 recv3;
uniform vec4 recv_radius;
uniform vec4 recv_ring_in;
uniform vec4 recv_ring_out;
uniform float npeer;
uniform vec4 peer0;
uniform vec4 peer1;
uniform vec4 peer2;
uniform vec4 peer3;
uniform vec4 peer4;
uniform vec4 peer5;
uniform vec4 peer6;
uniform vec4 peer7;
uniform vec4 peer_radius0;
uniform vec4 peer_radius1;
void main() {{
    vec2 p = v_coords * px;
    float cut = 0.0;
    if (npeer > 0.5) cut = max(cut, inside(p, peer0, peer_radius0.x));
    if (npeer > 1.5) cut = max(cut, inside(p, peer1, peer_radius0.y));
    if (npeer > 2.5) cut = max(cut, inside(p, peer2, peer_radius0.z));
    if (npeer > 3.5) cut = max(cut, inside(p, peer3, peer_radius0.w));
    if (npeer > 4.5) cut = max(cut, inside(p, peer4, peer_radius1.x));
    if (npeer > 5.5) cut = max(cut, inside(p, peer5, peer_radius1.y));
    if (npeer > 6.5) cut = max(cut, inside(p, peer6, peer_radius1.z));
    if (npeer > 7.5) cut = max(cut, inside(p, peer7, peer_radius1.w));
    if (two_level > 0.5) {{
        vec2 rg = sample_tex(v_coords).rg;
        float k = 0.0;
        if (nrecv > 0.5) {{
            k = max(k, inside(p, recv0, recv_radius.x));
            cut = max(cut, edge_band(p, recv0, recv_radius.x, recv_ring_in.x, recv_ring_out.x));
        }}
        if (nrecv > 1.5) {{
            k = max(k, inside(p, recv1, recv_radius.y));
            cut = max(cut, edge_band(p, recv1, recv_radius.y, recv_ring_in.y, recv_ring_out.y));
        }}
        if (nrecv > 2.5) {{
            k = max(k, inside(p, recv2, recv_radius.z));
            cut = max(cut, edge_band(p, recv2, recv_radius.z, recv_ring_in.z, recv_ring_out.z));
        }}
        if (nrecv > 3.5) {{
            k = max(k, inside(p, recv3, recv_radius.w));
            cut = max(cut, edge_band(p, recv3, recv_radius.w, recv_ring_in.w, recv_ring_out.w));
        }}
        float a = mix(rg.r, rg.g, k) * (1.0 - cut) * alpha;
        gl_FragColor = vec4(0.0, 0.0, 0.0, a);
    }} else {{
        gl_FragColor = sample_tex(v_coords) * (1.0 - cut) * alpha;
    }}
}}
"
    )
}

/// A stack's shadow picture (render/stack.rs): the smallest box with these corners, its shadow at
/// up to eight heights, four to a page (a channel each), the second page under the first.
fn shadow_patch_make_src() -> String {
    format!(
        "
precision highp float;
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform vec4 caster;
uniform float radius;
uniform float side;
uniform vec2 to_light;
uniform vec4 look0;
uniform vec4 look1;
uniform vec4 look2;
uniform vec4 look3;
uniform vec4 look4;
uniform vec4 look5;
uniform vec4 look6;
uniform vec4 look7;
uniform vec4 ao0;
uniform vec4 ao1;
{SHADOW_FNS}
float at(vec2 p, vec4 look, float ao) {{
    return clamp(cast_on(p, caster.xy, caster.xy + caster.zw, radius, look, ao, to_light), 0.0, 1.0);
}}
void main() {{
    vec2 p = v_coords * size;
    if (p.y < side) {{
        gl_FragColor = vec4(at(p, look0, ao0.x), at(p, look1, ao0.y), at(p, look2, ao0.z), at(p, look3, ao0.w));
    }} else {{
        p.y -= side;
        gl_FragColor = vec4(at(p, look4, ao1.x), at(p, look5, ao1.y), at(p, look6, ao1.z), at(p, look7, ao1.w));
    }}
}}
"
    )
}

/// That picture stretched over a box of any size: its corners as they are, its middle row and
/// column over all between them. Which height shows where: the highest receiver's under the pixel,
/// else the desktop's.
fn shadow_patch_src() -> String {
    let mut recv = String::new();
    let mut body = String::new();
    // Lowest first, so the highest one under the pixel wins.
    for k in (0..super::stack::MAX_STACK_RECEIVERS).rev() {
        recv += &format!("uniform vec4 recv{k};\nuniform vec4 info{k}; // radius, rim band inside and outside its edge, height\n");
        body += &format!(
            "    if (nrecv > {k}.5) {{
        a = mix(a, level(lo, hi, info{k}.w), inside(p, recv{k}, info{k}.x));
        cut = max(cut, edge_band(p, recv{k}, info{k}.x, info{k}.y, info{k}.z));
    }}\n"
        );
    }
    format!(
        "{TEX_HEADER}{SHADOW_FNS}
uniform vec2 px;
uniform vec4 caster;
uniform float radius;
uniform vec4 patch_px; // corner's reach inside, outside, a page's side, pages
uniform vec2 line;     // a dark line round it: px, darkness
uniform float nrecv;
{recv}
uniform float npeer;
uniform vec4 peer0;
uniform vec4 peer1;
uniform vec4 peer2;
uniform vec4 peer3;
uniform vec4 peer4;
uniform vec4 peer5;
uniform vec4 peer6;
uniform vec4 peer7;
uniform vec4 peer_radius0;
uniform vec4 peer_radius1;
// Along one side: where the picture has it.
float fold(float p, float from, float len) {{
    float a = p - from;
    float b = from + len - p;
    return a < patch_px.x ? a + patch_px.y : (b < patch_px.x ? patch_px.z - b - patch_px.y : 0.5 * patch_px.z);
}}
float level(vec4 lo, vec4 hi, float k) {{
    vec4 v = k < 3.5 ? lo : hi;
    float c = k < 3.5 ? k : k - 4.0;
    return c < 0.5 ? v.r : (c < 1.5 ? v.g : (c < 2.5 ? v.b : v.a));
}}
void main() {{
    vec2 p = v_coords * px;
    float side = patch_px.z;
    vec2 q = clamp(vec2(fold(p.x, caster.x, caster.z), fold(p.y, caster.y, caster.w)), 0.5, side - 0.5);
    vec4 lo = sample_tex(vec2(q.x, q.y) / vec2(side, side * patch_px.w));
    vec4 hi = patch_px.w > 1.5 ? sample_tex(vec2(q.x, q.y + side) / vec2(side, side * patch_px.w)) : vec4(0.0);
    float a = lo.r;
    float cut = 0.0;
{body}
    a = max(a * (1.0 - cut), line.y * edge_band(p, caster, radius, 0.0, line.x));
    float gone = inside(p, caster, radius);
    if (npeer > 0.5) gone = max(gone, inside(p, peer0, peer_radius0.x));
    if (npeer > 1.5) gone = max(gone, inside(p, peer1, peer_radius0.y));
    if (npeer > 2.5) gone = max(gone, inside(p, peer2, peer_radius0.z));
    if (npeer > 3.5) gone = max(gone, inside(p, peer3, peer_radius0.w));
    if (npeer > 4.5) gone = max(gone, inside(p, peer4, peer_radius1.x));
    if (npeer > 5.5) gone = max(gone, inside(p, peer5, peer_radius1.y));
    if (npeer > 6.5) gone = max(gone, inside(p, peer6, peer_radius1.z));
    if (npeer > 7.5) gone = max(gone, inside(p, peer7, peer_radius1.w));
    gl_FragColor = vec4(0.0, 0.0, 0.0, a * (1.0 - gone) * alpha);
}}
"
    )
}

fn shadow_src(shaped: bool) -> String {
    let header = r#"
precision highp float;
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform vec4 caster;   // x, y, w, h in element px
uniform float radius;
uniform vec3 drop;     // sigma, offset (away from the light), alpha
uniform vec3 ao;       // sigma, -, alpha
uniform vec2 to_light; // unit screen direction toward the light
uniform float nrecv;
uniform vec4 recv0;    // receiver boxes, element px
uniform vec4 recv1;
uniform vec4 recv2;
uniform vec4 recv3;
uniform vec4 recv_look0; // drop sigma, drop offset y, drop alpha, ao sigma
uniform vec4 recv_look1;
uniform vec4 recv_look2;
uniform vec4 recv_look3;
uniform vec4 recv_radius;
uniform vec4 recv_ao;  // ao alpha per receiver
uniform vec4 recv_ring_in;  // each receiver's rim band: px inside its edge
uniform vec4 recv_ring_out; // ... and px outside it
uniform float npeer;   // things at the caster's height or above: no shadow inside
uniform vec4 peer0;
uniform vec4 peer1;
uniform vec4 peer2;
uniform vec4 peer3;
uniform vec4 peer4;
uniform vec4 peer5;
uniform vec4 peer6;
uniform vec4 peer7;
uniform vec4 peer_radius0;
uniform vec4 peer_radius1;
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif
"#;
    let main = r#"
#if defined(SHAPED)
// A box hanging from a join (a sheet from the bar) casts from its outline,
// the fillets' concave edges included: the outline's soft shadow (an edge's
// gaussian over its distance field) less the join's, which the bar casts
// itself at the same height. Without a join, the plain box's.
float soft(float sd, float sigma) { return 0.5 - 0.5 * erf2(vec2(sd * 0.70710678 / sigma, 0.0)).x; }
float shape_shadow(vec2 q, float sigma) {
    // A covering declared outline (a drop fusing with the bar, its bridge
    // and flares): its own soft shadow less the cut's (the bar, in the
    // outline too, casts its own).
    if (ep_covers()) {
        float own = soft(ep_eval(q).x, sigma);
        return ep_cut.z > 0.0 ? max(own - soft(ep_cut_sd(q), sigma), 0.0) : own;
    }
    float j = join_sd(q);
    float u = joined_sd(q, corner_box_sd(q, sh_body, sh_corners), j);
    return max(soft(u, sigma) - soft(j, sigma), 0.0);
}
float cast_at(vec2 p, vec2 lo, vec2 hi, float corner, vec4 look, float ao_alpha, vec2 to_light) {
    if (!has_join() && !ep_covers()) return cast_on(p, lo, hi, corner, look, ao_alpha, to_light);
    if (!ep_covers() && (sh_body.z < 0.5 || sh_body.w < 0.5)) return 0.0;
    float a = 0.0;
    if (look.z > 0.0) a += look.z * shape_shadow(p + to_light * look.y, max(look.x, 0.5));
    if (ao_alpha > 0.0) a += ao_alpha * shape_shadow(p, max(look.w, 0.5));
    return a;
}
#else
float cast_at(vec2 p, vec2 lo, vec2 hi, float corner, vec4 look, float ao_alpha, vec2 to_light) {
    return cast_on(p, lo, hi, corner, look, ao_alpha, to_light);
}
#endif
void main() {
    vec2 p = v_coords * size;
    vec2 lo = caster.xy;
    vec2 hi = caster.xy + caster.zw;
    float corner = min(radius, 0.5 * min(caster.z, caster.w));
    if (nrecv < -0.5) {
        float a0 = cast_at(p, lo, hi, corner, vec4(drop.x, drop.y, drop.z, ao.x), ao.z, to_light);
        float a1 = cast_at(p, lo, hi, corner, recv_look0, recv_ao.x, to_light);
#if defined(SHAPED)
        float cov = 1.0 - item_cover(p);
#else
        float cov = 1.0 - inside(p, caster, radius);
#endif
        gl_FragColor = vec4(clamp(a0, 0.0, 1.0) * cov, clamp(a1, 0.0, 1.0) * cov, 0.0, 1.0);
        return;
    }
    float a = cast_at(p, lo, hi, corner, vec4(drop.x, drop.y, drop.z, ao.x), ao.z, to_light);
    // Lowest receiver first, so the highest one under p wins.
    float k;
    if (nrecv > 3.5) {
        k = inside(p, recv3, recv_radius.w);
        if (k > 0.0) a = mix(a, cast_at(p, lo, hi, corner, recv_look3, recv_ao.w, to_light), k);
    }
    if (nrecv > 2.5) {
        k = inside(p, recv2, recv_radius.z);
        if (k > 0.0) a = mix(a, cast_at(p, lo, hi, corner, recv_look2, recv_ao.z, to_light), k);
    }
    if (nrecv > 1.5) {
        k = inside(p, recv1, recv_radius.y);
        if (k > 0.0) a = mix(a, cast_at(p, lo, hi, corner, recv_look1, recv_ao.y, to_light), k);
    }
    if (nrecv > 0.5) {
        k = inside(p, recv0, recv_radius.x);
        if (k > 0.0) a = mix(a, cast_at(p, lo, hi, corner, recv_look0, recv_ao.x, to_light), k);
    }
    // The receivers' rims carry light through: a shadow never darkens
    // them here (each rim shades its own reflection, see glass_src).
    float cut = 0.0;
    if (nrecv > 0.5) cut = max(cut, edge_band(p, recv0, recv_radius.x, recv_ring_in.x, recv_ring_out.x));
    if (nrecv > 1.5) cut = max(cut, edge_band(p, recv1, recv_radius.y, recv_ring_in.y, recv_ring_out.y));
    if (nrecv > 2.5) cut = max(cut, edge_band(p, recv2, recv_radius.z, recv_ring_in.z, recv_ring_out.z));
    if (nrecv > 3.5) cut = max(cut, edge_band(p, recv3, recv_radius.w, recv_ring_in.w, recv_ring_out.w));
    // Nothing at the caster's height or higher takes its shadow.
    if (npeer > 0.5) cut = max(cut, inside(p, peer0, peer_radius0.x));
    if (npeer > 1.5) cut = max(cut, inside(p, peer1, peer_radius0.y));
    if (npeer > 2.5) cut = max(cut, inside(p, peer2, peer_radius0.z));
    if (npeer > 3.5) cut = max(cut, inside(p, peer3, peer_radius0.w));
    if (npeer > 4.5) cut = max(cut, inside(p, peer4, peer_radius1.x));
    if (npeer > 5.5) cut = max(cut, inside(p, peer5, peer_radius1.y));
    if (npeer > 6.5) cut = max(cut, inside(p, peer6, peer_radius1.z));
    if (npeer > 7.5) cut = max(cut, inside(p, peer7, peer_radius1.w));
#if defined(SHAPED)
    // Nothing under the whole outline (fillets included; a covering
    // declared outline's, less its cut).
    a = clamp(a, 0.0, 1.0) * (1.0 - item_cover(p)) * (1.0 - cut);
#else
    a = clamp(a, 0.0, 1.0) * (1.0 - inside(p, caster, radius)) * (1.0 - cut);
#endif
    vec4 color = vec4(0.0, 0.0, 0.0, a * alpha);
#if defined(DEBUG_FLAGS)
    if (tint == 1.0) color = vec4(0.0, 0.2, 0.0, 0.2) + color * 0.8;
#endif
    gl_FragColor = color;
}
"#;
    let def = shaped_def(shaped);
    format!("{header}{def}{SHADOW_FNS}{SHAPE_FNS}{main}")
}


/// The items above an edge whose shadows fall on it (element px, highest
/// first), and how much of the light reaching a point they block. Needs
/// SHADOW_FNS and `to_light`.
const CAST_FNS: &str = r#"
uniform float ncast;
uniform vec4 cast0;
uniform vec4 cast1;
uniform vec4 cast2;
uniform vec4 cast3;
uniform vec4 cast_look0; // drop sigma, drop offset, drop alpha, ao sigma
uniform vec4 cast_look1;
uniform vec4 cast_look2;
uniform vec4 cast_look3;
uniform vec4 cast_radius;
uniform vec4 cast_ao;
float shade_at(vec2 p) {
    float a = 0.0;
    if (ncast > 0.5) a += cast_on(p, cast0.xy, cast0.xy + cast0.zw, min(cast_radius.x, 0.5 * min(cast0.z, cast0.w)), cast_look0, cast_ao.x, to_light);
    if (ncast > 1.5) a += cast_on(p, cast1.xy, cast1.xy + cast1.zw, min(cast_radius.y, 0.5 * min(cast1.z, cast1.w)), cast_look1, cast_ao.y, to_light);
    if (ncast > 2.5) a += cast_on(p, cast2.xy, cast2.xy + cast2.zw, min(cast_radius.z, 0.5 * min(cast2.z, cast2.w)), cast_look2, cast_ao.z, to_light);
    if (ncast > 3.5) a += cast_on(p, cast3.xy, cast3.xy + cast3.zw, min(cast_radius.w, 0.5 * min(cast3.z, cast3.w)), cast_look3, cast_ao.w, to_light);
    return clamp(a, 0.0, 1.0);
}
vec4 side_flags(float c) {
    return vec4(1.0 - step(0.5, abs(c - 1.0)), 1.0 - step(0.5, abs(c - 2.0)),
                1.0 - step(0.5, abs(c - 3.0)), 1.0 - step(0.5, abs(c - 4.0)));
}
// Box b run on past each side flagged in s (l t r b).
vec4 grow_sides(vec4 b, vec4 s) {
    const float big = 1.0e4;
    return vec4(b.xy - big * s.xy, b.zw + big * (s.xy + s.zw));
}
// How far p is past box b's side c (1 left, 2 top, 3 right, 4 bottom; outward).
float past_side(vec2 p, vec4 b, float c) {
    if (c < 1.5) return b.x - p.x;
    if (c < 2.5) return b.y - p.y;
    if (c < 3.5) return p.x - b.x - b.z;
    return p.y - b.y - b.w;
}
// The plain box's edge (one radius): its distance and outward normal.
float box_edge(vec2 px, vec4 b, float radius, out vec2 n) {
    vec2 h = b.zw * 0.5;
    vec2 p = px - b.xy - h;
    float r = min(radius, min(h.x, h.y));
    vec2 q = abs(p) - (h - vec2(r));
    n = (q.x > 0.0 && q.y > 0.0) ? normalize(q) : (q.x > q.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    n *= vec2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}
// Reported fused edges (node_fused_edges), sorted per frame:
//  - fwide (l t r b): a side another surface carries on from the whole way
//    along (the screen; the bar past a sheet's foot), its fillet (< 0:
//    none). The box is opened past it and round-joined with the half-plane
//    beyond: inside or out, no edge on that side, the sides beside it
//    bending into the neighbour through the fillet (straight off the
//    screen at fillet 0).
//  - fspan0/1 (side, from, to, fillet; nfspan of them): a stretch of a side
//    a narrower surface carries on from (a sheet out of the bar). The box is
//    opened past that side and cut by its line round-joined with a slab
//    past the stretch (run on through the item: no line under it).
// The lens displaces across the nearest edge that is left.
uniform vec4 fwide;
uniform float nfspan;
uniform vec4 fspan0;
uniform vec4 fspan1;
bool has_spans() { return nfspan > 0.5 || max(max(fwide.x, fwide.y), max(fwide.z, fwide.w)) >= 0.0; }
vec4 span_slab(vec4 b, vec4 sp) {
    const float big = 1.0e4;
    if (sp.x < 1.5 || (sp.x > 2.5 && sp.x < 3.5)) return vec4(b.x - big, sp.y, 2.0 * big + b.z, sp.z - sp.y);
    return vec4(sp.y, b.y - big, sp.z - sp.y, 2.0 * big + b.w);
}
float wide_join(vec2 p, float d, vec4 b, float side, float f) {
    if (f < 0.0) return d;
    float h = -past_side(p, b, side);
    return f > 0.0 ? round_union(d, h, f) : min(d, h);
}
float part_join(vec2 p, float t, vec4 b, vec4 sp) {
    float j = corner_box_sd(p, span_slab(b, sp), vec4(0.0));
    return sp.w > 0.0 ? round_union(t, j, sp.w) : min(t, j);
}
float spans_sd(vec2 p, vec4 b, vec4 r4) {
    vec4 open = step(0.0, fwide);
    if (nfspan > 0.5) open += side_flags(fspan0.x);
    if (nfspan > 1.5) open += side_flags(fspan1.x);
    float sd = corner_box_sd(p, grow_sides(b, clamp(open, 0.0, 1.0)), r4);
    sd = wide_join(p, sd, b, 1.0, fwide.x);
    sd = wide_join(p, sd, b, 2.0, fwide.y);
    sd = wide_join(p, sd, b, 3.0, fwide.z);
    sd = wide_join(p, sd, b, 4.0, fwide.w);
    bool same = nfspan > 1.5 && abs(fspan0.x - fspan1.x) < 0.5;
    if (nfspan > 0.5) {
        float t = part_join(p, past_side(p, b, fspan0.x), b, fspan0);
        if (same) t = part_join(p, t, b, fspan1);
        sd = max(sd, t);
    }
    if (nfspan > 1.5 && !same) sd = max(sd, part_join(p, past_side(p, b, fspan1.x), b, fspan1));
    return sd;
}
vec2 spans_n(vec2 p, vec4 b, vec4 r4) {
    vec2 n = vec2(spans_sd(p + vec2(0.5, 0.0), b, r4) - spans_sd(p - vec2(0.5, 0.0), b, r4),
                  spans_sd(p + vec2(0.0, 0.5), b, r4) - spans_sd(p - vec2(0.0, 0.5), b, r4));
    return dot(n, n) > 1e-8 ? normalize(n) : vec2(0.0, -1.0);
}
// The share of the edge at e (half a pixel in) this item glows: none past
// a side a neighbour carries on from (the whole side, or a stretch of it
// and its fillets): the neighbour's side of the join, which glows it.
float span_part(vec2 e, vec4 b, vec4 sp) {
    float a = (sp.x < 1.5 || (sp.x > 2.5 && sp.x < 3.5)) ? e.y : e.x;
    float inside = step(sp.y - sp.w - 1.0, a) * step(a, sp.z + sp.w + 1.0);
    return inside * clamp(past_side(e, b, sp.x) + 0.5, 0.0, 1.0);
}
float span_owns(vec2 e, vec4 b) {
    float w = 0.0;
    if (fwide.x >= 0.0) w = max(w, clamp(past_side(e, b, 1.0) + 0.5, 0.0, 1.0));
    if (fwide.y >= 0.0) w = max(w, clamp(past_side(e, b, 2.0) + 0.5, 0.0, 1.0));
    if (fwide.z >= 0.0) w = max(w, clamp(past_side(e, b, 3.0) + 0.5, 0.0, 1.0));
    if (fwide.w >= 0.0) w = max(w, clamp(past_side(e, b, 4.0) + 0.5, 0.0, 1.0));
    if (nfspan > 0.5) w = max(w, span_part(e, b, fspan0));
    if (nfspan > 1.5) w = max(w, span_part(e, b, fspan1));
    return 1.0 - w;
}
"#;

/// The rim's light (glass_rim.cpp's RimStyle): the reflection of the light
/// off an edge facing it, what the rim's tint lets through, and the
/// transmitted picture's colour pushed up (Theme.rimTone). Needs `light`
/// (specular, shininess, back light) and `rim_tint`.
const RIM_LIGHT_FNS: &str = r#"
float highlight(float facing, float n) {
    return clamp(light.x * (pow(max(facing, 0.0), n) + light.z * pow(max(-facing, 0.0), n)), 0.0, 1.0);
}
float through(float s) {
    float ta = clamp(rim_tint.a, 0.0, 0.999);
    return clamp((1.0 - s) * (1.0 - ta) / max(1.0 - ta * (1.0 - s), 1e-4), 0.0, 1.0);
}
vec3 rim_tone(vec3 c) {
    float l = dot(c, vec3(0.2125, 0.7154, 0.0721));
    return clamp(mix(vec3(l), c, 1.35) * 1.08, 0.0, 1.0);
}
"#;

/// An item's glass: its blur map (the cached desktop picture's crop, or a
/// live blur) through the rounded shape, toned as `backdrop_src`, with the
/// glass's edge made in the same read:
///
/// The lens: within `lens.x` px of the edge the read bends inward, up to
/// `lens.y` px at the edge itself (thick glass; it only ever reads inside
/// the box, so the map needs no margin).
///
/// The ring (glass_rim.cpp's split ring), `lens.w` px wide: what the bent
/// read shows, toned up, at (1 - ta)(1 - s), the tint (the focused colour
/// at focus_tint, else white at the lift) at ta(1 - s), and the reflection
/// s of the light, which the casters above shade; the transmission shines
/// on under them. A live blur's layer is see-through where nothing is
/// under it: the ring is scaled by the layer's alpha, so the two layers of
/// a live glass (the cached one below) add up to one ring.
fn glass_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "{TEX_HEADER}{def}{ROUNDING}{SHADOW_FNS}{SHAPE_FNS}
uniform vec2 geo_size;
uniform float radius;
uniform vec4 xform;
uniform vec4 tone;
uniform float noise;
uniform vec2 edge;
uniform vec4 lens;      // band px, bend px, curve, ring px
uniform float lens_split; // 0..1: chromatic RGB split on lens bend
uniform vec4 light;     // specular, shininess, back light, -
uniform vec4 rim_tint;  // rgb, strength
uniform vec2 to_light;  // unit screen direction toward the light
{CAST_FNS}{RIM_LIGHT_FNS}
float rand(vec2 co) {{ return fract(sin(dot(co, vec2(12.9898, 78.233))) * 43758.5453); }}
vec4 sample_glass(vec2 uv, float edge_x) {{
    if (edge_x > 0.0) {{
        return sample_tex(clamp(1.0 - abs(1.0 - abs(uv)), 0.0, 1.0));
    }}
    return sample_tex(uv);
}}
void main() {{
    vec2 g = v_coords * xform.xy + xform.zw;
    vec2 px = g * geo_size;
    // The edge: its distance (negative inside) and outward normal.
    vec2 n;
#if defined(SHAPED)
    float sd;
    if (has_ep()) {{
        // A declared outline: its exact distance, no edge where a neighbour carries on.
        vec3 en = ep_eval(px);
        sd = en.x;
        n = en.yz;
    }} else if (has_spans()) {{
        // Its fused edges: the box joined with what carries on past them.
        sd = spans_sd(px, sh_body, sh_corners);
        n = spans_n(px, sh_body, sh_corners);
    }} else if (slab_cut()) {{
        // A sheet with no fused edges (zoomed out): one slab with the item
        // it hangs from (no edge on the line they share).
        sd = slab_sd(px);
        n = vec2(slab_sd(px + vec2(0.5, 0.0)) - slab_sd(px - vec2(0.5, 0.0)),
                 slab_sd(px + vec2(0.0, 0.5)) - slab_sd(px - vec2(0.0, 0.5)));
        n = dot(n, n) > 1e-8 ? normalize(n) : vec2(0.0, -1.0);
    }} else {{
        sd = shape_sd(px);
        n = vec2(shape_sd(px + vec2(0.5, 0.0)) - shape_sd(px - vec2(0.5, 0.0)),
                 shape_sd(px + vec2(0.0, 0.5)) - shape_sd(px - vec2(0.0, 0.5)));
        n = dot(n, n) > 1e-8 ? normalize(n) : vec2(0.0, -1.0);
    }}
    float k = ep_covers() ? clamp(0.5 - ep_cover_of(sd, px), 0.0, 1.0) : shape_cover(px);
#else
    vec4 bb = vec4(0.0, 0.0, geo_size);
    float sd;
    if (has_spans()) {{
        vec4 r4 = vec4(min(radius, 0.5 * min(geo_size.x, geo_size.y)));
        sd = spans_sd(px, bb, r4);
        n = spans_n(px, bb, r4);
    }} else {{
        sd = box_edge(px, bb, radius, n);
    }}
    float k = rounded_cover(px, geo_size, radius);
#endif
    float keep = 1.0;
    // The lens: nothing at the band's inner side, the whole bend at the edge.
    vec2 bend = vec2(0.0);
    float t = 0.0;
    if (lens.y > 0.0 && lens.x > 0.0) {{
        t = clamp(1.0 + sd / lens.x, 0.0, 1.0) * keep;
        bend = n * (lens.y * pow(t, max(lens.z, 1.0))) / (geo_size * xform.xy);
    }}
    vec2 uv = v_coords - bend;
    float e = 1.0;
    if (edge.x > 0.0) {{
        // A cap past each of the picture's four edges, the blur's reach
        // wide: the picture mirrored across the edge (a clamped read
        // smears the edge texels into streaks), fading out to nothing,
        // round at the corners.
        // Centred on the edge, as a blurred edge is: from half the reach inside.
        vec2 d = max(max(-v_coords, v_coords - 1.0) / edge + 0.5, 0.0);
        e = 1.0 - smoothstep(0.0, 1.0, length(d));
    }}
    vec4 color;
    if (e <= 0.0) {{
        color = vec4(0.0);
    }} else if (lens_split > 0.0 && t > 0.0) {{
        // Wavelength-dependent refraction: blue bends more than red.
        float disp = 0.22 * lens_split;
        vec4 cr = sample_glass(v_coords - bend * (1.0 - disp), edge.x);
        vec4 cg = sample_glass(uv, edge.x);
        vec4 cb = sample_glass(v_coords - bend * (1.0 + disp), edge.x);
        float r = cr.a > 0.001 ? cr.r / cr.a : 0.0;
        float g = cg.a > 0.001 ? cg.g / cg.a : 0.0;
        float b = cb.a > 0.001 ? cb.b / cb.a : 0.0;
        color = vec4(vec3(r, g, b) * cg.a, cg.a);
    }} else {{
        color = sample_glass(uv, edge.x);
    }}
    if (tone.w > 0.0 && color.a > 0.001) {{
        vec3 c = color.rgb / color.a;
        c *= tone.x;
        float l = dot(c, vec3(0.2125, 0.7154, 0.0721));
        c = mix(vec3(l), c, tone.z);
        c += (rand(gl_FragCoord.xy) - 0.5) * noise;
        color = vec4(clamp(c, 0.0, 1.0) * color.a, color.a);
    }}
    // The ring.
    float band = lens.w > 0.0 ? clamp(lens.w + sd + 0.5, 0.0, 1.0) * keep : 0.0;
    if (band > 0.0 && color.a > 0.001) {{
        float s = highlight(dot(n, to_light), light.y);
        // Reflection is light arriving at the edge: a shadow above blocks it.
        float lit_frac = ncast > 0.5 ? 1.0 - shade_at(px) : 1.0;
        float ta = rim_tint.a;
        vec3 pic = rim_tone(color.rgb / color.a);
        vec3 ring_c = pic * (1.0 - ta) * (1.0 - s) + rim_tint.rgb * ta * (1.0 - s) + vec3(s) * lit_frac;
        color.rgb = mix(color.rgb, clamp(ring_c, 0.0, 1.0) * color.a, band);
    }}
    gl_FragColor = color * alpha * k * e;
}}
"
    )
}

/// The edge bloom (scenefx-edge-bloom.patch, edge_bloom.frag), its own
/// pass over an item's content: every pixel within the reach of the edge,
/// either side, takes the edge's light at its nearest point on the edge
/// line and adds it (alpha 0). Two lights:
///  - reflected: the light's white where the edge faces it, as much as the
///    ring shows, shaded by the casters above;
///  - transmitted: the blur map's colour at that point of the edge (`tex`,
///    read a pixel inside the glass; `glow.y` 0 without a map), lit either
///    way, `glow.x` scaling it on the edge facing away.
/// Brightest on the line, falling off exponentially to exactly nothing at
/// the reach.
fn bloom_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "{TEX_HEADER}{def}{SHADOW_FNS}{SHAPE_FNS}
uniform vec4 xform;     // uv -> 0..1 over the area
uniform vec2 area;      // the area, px
uniform vec4 bx;        // the glass's box in the area, px
uniform float radius;   // its corner radius, px
uniform vec4 light;     // specular, shininess, back light, -
uniform vec4 rim_tint;  // rgb, strength
uniform vec4 bloom;     // strength, reach px, lambda, fall floor
uniform vec4 glow;      // the far edge's glow, transmitted share, reflect scale, all_sides
uniform vec2 to_light;  // unit screen direction toward the light
uniform vec4 tone;      // the glass's tone (backdrop_src)
uniform vec4 lens;      // the glass's lens: band px, bend px, curve, ring px
uniform vec4 lum;       // the luminance knee: threshold, knee, slope, on
{CAST_FNS}{RIM_LIGHT_FNS}
// The blur map at p (area px), toned as the glass tones it.
vec3 behind(vec2 p) {{
    vec4 c = sample_tex((p / area - xform.zw) / xform.xy);
    if (c.a <= 0.001) return vec3(0.0);
    vec3 v = c.rgb / c.a;
    if (tone.w > 0.0) {{
        v *= tone.x;
        float l = dot(v, vec3(0.2125, 0.7154, 0.0721));
        v = clamp(mix(vec3(l), v, tone.z), 0.0, 1.0);
    }}
    return v;
}}
// The ring's transmitted colour at the edge point e (on the edge, normal
// n): what the glass's ring pixel there shows (its middle, ring px wide
// inside the edge), the lens's displaced read, toned up.
vec3 ring_at(vec2 e, vec2 n) {{
    float rd = -(0.5 * max(lens.w, 1.0) + 0.25);
    vec2 p = e + n * rd;
    if (lens.y > 0.0 && lens.x > 0.0) {{
        float t = clamp(1.0 + rd / lens.x, 0.0, 1.0);
        p -= n * (lens.y * pow(t, max(lens.z, 1.0)));
    }}
    return rim_tone(behind(p));
}}
// The soft knee (as a game bloom's bright pass), as a share of white's:
// white edges glow as before, dim ones fade out below the threshold.
float knee(float l) {{
    float t = lum.x, k = max(lum.y, 1e-4);
    float s = clamp(l - t + k, 0.0, 2.0 * k);
    float w = max(s * s / (4.0 * k), l - t) / max(l, 1e-4);
    float s1 = clamp(1.0 - t + k, 0.0, 2.0 * k);
    float w1 = max(s1 * s1 / (4.0 * k), 1.0 - t);
    return clamp(w / max(w1, 1e-4), 0.0, 1.0);
}}
void main() {{
    vec2 px = (v_coords * xform.xy + xform.zw) * area;
    // The edge, as the glass reads it, and the share of it this item glows.
    vec2 n;
    float sd;
    float keep = 1.0;
#if defined(SHAPED)
    if (has_ep()) {{
        vec3 en = ep_eval(px);
        sd = en.x;
        n = en.yz;
        keep = ep_owns(px - n * (sd + 0.5), sh_body, 0.0);
    }} else if (has_spans()) {{
        sd = spans_sd(px, sh_body, sh_corners);
        n = spans_n(px, sh_body, sh_corners);
        keep = span_owns(px - n * (sd + 0.5), sh_body);
    }} else if (slab_cut()) {{
        sd = slab_sd(px);
        n = vec2(slab_sd(px + vec2(0.5, 0.0)) - slab_sd(px - vec2(0.5, 0.0)),
                 slab_sd(px + vec2(0.0, 0.5)) - slab_sd(px - vec2(0.0, 0.5)));
        n = dot(n, n) > 1e-8 ? normalize(n) : vec2(0.0, -1.0);
        keep = clamp(slab_line(px - n * (sd + 0.5)) + 0.5, 0.0, 1.0);
    }} else {{
        sd = shape_sd(px);
        n = vec2(shape_sd(px + vec2(0.5, 0.0)) - shape_sd(px - vec2(0.5, 0.0)),
                 shape_sd(px + vec2(0.0, 0.5)) - shape_sd(px - vec2(0.0, 0.5)));
        n = dot(n, n) > 1e-8 ? normalize(n) : vec2(0.0, -1.0);
    }}
#else
    if (has_spans()) {{
        vec4 r4 = vec4(min(radius, 0.5 * min(bx.z, bx.w)));
        sd = spans_sd(px, bx, r4);
        n = spans_n(px, bx, r4);
        keep = span_owns(px - n * (sd + 0.5), bx);
    }} else {{
        sd = box_edge(px, bx, radius, n);
    }}
#endif
    // Off the line through the edge pixels' centres.
    vec3 c = vec3(0.0);
    float d = abs(sd + 0.5);
    if (bloom.x > 0.0 && d < bloom.y) {{
        float f = max(0.0, (exp(-d / bloom.z) - bloom.w) / (1.0 - bloom.w));
        float facing = dot(n, to_light);
        float s = highlight(facing, light.y);
        float lit_frac = ncast > 0.5 ? 1.0 - shade_at(px) : 1.0;
        float spec = max(light.x, 1e-4);
        float s_front = clamp(light.x * pow(max(facing, 0.0), light.y), 0.0, 1.0);
        vec3 lightc = glow.z * (1.0 - through(s_front)) * lit_frac * vec3(1.0) * f;
        if (glow.y > 0.0) {{
            // Spread along the edge tangent proportionally to distance so
            // transmitted colour fans out in 2D rather than streaking along n.
            vec2 e = px - n * sd;
            vec2 tg = vec2(-n.y, n.x);
            float sp = d * 0.75;
            vec3 under = ring_at(e, n) * 0.30
                       + (ring_at(e + tg * (sp * 0.5), n) + ring_at(e - tg * (sp * 0.5), n)) * 0.22
                       + (ring_at(e + tg * sp, n) + ring_at(e - tg * sp, n)) * 0.13;
            float lit = glow.w > 0.5 ? glow.x : (s / spec * (facing < 0.0 ? glow.x : 1.0));
            float ft = f;
            if (lum.w > 0.0) {{
                // Brighter edges fall off slower, still to nothing at the reach.
                float w = knee(dot(under, vec3(0.2125, 0.7154, 0.0721)));
                float lt = bloom.z * mix(1.0 - lum.z, 1.0 + lum.z, w);
                float fl = exp(-bloom.y / lt);
                ft = w * max(0.0, (exp(-d / lt) - fl) / (1.0 - fl));
            }}
            lightc += glow.y * lit * through(s) * under * ft;
        }}
        c = light.x * lightc * bloom.x;
    }}
    vec4 color = vec4(c * keep, 0.0) * alpha;
#if defined(DEBUG_FLAGS)
    if (tint == 1.0) color = vec4(0.0, 0.2, 0.0, 0.2) + color * 0.8;
#endif
    gl_FragColor = color;
}}
"
    )
}

/// A flat rounded rectangle (overview frames, dims, a reveal's fill):
/// premultiplied colour. `bx` (element px): its exact box, between pixels
/// while it moves (the element is the whole px round it); `px`: physical px
/// per element px, so its edge is one screen pixel wide. (Shaped: `sh_body`
/// is the box.)
fn rounded_rect_src(shaped: bool) -> String {
    let def = shaped_def(shaped);
    format!(
        "precision highp float;{def}
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform vec4 color;
uniform float radius;
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif
{ROUNDING}{SHAPE_FNS}
uniform vec4 bx;
uniform float px;
void main() {{
    vec2 p = v_coords * size;
#if defined(SHAPED)
    gl_FragColor = color * item_cover(p) * alpha;
#else
    gl_FragColor = color * rounded_cover((p - bx.xy) * px, bx.zw * px, radius * px) * alpha;
#endif
}}
"
    )
}

/// A dim over a rounded rect with up to four rounded holes cut out (a
/// curtain around a picture, a shroud around the bright parts): `color`
/// premultiplied, holes in element px.
const DIM_SRC: &str = r#"
precision highp float;
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform vec4 color;
uniform float radius;
uniform float nholes;
uniform vec4 hole0;
uniform vec4 hole1;
uniform vec4 hole2;
uniform vec4 hole3;
uniform float hole_radius;
uniform vec4 bx;     // its exact box (element px)
uniform float px;    // physical px per element px
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif
float cover(vec2 p, vec4 box, float r) {
    vec2 h = box.zw * 0.5;
    float rr = min(r, min(h.x, h.y));
    vec2 q = abs(p - box.xy - h) - (h - vec2(rr));
    float d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - rr;
    return clamp(0.5 - d * px, 0.0, 1.0);
}
void main() {
    vec2 p = v_coords * size;
    float k = cover(p, bx, radius);
    float hole = 0.0;
    if (nholes > 0.5) hole = max(hole, cover(p, hole0, hole_radius));
    if (nholes > 1.5) hole = max(hole, cover(p, hole1, hole_radius));
    if (nholes > 2.5) hole = max(hole, cover(p, hole2, hole_radius));
    if (nholes > 3.5) hole = max(hole, cover(p, hole3, hole_radius));
    gl_FragColor = color * k * (1.0 - hole) * alpha;
}
"#;

/// Paper grain over a window's content: procedural, in window-local logical
/// px (so it travels with the window and never swims), premultiplied
/// white (lightens) or black (darkens) specks, cut to the window's rounded
/// corners. `grain`: x = strength (max opacity), y = speck size px,
/// z = texture 0..1 (mottle and fibres mixed into the fine grain).
const GRAIN_SRC: &str = r#"
precision highp float;
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform float radius;
uniform vec3 grain;
uniform vec4 bx;     // the window's exact box (element px)
uniform float px;    // physical px per element px
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif
float hs(vec2 c, float seed) {
    vec3 q = fract(vec3(c.xyx) * vec3(0.1031, 0.1030, 0.0973) + seed * 0.3183);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z) * 2.0 - 1.0;
}
float vn(vec2 p, vec2 cell, float seed) {
    vec2 f = p / cell;
    vec2 i = floor(f);
    vec2 t = f - i;
    t = t * t * (3.0 - 2.0 * t);
    float a = hs(i, seed), b = hs(i + vec2(1.0, 0.0), seed);
    float c = hs(i + vec2(0.0, 1.0), seed), d = hs(i + vec2(1.0, 1.0), seed);
    return mix(mix(a, b, t.x), mix(c, d, t.x), t.y);
}
void main() {
    // From the window's own corner (a hair in: a cell's edge is never on it).
    vec2 p = v_coords * size - bx.xy + 0.001;
    vec2 h = bx.zw * 0.5;
    float r = min(radius, min(h.x, h.y));
    vec2 qq = abs(p - h) - (h - vec2(r));
    float d = length(max(qq, vec2(0.0))) + min(max(qq.x, qq.y), 0.0) - r;
    float k = clamp(0.5 - d * px, 0.0, 1.0);
    float t = grain.z;
    float n = 0.5 * (hs(floor(p / grain.y), 1.0) + hs(floor(p / grain.y), 2.0)) * (1.0 - 0.4 * t);
    if (t > 0.0) {
        float mottle = 0.7 * vn(p, vec2(48.0), 3.0) + 0.3 * vn(p, vec2(14.0), 4.0);
        float fiber = 0.5 * (vn(p, vec2(42.0, 2.5), 5.0) + vn(p, vec2(2.5, 42.0), 6.0));
        n += 0.9 * t * (0.65 * mottle + 0.35 * fiber);
    }
    n = clamp(n, -1.0, 1.0);
    float a = abs(n) * grain.x * k * alpha;
    gl_FragColor = vec4(vec3(n > 0.0 ? a : 0.0), a);
}
"#;

/// A tile drag's outline (TileDrag::Phantom): a ring inside a hairline halo
/// of the opposite tone, so it reads over a light window and the dark
/// desktop alike, and a faint fill. Colours premultiplied; the area is the
/// box grown by the halo.
const OUTLINE_SRC: &str = r#"
precision highp float;
varying vec2 v_coords;
uniform vec2 size;
uniform float alpha;
uniform vec4 ring_c;
uniform vec4 halo_c;
uniform vec4 fill_c;
uniform vec3 geom;   // radius, ring px, halo px
uniform vec4 bx;     // the outlined box, exact (element px)
uniform float px;    // physical px per element px
#if defined(DEBUG_FLAGS)
uniform float tint;
#endif
float band(float sd, float a, float b) {
    return clamp(b - sd + 0.5, 0.0, 1.0) * clamp(sd - a + 0.5, 0.0, 1.0);
}
void main() {
    vec2 p = (v_coords * size - bx.xy) * px;
    vec3 gm = geom * px;
    vec2 h = bx.zw * 0.5 * px;
    float r = min(gm.x, min(h.x, h.y));
    vec2 q = abs(p - h) - (h - vec2(r));
    float sd = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
    float ring = band(sd, -gm.y, 0.0);
    float halo = max(band(sd, -gm.y - gm.z, gm.z) - ring, 0.0);
    float fill = clamp(-gm.y - gm.z - sd + 0.5, 0.0, 1.0);
    gl_FragColor = (ring_c * ring + halo_c * halo + fill_c * fill) * alpha;
}
"#;

#[derive(Debug, Clone)]
pub struct Shaders {
    pub clipped: GlesTexProgram,
    pub clipped_solid: GlesPixelProgram,
    pub backdrop: GlesTexProgram,
    pub gauss: GlesTexProgram,
    pub turned: GlesTexProgram,
    pub shadow: GlesPixelProgram,
    /// A baked shadow drawn with its peers cut out (shadow_cache).
    pub shadow_cut: GlesTexProgram,
    /// A stack's shadow pictures (stack.rs): made, and drawn over a box.
    pub shadow_patch_make: GlesPixelProgram,
    pub shadow_patch: GlesTexProgram,
    /// An item's glass: the blur map with the lens and the rim.
    pub glass: GlesTexProgram,
    pub bloom: GlesTexProgram,
    pub rounded_rect: GlesPixelProgram,
    pub outline: GlesPixelProgram,
    pub dim: GlesPixelProgram,
    pub grain: GlesPixelProgram,
    #[allow(dead_code)]
    pub sheet: GlesTexProgram,
    /// The same programs for an item with an outline (SHAPED, `sh_*`).
    pub shaped: ShapedShaders,
}

/// The SHAPED variants: drawn only for items that set an outline.
#[derive(Debug, Clone)]
pub struct ShapedShaders {
    pub clipped: GlesTexProgram,
    pub clipped_solid: GlesPixelProgram,
    pub backdrop: GlesTexProgram,
    pub shadow: GlesPixelProgram,
    pub glass: GlesTexProgram,
    pub bloom: GlesTexProgram,
    pub rounded_rect: GlesPixelProgram,
    /// Fused reveal fill (with join lip) + canvas backdrop for drop popouts.
    pub sheet: GlesTexProgram,
}

fn with_shape(mut u: Vec<UniformName<'static>>, shaped: bool) -> Vec<UniformName<'static>> {
    if shaped {
        use UniformType::*;
        u.push(UniformName::new("sh_body", _4f));
        u.push(UniformName::new("sh_corners", _4f));
        u.push(UniformName::new("sh_join", _4f));
        u.push(UniformName::new("sh_fillet", _2f));
        u.push(UniformName::new("ep", Matrix4x4));
        u.push(UniformName::new("ep_info", _4f));
        u.push(UniformName::new("ep_cut", _4f));
        u.push(UniformName::new("ep_bound", _4f));
    }
    u
}

fn clipped_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(
        vec![UniformName::new("geo_size", _2f), UniformName::new("radius", _1f), UniformName::new("xform", _4f), UniformName::new("own", _4f), UniformName::new("taps", _3f)],
        shaped,
    )
}

fn clipped_solid_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(
        vec![
            UniformName::new("color", _4f),
            UniformName::new("geo_size", _2f),
            UniformName::new("radius", _1f),
            UniformName::new("xform", _4f),
            UniformName::new("own", _4f),
        ],
        shaped,
    )
}

fn backdrop_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(
        vec![
            UniformName::new("geo_size", _2f),
            UniformName::new("radius", _1f),
            UniformName::new("xform", _4f),
            UniformName::new("tone", _4f),
            UniformName::new("noise", _1f),
            UniformName::new("edge", _2f),
            UniformName::new("bx", _4f),
            UniformName::new("taps", _3f),
        ],
        shaped,
    )
}

fn sheet_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(
        vec![
            UniformName::new("geo_size", _2f),
            UniformName::new("radius", _1f),
            UniformName::new("xform", _4f),
            UniformName::new("tone", _4f),
            UniformName::new("noise", _1f),
            UniformName::new("edge", _2f),
            UniformName::new("taps", _3f),
            UniformName::new("fill", _4f),
        ],
        shaped,
    )
}

fn shadow_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(
        vec![
            UniformName::new("caster", _4f),
            UniformName::new("radius", _1f),
            UniformName::new("drop", _3f),
            UniformName::new("ao", _3f),
            UniformName::new("nrecv", _1f),
            UniformName::new("recv0", _4f),
            UniformName::new("recv1", _4f),
            UniformName::new("recv2", _4f),
            UniformName::new("recv3", _4f),
            UniformName::new("recv_look0", _4f),
            UniformName::new("recv_look1", _4f),
            UniformName::new("recv_look2", _4f),
            UniformName::new("recv_look3", _4f),
            UniformName::new("recv_radius", _4f),
            UniformName::new("recv_ao", _4f),
            UniformName::new("recv_ring_in", _4f),
            UniformName::new("recv_ring_out", _4f),
            UniformName::new("to_light", _2f),
            UniformName::new("npeer", _1f),
            UniformName::new("peer0", _4f),
            UniformName::new("peer1", _4f),
            UniformName::new("peer2", _4f),
            UniformName::new("peer3", _4f),
            UniformName::new("peer4", _4f),
            UniformName::new("peer5", _4f),
            UniformName::new("peer6", _4f),
            UniformName::new("peer7", _4f),
            UniformName::new("peer_radius0", _4f),
            UniformName::new("peer_radius1", _4f),
        ],
        shaped,
    )
}

const CAST_UNIFORMS: [&str; 10] = ["cast0", "cast1", "cast2", "cast3", "cast_look0", "cast_look1", "cast_look2", "cast_look3", "cast_radius", "cast_ao"];

fn with_casters(mut u: Vec<UniformName<'static>>) -> Vec<UniformName<'static>> {
    use UniformType::*;
    u.push(UniformName::new("light", _4f));
    u.push(UniformName::new("rim_tint", _4f));
    u.push(UniformName::new("to_light", _2f));
    u.push(UniformName::new("ncast", _1f));
    for name in CAST_UNIFORMS {
        u.push(UniformName::new(name, _4f));
    }
    u.push(UniformName::new("fwide", _4f));
    u.push(UniformName::new("nfspan", _1f));
    u.push(UniformName::new("fspan0", _4f));
    u.push(UniformName::new("fspan1", _4f));
    u
}

fn glass_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    let mut u = backdrop_uniforms(false);
    u.push(UniformName::new("lens", _4f));
    u.push(UniformName::new("lens_split", _1f));
    with_shape(with_casters(u), shaped)
}

fn bloom_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(
        with_casters(vec![
            UniformName::new("xform", _4f),
            UniformName::new("area", _2f),
            UniformName::new("bx", _4f),
            UniformName::new("radius", _1f),
            UniformName::new("bloom", _4f),
            UniformName::new("glow", _4f),
            UniformName::new("tone", _4f),
            UniformName::new("lens", _4f),
            UniformName::new("lum", _4f),
        ]),
        shaped,
    )
}

fn rounded_rect_uniforms(shaped: bool) -> Vec<UniformName<'static>> {
    use UniformType::*;
    with_shape(vec![UniformName::new("color", _4f), UniformName::new("radius", _1f), UniformName::new("bx", _4f), UniformName::new("px", _1f)], shaped)
}

impl Shaders {
    pub fn compile(renderer: &mut GlesRenderer) -> Result<Shaders, GlesError> {
        let t0 = std::time::Instant::now();
        // Each program's compile time (RUST_LOG=shaders=debug): Mesa's
        // shader cache makes a warm start cheap, a new source costs this once.
        fn timed<T>(name: &str, shaped: bool, f: impl FnOnce() -> T) -> T {
            let t = std::time::Instant::now();
            let r = f();
            tracing::debug!(target: "shaders", "{name}{}: {:?}", if shaped { " (shaped)" } else { "" }, t.elapsed());
            r
        }
        use UniformType::*;
        let gauss = renderer.compile_custom_texture_shader(
            gauss_src(),
            &[UniformName::new("dir", _2f), UniformName::new("sigma", _1f), UniformName::new("uv_max", _2f)],
        )?;
        let turned = renderer.compile_custom_texture_shader(
            turned_src(),
            &[UniformName::new("screen", _2f), UniformName::new("box", _2f), UniformName::new("turn", _2f)],
        )?;
        let shadow_cut = {
            let mut u = vec![UniformName::new("px", _2f), UniformName::new("two_level", _1f), UniformName::new("nrecv", _1f), UniformName::new("npeer", _1f)];
            for n in [
                "recv0", "recv1", "recv2", "recv3", "recv_radius", "recv_ring_in", "recv_ring_out",
                "peer0", "peer1", "peer2", "peer3", "peer4", "peer5", "peer6", "peer7", "peer_radius0", "peer_radius1",
            ] {
                u.push(UniformName::new(n, _4f));
            }
            renderer.compile_custom_texture_shader(shadow_cut_src(), &u)?
        };
        let shadow_patch_make = {
            let mut u = vec![UniformName::new("radius", _1f), UniformName::new("side", _1f), UniformName::new("to_light", _2f)];
            for n in ["caster", "look0", "look1", "look2", "look3", "look4", "look5", "look6", "look7", "ao0", "ao1"] {
                u.push(UniformName::new(n, _4f));
            }
            renderer.compile_custom_pixel_shader(shadow_patch_make_src(), &u)?
        };
        let shadow_patch = {
            let mut u = vec![
                UniformName::new("px", _2f),
                UniformName::new("line", _2f),
                UniformName::new("radius", _1f),
                UniformName::new("nrecv", _1f),
                UniformName::new("npeer", _1f),
            ];
            for n in ["caster", "patch_px", "peer0", "peer1", "peer2", "peer3", "peer4", "peer5", "peer6", "peer7", "peer_radius0", "peer_radius1"] {
                u.push(UniformName::new(n, _4f));
            }
            for k in 0..super::stack::MAX_STACK_RECEIVERS {
                u.push(UniformName::new(format!("recv{k}"), _4f));
                u.push(UniformName::new(format!("info{k}"), _4f));
            }
            renderer.compile_custom_texture_shader(shadow_patch_src(), &u)?
        };
        let outline = renderer.compile_custom_pixel_shader(
            OUTLINE_SRC,
            &[
                UniformName::new("ring_c", _4f),
                UniformName::new("halo_c", _4f),
                UniformName::new("fill_c", _4f),
                UniformName::new("geom", _3f),
                UniformName::new("bx", _4f),
                UniformName::new("px", _1f),
            ],
        )?;
        let dim = renderer.compile_custom_pixel_shader(
            DIM_SRC,
            &[
                UniformName::new("color", _4f),
                UniformName::new("radius", _1f),
                UniformName::new("nholes", _1f),
                UniformName::new("hole0", _4f),
                UniformName::new("hole1", _4f),
                UniformName::new("hole2", _4f),
                UniformName::new("hole3", _4f),
                UniformName::new("hole_radius", _1f),
                UniformName::new("bx", _4f),
                UniformName::new("px", _1f),
            ],
        )?;
        let grain = renderer.compile_custom_pixel_shader(GRAIN_SRC, &[UniformName::new("radius", _1f), UniformName::new("grain", _3f), UniformName::new("bx", _4f), UniformName::new("px", _1f)])?;
        let mut variant = |shaped: bool| -> Result<ShapedShaders, GlesError> {
            Ok(ShapedShaders {
                clipped: timed("clipped", shaped, || renderer.compile_custom_texture_shader(clipped_surface_src(shaped), &clipped_uniforms(shaped)))?,
                clipped_solid: timed("clipped_solid", shaped, || renderer.compile_custom_pixel_shader(clipped_solid_src(shaped), &clipped_solid_uniforms(shaped)))?,
                backdrop: timed("backdrop", shaped, || renderer.compile_custom_texture_shader(backdrop_src(shaped), &backdrop_uniforms(shaped)))?,
                shadow: timed("shadow", shaped, || renderer.compile_custom_pixel_shader(shadow_src(shaped), &shadow_uniforms(shaped)))?,
                glass: timed("glass", shaped, || renderer.compile_custom_texture_shader(glass_src(shaped), &glass_uniforms(shaped)))?,
                bloom: timed("bloom", shaped, || renderer.compile_custom_texture_shader(bloom_src(shaped), &bloom_uniforms(shaped)))?,
                rounded_rect: timed("rounded_rect", shaped, || renderer.compile_custom_pixel_shader(rounded_rect_src(shaped), &rounded_rect_uniforms(shaped)))?,
                sheet: timed("sheet", shaped, || renderer.compile_custom_texture_shader(sheet_src(shaped), &sheet_uniforms(shaped)))?,
            })
        };
        let plain = variant(false)?;
        let shaped = variant(true)?;
        tracing::info!(target: "shaders", "effect shaders compiled in {:?}", t0.elapsed());
        Ok(Shaders {
            clipped: plain.clipped,
            clipped_solid: plain.clipped_solid,
            backdrop: plain.backdrop,
            gauss,
            turned,
            shadow: plain.shadow,
            shadow_cut,
            shadow_patch_make,
            shadow_patch,
            glass: plain.glass,
            bloom: plain.bloom,
            rounded_rect: plain.rounded_rect,
            outline,
            dim,
            grain,
            sheet: plain.sheet,
            shaped,
        })
    }
}

#[cfg(test)]
mod tests {
    /// `MYSHELL_DUMP_SHADERS=dir cargo test dump_shaders` writes every
    /// effect shader as GLSL ES 1.00, for `glslangValidator dir/*.frag`.
    #[test]
    fn dump_shaders() {
        let Ok(dir) = std::env::var("MYSHELL_DUMP_SHADERS") else { return };
        let tex = |src: String| src.replace("//_DEFINES_", "#version 100");
        let pix = |src: &str| format!("#version 100\n{src}");
        let all = [
            ("clipped", tex(super::clipped_surface_src(false))),
            ("clipped_solid", pix(&super::clipped_solid_src(false))),
            ("backdrop", tex(super::backdrop_src(false))),
            ("gauss", tex(super::gauss_src())),
            ("turned", tex(super::turned_src())),
            ("glass", tex(super::glass_src(false))),
            ("bloom", tex(super::bloom_src(false))),
            ("shadow", pix(&super::shadow_src(false))),
            ("shadow_cut", tex(super::shadow_cut_src())),
            ("shadow_patch_make", pix(&super::shadow_patch_make_src())),
            ("shadow_patch", tex(super::shadow_patch_src())),
            ("rounded_rect", pix(&super::rounded_rect_src(false))),
            ("clipped_shaped", tex(super::clipped_surface_src(true))),
            ("clipped_solid_shaped", pix(&super::clipped_solid_src(true))),
            ("backdrop_shaped", tex(super::backdrop_src(true))),
            ("glass_shaped", tex(super::glass_src(true))),
            ("bloom_shaped", tex(super::bloom_src(true))),
            ("shadow_shaped", pix(&super::shadow_src(true))),
            ("rounded_rect_shaped", pix(&super::rounded_rect_src(true))),
            ("sheet", tex(super::sheet_src(false))),
            ("sheet_shaped", tex(super::sheet_src(true))),
            ("outline", pix(super::OUTLINE_SRC)),
            ("dim", pix(super::DIM_SRC)),
            ("grain", pix(super::GRAIN_SRC)),
        ];
        for (name, src) in all {
            std::fs::write(format!("{dir}/{name}.frag"), src).unwrap();
        }
    }
}
