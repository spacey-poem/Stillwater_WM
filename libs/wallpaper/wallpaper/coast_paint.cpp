// The coastline wallpaper's painting. Every flat thing lies in a plane (the ground at some
// height, a building's wall), and a plane maps to the screen through one 3x3 perspective
// matrix, so each shape is drawn in its own plane's coordinates and projected before drawing
// (SkPath::makeTransform; an SVG gets the projected paths). Shadows are cast on the ground by
// each thing's height along the light's direction; distance fades into a haze; night swaps the
// palette and lights the lamps and the windows.
#include "wallpaper/coast.hpp"
#include "wallpaper/camera.hpp"

#include "include/core/SkBlendMode.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkPathUtils.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkCornerPathEffect.h"
#include "include/effects/SkDashPathEffect.h"
#include "include/effects/SkGradient.h"
#include "include/pathops/SkPathOps.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <type_traits>

namespace sw::wallpaper {
namespace {

// ---- palette -------------------------------------------------------------------------------

struct Palette {
    SkColor water[5];      // depth bands shallow..deep, then the open water
    SkColor waterRim;      // the light line where the water meets the beach
    SkColor sand, sandWall;
    SkColor grass, grassWall, meadow;
    SkColor tree[3][2];    // per tone: lowest tier, top tier
    SkColor trunk;
    SkColor curb, road, roadLine;
    SkColor roof[2], roofInner[2], wall[2];
    SkColor glass, windowLit, windowDark;
    SkColor pole, lampHead;
    SkColor shadow;
    float shadowAlpha;
};

const Palette kDay = {
    {0xFF9ED8D2, 0xFF7CC4C6, 0xFF5EACBB, 0xFF4793AA, 0xFF34789A},
    0xFFD4F0EA,
    0xFFEEDDB4, 0xFFD2BD8E,
    0xFFAED18E, 0xFF8DB273, 0xFFBBD99B,
    {{0xFF5F9A5C, 0xFFA6D48C}, {0xFF4F8C5A, 0xFF96CB8A}, {0xFF6C9F55, 0xFFB4D88E}},
    0xFF7A6248,
    0xFFC9C3B5, 0xFFDDD8CC, 0xFFF7F4EC,
    {0xFFF3EFE7, 0xFFE9C2AA}, {0xFFE4DED3, 0xFFDDB197}, {0xFFC9C0B2, 0xFFC29C86},
    0xFF9DB3BE, 0xFFFFE6A0, 0xFF8FA3AE,
    0xFF5B6168, 0xFF7C838B,
    0xFF1E3428, 0.30f,
};

const Palette kNight = {
    {0xFF214459, 0xFF1C3C52, 0xFF18344A, 0xFF142D42, 0xFF0F2438},
    0xFF35596A,
    0xFF6E6956, 0xFF57533F,
    0xFF2F4B39, 0xFF243C2D, 0xFF35543F,
    {{0xFF1F3A2A, 0xFF3D6248}, {0xFF1B3529, 0xFF365B45}, {0xFF243D2A, 0xFF46674A}},
    0xFF3A3026,
    0xFF3A3C40, 0xFF46484D, 0xFF8A8778,
    {0xFF5B5D63, 0xFF6A5650}, {0xFF4C4E54, 0xFF5B4842}, {0xFF3A3C42, 0xFF46383A},
    0xFF2E3A44, 0xFFFFE29A, 0xFF262A31,
    0xFF2B2F35, 0xFFFFF4CF,
    0xFF02040A, 0.30f,
};

constexpr SkColor kGlow = 0xFFFFCF7A;  // the night's warm light

// The palette with its contrast scaled: every colour moved toward (k < 1) or away from (k > 1)
// the palette's own average (the land and water it is mostly made of), so a softer palette
// keeps its tint instead of greying; shadows deepen or fade with it.
Palette withContrast(const Palette &in, float k) {
    Palette out = in;
    if (std::abs(k - 1.f) < 1e-3f) return out;
    static_assert(std::is_standard_layout_v<Palette> && offsetof(Palette, shadowAlpha) % sizeof(SkColor) == 0);
    constexpr size_t n = offsetof(Palette, shadowAlpha) / sizeof(SkColor);  // every colour before it
    const SkColor key[] = {in.grass, in.sand, in.water[1], in.water[3], in.meadow, in.tree[0][0]};
    float pr = 0, pg = 0, pb = 0;
    for (const SkColor c : key) pr += SkColorGetR(c), pg += SkColorGetG(c), pb += SkColorGetB(c);
    const float m = 1.f / float(std::size(key));
    pr *= m, pg *= m, pb *= m;
    auto *cols = reinterpret_cast<SkColor *>(&out);
    for (size_t i = 0; i < n; ++i) {
        const SkColor c = cols[i];
        auto ch = [&](float v, float pivot) { return U8CPU(std::clamp(std::lround(pivot + (v - pivot) * k), 0L, 255L)); };
        cols[i] = SkColorSetARGB(SkColorGetA(c), ch(SkColorGetR(c), pr), ch(SkColorGetG(c), pg), ch(SkColorGetB(c), pb));
    }
    out.shadowAlpha = std::clamp(in.shadowAlpha * k, 0.05f, 0.6f);
    return out;
}

SkColor lerp(SkColor a, SkColor b, float t) {
    auto ch = [&](int sa, int sb) { return int(std::lround(sa + (sb - sa) * t)); };
    return SkColorSetARGB(ch(SkColorGetA(a), SkColorGetA(b)), ch(SkColorGetR(a), SkColorGetR(b)),
                          ch(SkColorGetG(a), SkColorGetG(b)), ch(SkColorGetB(a), SkColorGetB(b)));
}
SkColor withAlpha(SkColor c, float a) { return SkColorSetA(c, U8CPU(std::clamp(a, 0.f, 1.f) * 255.f)); }

SkPaint fillPaint(SkColor c) {
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor(c);
    return p;
}

sk_sp<SkShader> radial(SkPoint c, float r, SkColor color, float a0, float aMid) {
    const SkColor4f cols[3] = {SkColor4f::FromColor(withAlpha(color, a0)), SkColor4f::FromColor(withAlpha(color, aMid)),
                               SkColor4f::FromColor(withAlpha(color, 0.f))};
    const float pos[3] = {0.f, 0.45f, 1.f};
    return SkShaders::RadialGradient(c, std::max(r, 1.f), SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {}));
}

// ---- geometry ------------------------------------------------------------------------------

// A grid's set cells (those also in `keep`, when given) as outlines with 90-degree corners only,
// traced along the cell edges (each boundary edge runs with the cells on its right; loops
// round holes come out the other way), then every corner, convex or concave, rounded by the
// system radius.
SkPath gridPath(const Grid &g, const Scene &sc, float radius, const Grid *keep = nullptr) {
    auto on = [&](int x, int y) { return g.at(x, y) && (!keep || keep->at(x, y)); };
    const int vc = g.cols + 1;
    struct Edge { int from, to, dir; };  // dir 0 east, 1 south, 2 west, 3 north
    std::vector<Edge> edges;
    std::vector<int> out0(size_t(vc) * (g.rows + 1), -1), out1(out0.size(), -1);
    auto add = [&](int x0, int y0, int x1, int y1, int dir) {
        const int from = y0 * vc + x0;
        (out0[size_t(from)] < 0 ? out0 : out1)[size_t(from)] = int(edges.size());
        edges.push_back({from, y1 * vc + x1, dir});
    };
    for (int y = 0; y < g.rows; ++y)
        for (int x = 0; x < g.cols; ++x) {
            if (!on(x, y)) continue;
            if (!on(x, y - 1)) add(x, y, x + 1, y, 0);
            if (!on(x + 1, y)) add(x + 1, y, x + 1, y + 1, 1);
            if (!on(x, y + 1)) add(x + 1, y + 1, x, y + 1, 2);
            if (!on(x - 1, y)) add(x, y + 1, x, y, 3);
        }
    if (edges.empty()) return SkPath();
    std::vector<uint8_t> used(edges.size(), 0);
    SkPathBuilder b;
    std::vector<SkPoint> loop;
    auto pt = [&](int v) { return SkPoint{sc.originX + float(v % vc) * sc.cell, sc.originY + float(v / vc) * sc.cell}; };
    for (size_t s0 = 0; s0 < edges.size(); ++s0) {
        if (used[s0]) continue;
        loop.clear();
        int e = int(s0), prevDir = -1;
        while (e >= 0 && !used[size_t(e)]) {
            used[size_t(e)] = 1;
            const Edge &E = edges[size_t(e)];
            if (E.dir != prevDir) loop.push_back(pt(E.from));
            prevDir = E.dir;
            // At a vertex two cells touch only by their corners: turn right, which keeps them
            // apart.
            const int a0 = out0[size_t(E.to)], a1 = out1[size_t(E.to)];
            int next = -1;
            for (const int c : {a0, a1})
                if (c >= 0 && !used[size_t(c)] && (next < 0 || edges[size_t(c)].dir == (E.dir + 1) % 4)) next = c;
            e = next;
        }
        if (loop.size() >= 2 && edges[s0].dir == prevDir) loop.erase(loop.begin());  // the start was mid-side
        if (loop.size() >= 3) b.addPolygon(loop, true);
    }
    SkPath out = b.detach();
    if (radius > 0.5f) {
        SkPaint p;
        p.setPathEffect(SkCornerPathEffect::Make(radius));
        out = skpathutils::FillPathWithPaint(out, p);
    }
    return out;
}

// A polyline of cell centres, its corners rounded, as a filled stroke (baked, so an SVG gets
// plain shapes).
SkPath strokePath(const std::vector<std::pair<int, int>> &pts, const Scene &sc, float width, float radius,
                  sk_sp<SkPathEffect> dash = nullptr) {
    if (pts.size() < 2) return SkPath();
    SkPathBuilder b;
    for (size_t i = 0; i < pts.size(); ++i) {
        const SkPoint q = {sc.originX + (pts[i].first + 0.5f) * sc.cell, sc.originY + (pts[i].second + 0.5f) * sc.cell};
        if (i == 0) b.moveTo(q);
        else b.lineTo(q);
    }
    SkPath centre = b.detach();
    if (radius > 0.5f) {
        SkPaint rp;
        rp.setStyle(SkPaint::kStroke_Style);  // a stroke keeps the path open
        rp.setStrokeWidth(0);
        rp.setPathEffect(SkCornerPathEffect::Make(radius));
        bool isFill = false;
        centre = skpathutils::FillPathWithPaint(centre, rp, &isFill);
    }
    SkPaint sp;
    sp.setStyle(SkPaint::kStroke_Style);
    sp.setStrokeWidth(width);
    sp.setStrokeJoin(SkPaint::kMiter_Join);
    sp.setStrokeCap(SkPaint::kButt_Cap);
    if (dash) sp.setPathEffect(std::move(dash));
    return skpathutils::FillPathWithPaint(centre, sp);
}

using detail::V3;
using detail::View;

// The plane through O spanned by a and b, as a matrix from (s, t) to the screen: the screen
// point of O + s*a + t*b.
SkMatrix planeMatrix(const View &v, V3 O, V3 a, V3 b) {
    const V3 o = v.toCam(O);
    const V3 A = {dot(a, v.r), dot(a, v.u), dot(a, v.f)};
    const V3 B = {dot(b, v.r), dot(b, v.u), dot(b, v.f)};
    const float n = 1.f / std::max(1e-3f, o.z);
    return SkMatrix::MakeAll((v.F * A.x + v.cx * A.z) * n, (v.F * B.x + v.cx * B.z) * n, (v.F * o.x + v.cx * o.z) * n,
                             (-v.F * A.y + v.cy * A.z) * n, (-v.F * B.y + v.cy * B.z) * n, (-v.F * o.y + v.cy * o.z) * n,
                             A.z * n, B.z * n, o.z * n);
}
// The ground lifted to height z: world (x, y) to the screen.
SkMatrix groundMatrix(const View &v, float z) { return planeMatrix(v, {0, 0, z}, {1, 0, 0}, {0, 1, 0}); }

// A building's footprint as a polygon (world, clockwise on the map), its corners rounded;
// straight[i] marks the segments that are a whole side (where the windows go).
struct Outline {
    std::vector<SkPoint> pts;
    std::vector<bool> straight;
};
Outline outline(const Building &b, float radius) {
    Outline o;
    const float rr = std::min({radius, b.w * 0.5f, b.d * 0.5f});
    const float l = b.x, t = b.y, r = b.x + b.w, btm = b.y + b.d;
    const SkPoint centres[4] = {{l + rr, t + rr}, {r - rr, t + rr}, {r - rr, btm - rr}, {l + rr, btm - rr}};
    const int steps = rr > 0.5f ? 8 : 0;
    for (int k = 0; k < 4; ++k) {
        const float a0 = (180.f + 90.f * k) * detail::kDeg;
        for (int i = 0; i <= steps; ++i) {
            const float a = a0 + 90.f * detail::kDeg * float(i) / float(std::max(1, steps));
            o.pts.push_back({centres[k].x() + rr * std::cos(a), centres[k].y() + rr * std::sin(a)});
            o.straight.push_back(i == steps);  // the segment from the arc's end runs along a side
            if (steps == 0) break;
        }
    }
    return o;
}

// The convex hull of a point set (Andrew's monotone chain).
std::vector<SkPoint> hull(std::vector<SkPoint> pts) {
    std::sort(pts.begin(), pts.end(), [](SkPoint a, SkPoint b) { return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y()); });
    if (pts.size() < 3) return {};
    auto cr = [](SkPoint o, SkPoint a, SkPoint b) { return (a.x() - o.x()) * (b.y() - o.y()) - (a.y() - o.y()) * (b.x() - o.x()); };
    std::vector<SkPoint> h(pts.size() * 2);
    size_t k = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        while (k >= 2 && cr(h[k - 2], h[k - 1], pts[i]) <= 0) --k;
        h[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i-- > 0;) {
        while (k >= t && cr(h[k - 2], h[k - 1], pts[i]) <= 0) --k;
        h[k++] = pts[i];
    }
    h.resize(k - 1);
    return h;
}
// The same polygon wound one fixed way (positive signed area in screen terms), so polygons
// gathered in one non-zero path add up instead of cancelling where they overlap.
void addOriented(SkPathBuilder &b, std::vector<SkPoint> pts) {
    float area = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        const SkPoint a = pts[i], c = pts[(i + 1) % pts.size()];
        area += a.x() * c.y() - c.x() * a.y();
    }
    if (area < 0) std::reverse(pts.begin(), pts.end());
    b.addPolygon(pts, true);
}
void addCirclePts(std::vector<SkPoint> &out, float x, float y, float r, int n = 20) {
    for (int i = 0; i < n; ++i) {
        const float a = 6.2831853f * float(i) / float(n);
        out.push_back({x + r * std::cos(a), y + r * std::sin(a)});
    }
}

// The cone of tiers: tier i's height above the ground and radius.
float tierZ(const Tree &t, int i) { return t.h * (0.22f + 0.78f * float(i) / float(std::max(1, t.layers - 1))); }
float tierR(const Tree &t, int i) { return t.r * (1.f - 0.76f * float(i) / float(std::max(1, t.layers - 1))); }

}  // namespace

void paint(SkCanvas *cv, const Scene &sc, const Params &p) {
    // Soft edges for raster output; SkSVGCanvas drops mask-filtered draws, so vectors get
    // crisp shadows instead.
    auto blur = [&](float sigma) -> sk_sp<SkMaskFilter> {
        return p.softShadows && sigma > 0.25f ? SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, sigma) : nullptr;
    };
    const Palette P = withContrast(p.night ? kNight : kDay, std::clamp(p.contrast, 0.2f, 3.f));
    const View v = detail::makeView(sc.gen);  // the camera the scene was generated for
    const float W = v.W, H = v.H;
    const float c = sc.cell;
    const float az = p.lightAzimuthDeg * detail::kDeg;
    const float el = std::clamp(p.lightElevationDeg, 8.f, 89.f) * detail::kDeg;
    const SkVector shadowDir = {-std::cos(az) / std::tan(el), std::sin(az) / std::tan(el)};  // per unit of height
    const SkVector toLight = {std::cos(az), -std::sin(az)};                                   // level, unit
    const float radius = std::max(0.f, p.radiusPx);
    const float zS = c * 0.12f, zG = c * 0.26f;  // the sand's and the grass's heights above the water
    const float shadowA = P.shadowAlpha * (p.night ? 0.8f : 1.f);

    auto proj = [&](float x, float y, float z) {
        float sx = 0, sy = 0;
        v.project({x, y, z}, sx, sy);
        return SkPoint{sx, sy};
    };
    auto scaleAt = [&](float x, float y, float z) { return v.scaleAt({x, y, z}); };
    // The largest scale on screen (the nearest ground), for how finely to slice walls.
    float maxScale = 1.f;
    for (const float sx : {0.f, W})
        for (const float sy : {0.f, H}) {
            float x = 0, y = 0;
            if (v.hit(sx, sy, 0.f, x, y)) maxScale = std::max(maxScale, scaleAt(x, y, 0.f));
        }

    // The ground shapes run past the view (and may reach behind the eye): grids keep only the
    // cells in view; the road is cut to the view only when the world reaches behind the eye.
    SkPath viewPath;
    {
        std::vector<SkPoint> q;
        for (const auto [x, y] : sc.view) q.push_back({x, y});
        viewPath = SkPath::Polygon(q, true);
    }
    Grid keep = sc.grass;
    for (int y = 0; y < keep.rows; ++y)
        for (int x = 0; x < keep.cols; ++x)
            keep.set(x, y, viewPath.contains(sc.originX + (x + 0.5f) * c, sc.originY + (y + 0.5f) * c));
    bool behind = false;
    for (const float x : {sc.originX, sc.originX + keep.cols * c})
        for (const float y : {sc.originY, sc.originY + keep.rows * c}) behind |= v.depth({x, y, 0.f}) < c;
    auto clipped = [&](const SkPath &world) {
        return behind ? Op(world, viewPath, kIntersect_SkPathOp).value_or(SkPath()) : world;
    };
    auto area = [&](const Grid &g) { return gridPath(g, sc, radius, &keep); };
    auto onGround = [&](const SkPath &world, float z) { return world.makeTransform(groundMatrix(v, z)); };

    cv->save();
    cv->clipRect(SkRect::MakeWH(W, H));

    // Water: the open water, then the depth bands deep to shallow.
    cv->drawRect(SkRect::MakeWH(W, H), fillPaint(P.water[4]));
    for (int b = int(sc.depth.size()) - 1; b >= 0; --b)
        cv->drawPath(onGround(area(sc.depth[size_t(b)]), 0.f), fillPaint(P.water[std::min(b, 3)]));
    const SkPath sandW = area(sc.sand);
    const SkPath grassW = area(sc.grass);

    // A level's shadow: its outline pushed along the light by its height, on the level below.
    auto levelShadow = [&](const SkPath &world, float zBase, float dz) {
        SkPaint sp = fillPaint(withAlpha(P.shadow, shadowA * 0.9f));
        sp.setMaskFilter(blur(std::max(0.6f, dz * 0.45f)));
        cv->drawPath(onGround(world.makeOffset(shadowDir.x() * dz, shadowDir.y() * dz), zBase), sp);
    };
    // A level's slab: its wall, as outlines stacked up its height, then its top.
    auto slab = [&](const SkPath &world, float zBase, float zTop, SkColor wall, SkColor top) {
        const int n = std::clamp(int(std::ceil((zTop - zBase) * maxScale * std::sin(v.pitch) / 1.2f)), 0, 32);
        for (int k = 0; k < n; ++k) cv->drawPath(onGround(world, zBase + (zTop - zBase) * float(k) / float(n)), fillPaint(wall));
        cv->drawPath(onGround(world, zTop), fillPaint(top));
    };

    // The beach: a light rim in the shallows, its shadow on the water, the sand; then the grass.
    {
        SkPaint rim = fillPaint(withAlpha(P.waterRim, 0.85f));
        rim.setStyle(SkPaint::kStroke_Style);
        rim.setStrokeWidth(c * 0.16f);
        cv->drawPath(onGround(skpathutils::FillPathWithPaint(sandW, rim), 0.f), [&] {
            SkPaint f = fillPaint(withAlpha(P.waterRim, 0.85f));
            f.setMaskFilter(blur(c * 0.03f));
            return f;
        }());
    }
    levelShadow(sandW, 0.f, zS);
    slab(sandW, 0.f, zS, P.sandWall, P.sand);
    levelShadow(grassW, zS, zG - zS);
    slab(grassW, zS, zG, P.grassWall, P.grass);

    // Ground details on the grass: meadows, the drives, the road.
    for (const Grid &m : sc.meadows) cv->drawPath(onGround(area(m), zG), fillPaint(P.meadow));
    const float roadW = c * 0.62f;
    const float roadR = radius > 0.5f ? radius + roadW * 0.5f : 0.f;
    for (const auto &s : sc.spurs) {
        cv->drawPath(onGround(strokePath(s, sc, roadW * 0.62f + c * 0.08f, 0.f), zG), fillPaint(P.curb));
        cv->drawPath(onGround(strokePath(s, sc, roadW * 0.62f, 0.f), zG), fillPaint(P.road));
    }
    cv->drawPath(onGround(clipped(strokePath(sc.road, sc, roadW + c * 0.1f, roadR)), zG), fillPaint(P.curb));
    cv->drawPath(onGround(clipped(strokePath(sc.road, sc, roadW, roadR)), zG), fillPaint(P.road));
    {
        const SkScalar iv[2] = {c * 0.34f, c * 0.30f};
        cv->drawPath(onGround(clipped(strokePath(sc.road, sc, std::max(1.f, c * 0.045f), roadR, SkDashPathEffect::Make(iv, 0.f))), zG),
                     fillPaint(withAlpha(P.roadLine, p.night ? 0.55f : 0.9f)));
    }

    // Things' shadows on the grass, in one layer so overlaps don't darken twice. SVG has no
    // layers (SkSVGCanvas drops their content), so vector output gathers every shadow into one
    // non-zero path instead, its polygons all wound the same way: a pixel under several is
    // still painted once.
    const SkMatrix G = groundMatrix(v, zG);
    SkPathBuilder hard;
    if (p.softShadows) cv->saveLayerAlphaf(nullptr, shadowA);
    auto shade = [&](const std::vector<std::vector<SkPoint>> &polys, float sigma) {
        if (p.softShadows) {
            SkPathBuilder b;
            for (const auto &q : polys) addOriented(b, q);
            SkPaint sp = fillPaint(P.shadow);
            sp.setMaskFilter(blur(sigma));
            cv->drawPath(b.detach().makeTransform(G), sp);
        } else {
            for (const auto &q : polys) addOriented(hard, q);
        }
    };
    {
        const SkVector s = shadowDir;
        for (const Tree &t : sc.trees) {
            // The cone's shadow: the hull of its lowest tier and its top tier, each cast along
            // the light; plus the trunk's thin line.
            std::vector<SkPoint> q;
            const float z0 = tierZ(t, 0), z1 = tierZ(t, t.layers - 1);
            addCirclePts(q, t.x + s.x() * z0, t.y + s.y() * z0, tierR(t, 0));
            addCirclePts(q, t.x + s.x() * z1, t.y + s.y() * z1, tierR(t, t.layers - 1), 10);
            const SkVector side = SkVector{-s.y(), s.x()} * (t.r * 0.09f / std::max(1e-3f, s.length()));
            const SkPoint tip = {t.x + s.x() * z0, t.y + s.y() * z0};
            std::vector<SkPoint> trunk = {{t.x + side.x(), t.y + side.y()}, {tip.x() + side.x(), tip.y() + side.y()},
                                          {tip.x() - side.x(), tip.y() - side.y()}, {t.x - side.x(), t.y - side.y()}};
            shade({hull(std::move(q)), std::move(trunk)}, std::max(0.8f, t.h * s.length() * 0.05f) * scaleAt(t.x, t.y, zG));
        }
        for (const Lamp &l : sc.lamps) {
            const SkPoint tip = {l.x + s.x() * l.h, l.y + s.y() * l.h};
            const SkVector side = SkVector{-s.y(), s.x()} * (c * 0.025f / std::max(1e-3f, s.length()));
            std::vector<SkPoint> pole = {{l.x + side.x(), l.y + side.y()}, {tip.x() + side.x(), tip.y() + side.y()},
                                         {tip.x() - side.x(), tip.y() - side.y()}, {l.x - side.x(), l.y - side.y()}};
            std::vector<SkPoint> head;
            addCirclePts(head, tip.x(), tip.y(), c * 0.11f, 12);
            shade({std::move(pole), std::move(head)}, 0.8f * scaleAt(l.x, l.y, zG));
        }
        for (const Building &bl : sc.buildings) {
            // A prism's shadow: the hull of its footprint and its roof cast along the light.
            std::vector<SkPoint> q = outline(bl, radius).pts;
            const size_t n = q.size();
            for (size_t i = 0; i < n; ++i) q.push_back({q[i].x() + s.x() * bl.h, q[i].y() + s.y() * bl.h});
            shade({hull(std::move(q))}, std::max(1.f, bl.h * s.length() * 0.04f) * scaleAt(bl.x, bl.y, zG));
        }
    }
    if (p.softShadows) cv->restore();  // the layer
    else cv->drawPath(hard.detach().makeTransform(G), fillPaint(withAlpha(P.shadow, shadowA)));

    // Night: warm pools under the lamps and around the buildings, painted on the ground.
    if (p.night) {
        SkPaint g;
        g.setAntiAlias(true);
        g.setBlendMode(SkBlendMode::kScreen);
        auto pool = [&](SkPoint ctr, float r, float a0, float aMid) {
            if (p.softShadows) {
                g.setShader(radial(ctr, r, kGlow, a0, aMid)->makeWithLocalMatrix(G));
                cv->drawPath(SkPath::Circle(ctr.x(), ctr.y(), r).makeTransform(G), g);
                return;
            }
            // Vector output: SVG can't carry a gradient under perspective, so nested discs,
            // each adding a little light.
            const int rings = 6;
            for (int i = 0; i < rings; ++i) {
                const float f = 1.f - float(i) / rings;
                SkPaint rp = fillPaint(withAlpha(kGlow, (i == 0 ? aMid * 0.5f : (a0 - aMid * 0.5f) / (rings - 1))));
                rp.setBlendMode(SkBlendMode::kScreen);
                cv->drawPath(SkPath::Circle(ctr.x(), ctr.y(), r * f).makeTransform(G), rp);
            }
        };
        for (const Lamp &l : sc.lamps) pool({l.x, l.y - c * 0.1f}, c * 2.4f, 0.55f, 0.18f);
        for (const Building &bl : sc.buildings) pool({bl.x + bl.w * 0.5f, bl.y + bl.d * 0.5f}, std::max(bl.w, bl.d) * 1.25f, 0.40f, 0.14f);
    }

    // The standing things, far to near.
    struct Item { float depth; int kind; size_t i; };
    std::vector<Item> items;
    auto onScreen = [&](float x, float y, float z) {
        const SkPoint q = proj(x, y, z);
        return q.x() > -W * 0.1f && q.x() < W * 1.1f && q.y() > -H * 0.1f && q.y() < H * 1.15f;
    };
    for (size_t i = 0; i < sc.trees.size(); ++i) {
        const Tree &t = sc.trees[i];
        if (onScreen(t.x, t.y, zG) || onScreen(t.x, t.y, zG + t.h)) items.push_back({v.depth({t.x, t.y, zG}), 0, i});
    }
    for (size_t i = 0; i < sc.lamps.size(); ++i) {
        const Lamp &l = sc.lamps[i];
        if (onScreen(l.x, l.y, zG) || onScreen(l.x, l.y, zG + l.h)) items.push_back({v.depth({l.x, l.y, zG}), 1, i});
    }
    for (size_t i = 0; i < sc.buildings.size(); ++i) {
        const Building &b = sc.buildings[i];
        items.push_back({v.depth({b.x + b.w * 0.5f, b.y + b.d * 0.5f, zG}), 2, i});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.depth > b.depth; });

    struct Glint { SkPoint at; float r; };
    std::vector<Glint> glints;  // lit windows, for the night's halos

    const float lightLen = shadowDir.length();
    auto drawTree = [&](const Tree &t) {
        const float k = scaleAt(t.x, t.y, zG);
        SkPaint tp = fillPaint(P.trunk);
        tp.setStyle(SkPaint::kStroke_Style);
        tp.setStrokeWidth(t.r * 0.2f * k);
        cv->drawLine(proj(t.x, t.y, zG), proj(t.x, t.y, zG + tierZ(t, 0)), tp);
        const SkColor lo = P.tree[t.tone][0], hi = P.tree[t.tone][1];
        for (int i = 0; i < t.layers; ++i) {
            const float f = float(i) / float(std::max(1, t.layers - 1));
            const float z = zG + tierZ(t, i), r = tierR(t, i);
            if (i > 0) {  // this tier's shadow on the tier below it
                const float zb = zG + tierZ(t, i - 1), rb = tierR(t, i - 1);
                const float dz = z - zb;
                const SkMatrix Mb = groundMatrix(v, zb);
                cv->save();
                cv->clipPath(SkPath::Circle(t.x, t.y, rb).makeTransform(Mb), true);
                SkPaint sp = fillPaint(withAlpha(P.shadow, 0.28f));
                sp.setMaskFilter(blur(std::max(0.6f, dz * lightLen * 0.25f) * k));
                cv->drawPath(SkPath::Circle(t.x + shadowDir.x() * dz, t.y + shadowDir.y() * dz, r).makeTransform(Mb), sp);
                cv->restore();
            }
            cv->drawPath(SkPath::Circle(t.x, t.y, r).makeTransform(groundMatrix(v, z)), fillPaint(lerp(lo, hi, f)));
        }
    };
    auto drawLamp = [&](const Lamp &l) {
        const float k = scaleAt(l.x, l.y, zG);
        SkPaint pp = fillPaint(P.pole);
        pp.setStyle(SkPaint::kStroke_Style);
        pp.setStrokeWidth(std::max(1.f, c * 0.05f * k));
        pp.setStrokeCap(SkPaint::kRound_Cap);
        cv->drawLine(proj(l.x, l.y, zG), proj(l.x, l.y, zG + l.h), pp);
        cv->drawPath(SkPath::Circle(l.x, l.y, c * 0.07f).makeTransform(G), fillPaint(P.pole));
        const SkMatrix top = groundMatrix(v, zG + l.h);
        cv->drawPath(SkPath::Circle(l.x, l.y, c * 0.12f).makeTransform(top), fillPaint(p.night ? P.pole : lerp(P.pole, P.lampHead, 0.5f)));
        cv->drawPath(SkPath::Circle(l.x, l.y, c * 0.085f).makeTransform(top), fillPaint(P.lampHead));
    };
    auto drawBuilding = [&](const Building &bl, size_t idx) {
        const int tone = int(idx % 2);
        const Outline o = outline(bl, radius);
        const size_t n = o.pts.size();
        const float zb = zG, zt = zG + bl.h;
        // The walls facing the eye, far to near; a silhouette first so faces meet without seams.
        struct Face { float depth; size_t i; };
        std::vector<Face> faces;
        SkPathBuilder sil;
        for (size_t i = 0; i < n; ++i) {
            const SkPoint a = o.pts[i], b = o.pts[(i + 1) % n];
            const SkVector e = b - a;
            const float L = e.length();
            if (L < 1e-3f) continue;
            const SkVector nrm = {e.y() / L, -e.x() / L};
            const SkPoint mid = {(a.x() + b.x()) * 0.5f, (a.y() + b.y()) * 0.5f};
            if (nrm.x() * (v.C.x - mid.x()) + nrm.y() * (v.C.y - mid.y()) <= 0) continue;
            faces.push_back({v.depth({mid.x(), mid.y(), (zb + zt) * 0.5f}), i});
            const SkPoint quad[4] = {proj(a.x(), a.y(), zb), proj(b.x(), b.y(), zb), proj(b.x(), b.y(), zt), proj(a.x(), a.y(), zt)};
            sil.addPolygon(quad, true);
        }
        cv->drawPath(sil.detach(), fillPaint(lerp(P.wall[tone], P.shadow, 0.15f)));
        std::sort(faces.begin(), faces.end(), [](const Face &x, const Face &y) { return x.depth > y.depth; });
        for (const Face &fc : faces) {
            const SkPoint a = o.pts[fc.i], b = o.pts[(fc.i + 1) % n];
            const SkVector e = b - a;
            const float L = e.length();
            const SkVector nrm = {e.y() / L, -e.x() / L};
            const float lit = std::max(0.f, nrm.x() * toLight.x() + nrm.y() * toLight.y());
            const SkColor wall = lerp(P.wall[tone], P.shadow, 0.30f * (1.f - lit));
            const SkPoint quad[4] = {proj(a.x(), a.y(), zb), proj(b.x(), b.y(), zb), proj(b.x(), b.y(), zt), proj(a.x(), a.y(), zt)};
            cv->drawPath(SkPath::Polygon(quad, true), fillPaint(wall));
            if (!o.straight[fc.i] || L < c * 0.3f) continue;
            // Windows: floors of sharp panes across the side, in the wall's own plane
            // (s along the side, t up from the ground).
            const SkMatrix M = planeMatrix(v, {a.x(), a.y(), zb}, {e.x() / L, e.y() / L, 0.f}, {0.f, 0.f, 1.f});
            const int cols = std::max(1, int(L / (c * 0.4f)));
            const float cw = L / float(cols), fh = bl.h / (float(bl.floors) + 0.35f);
            for (int r = 0; r < bl.floors; ++r)
                for (int k = 0; k < cols; ++k) {
                    const int bit = int((fc.i * 7 + size_t(r) * size_t(cols) + size_t(k)) % 64);
                    const bool on = (bl.lights >> bit) & 1ull;
                    const SkRect pane = SkRect::MakeLTRB(k * cw + cw * 0.24f, fh * (r + 0.32f), k * cw + cw * 0.76f, fh * (r + 0.88f));
                    const SkColor col = p.night ? (on ? P.windowLit : P.windowDark) : lerp(P.glass, P.shadow, 0.25f * (1.f - lit));
                    cv->drawPath(SkPath::Rect(pane).makeTransform(M), fillPaint(col));
                    if (p.night && on) {
                        const SkPoint ctr = M.mapPoint({pane.centerX(), pane.centerY()});
                        glints.push_back({ctr, cw * scaleAt(a.x(), a.y(), zb) * 0.9f});
                    }
                }
        }
        // The roof, with its parapet.
        const SkMatrix R = groundMatrix(v, zt);
        cv->drawPath(SkPath::Polygon(o.pts, true).makeTransform(R), fillPaint(P.roof[tone]));
        Building in = bl;
        const float ins = std::min(bl.w, bl.d) * 0.1f;
        in.x += ins, in.y += ins, in.w -= 2 * ins, in.d -= 2 * ins;
        cv->drawPath(SkPath::Polygon(outline(in, std::max(0.f, radius - ins)).pts, true).makeTransform(R), fillPaint(P.roofInner[tone]));
    };
    for (const Item &it : items) {
        if (it.kind == 0) drawTree(sc.trees[it.i]);
        else if (it.kind == 1) drawLamp(sc.lamps[it.i]);
        else drawBuilding(sc.buildings[it.i], it.i);
    }

    // Distance haze: the far ground fades toward the sky's colour.
    if (v.pitch > 0.05f) {
        const SkPoint a = proj(0, 0, 0);
        const SkPoint b = proj(-v.f.x * 1000.f, -v.f.y * 1000.f, 0) ;  // toward the eye along the ground
        SkVector d = a - b;  // points away from the eye on screen
        if (d.length() > 1e-3f) {
            d.normalize();
            float lo = 1e9f, hi = -1e9f;
            for (const SkPoint q : {SkPoint{0, 0}, SkPoint{W, 0}, SkPoint{W, H}, SkPoint{0, H}}) {
                const float t = q.x() * d.x() + q.y() * d.y();
                lo = std::min(lo, t), hi = std::max(hi, t);
            }
            const float amt = std::min(1.f, std::sin(v.pitch) * 1.3f) * (p.night ? 0.45f : 0.38f);
            const SkColor haze = p.night ? 0xFF1B2A3A : 0xFFE9F1F1;
            const SkPoint pts[2] = {{d.x() * lo, d.y() * lo}, {d.x() * hi, d.y() * hi}};
            const SkColor4f cols[3] = {SkColor4f::FromColor(withAlpha(haze, 0.f)), SkColor4f::FromColor(withAlpha(haze, amt * 0.25f)),
                                       SkColor4f::FromColor(withAlpha(haze, amt))};
            const float pos[3] = {0.f, 0.55f, 1.f};
            SkPaint hz;
            hz.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, pos, SkTileMode::kClamp), {})));
            cv->drawRect(SkRect::MakeWH(W, H), hz);
        }
    }

    // Night: halos round the lamp heads and the lit windows, then a warm wash over the settlement.
    if (p.night) {
        SkPaint g;
        g.setBlendMode(SkBlendMode::kScreen);
        for (const Lamp &l : sc.lamps) {
            const SkPoint h = proj(l.x, l.y, zG + l.h);
            const float r = c * 0.9f * scaleAt(l.x, l.y, zG + l.h);
            g.setShader(radial(h, r, 0xFFFFE7A8, 0.85f, 0.22f));
            cv->drawCircle(h, r, g);
        }
        for (const Glint &gl : glints) {
            g.setShader(radial(gl.at, gl.r, kGlow, 0.35f, 0.10f));
            cv->drawCircle(gl.at, gl.r, g);
        }
        SkPoint ctr = {W * 0.5f, H * 0.4f};
        if (!sc.buildings.empty()) {
            float x = 0, y = 0;
            for (const Building &bl : sc.buildings) {
                const SkPoint q = proj(bl.x + bl.w * 0.5f, bl.y + bl.d * 0.5f, zG);
                x += q.x(), y += q.y();
            }
            ctr = {x / sc.buildings.size(), y / sc.buildings.size()};
        }
        const float r = std::max(W, H) * 0.7f;
        g.setShader(radial(ctr, r, kGlow, 0.24f, 0.11f));
        cv->drawRect(SkRect::MakeWH(W, H), g);
    }
    cv->restore();
}

}  // namespace sw::wallpaper
