// The emerge / fuse-back animation of a popout bubble out of the bar, as plain C++ (no Skia, no
// Wayland): springs in; the shape's outline, its fillets and the damage rectangle out. It is meant
// to move into the plugin as is; the lab (main.cpp) only drives it and draws what it returns.
//
// The shape is declared, not blended: the model works out its outline each frame as a closed list
// of segments and circular arcs, and the shader only measures the distance to it (exact, inside
// and out: the lens and the shadow read true values next to every edge). The outline is
//  - the bar (a rounded rect),
//  - the popout's body (a rounded rect whose top runs along the bar's bottom line),
//  - and, where the two meet, a fillet on each side: the circle of radius f that touches both
//    (solved exactly: the two shapes grown by f cross at its centre). A rolling-ball fillet of two
//    convex shapes moves continuously with them, so the drop coming out of the bar, widening past
//    an island's end or settling needs no special case and no tuned constant: every length is a
//    parameter (in px at the output's scale), so it holds at any DPI.
// The neck: f is wide while the drop comes out (it pulls it out of the bar's edge) and falls to the
// popout's fillet as it settles; at rest the shape is today's fused popout. Where a fillet of the
// wanted radius doesn't fit (it would climb an island's end above its upper corners), the largest
// that does is used.
//
// Two springs carry it:
//  - grow: how far the bubble is out of the bar (its far edge, 0 = hidden inside the bar,
//    1 = the popout's full height);
//  - spread: its sides, each easing from the drop's (dropWidth wide, inside the bar's ends) to
//    the popout's final one: the growth is computed from the final rect, so a popout wider than
//    its island comes out of the island and widens past its ends toward where it will rest.
// Opening, grow leads and spread lags (a drop comes out, then widens); closing, spread leads (it
// narrows back into a drop) and grow follows (the drop is drawn back in).
//
// Flush with a rounded bar's end (the L): no fillet on that side; the popout's outer side runs
// straight down from the bar's end, its far corner the bar's radius while short, the popout's once
// out.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace fusionlab {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
    float r() const { return x + w; }
    float b() const { return y + h; }
    Rect outset(float d) const { return {x - d, y - d, w + 2 * d, h + 2 * d}; }
    Rect unite(const Rect &o) const {
        if (empty()) return o;
        if (o.empty()) return *this;
        float l = std::min(x, o.x), t = std::min(y, o.y);
        return {l, t, std::max(r(), o.r()) - l, std::max(b(), o.b()) - t};
    }
    Rect intersect(const Rect &o) const {
        float l = std::max(x, o.x), t = std::max(y, o.y);
        float rr = std::min(r(), o.r()), bb = std::min(b(), o.b());
        if (rr <= l || bb <= t) return {};
        return {l, t, rr - l, bb - t};
    }
    // Out to whole pixels (a damage rectangle).
    Rect pixels() const {
        if (empty()) return {};
        float l = std::floor(x), t = std::floor(y);
        return {l, t, std::ceil(r()) - l, std::ceil(b()) - t};
    }
};

// A damped spring toward `target`. Semi-implicit Euler in 1 ms steps: stable for any frame time.
struct Spring {
    float x = 0, v = 0, target = 0;
    bool atRest() const { return x == target && v == 0; }
    void step(float dt, float stiffness, float damping) {
        const float c = 2.0f * damping * std::sqrt(stiffness);
        while (dt > 0) {
            const float h = std::min(dt, 0.001f);
            v += (-stiffness * (x - target) - c * v) * h;
            x += v * h;
            dt -= h;
        }
        if (std::fabs(x - target) < 2e-4f && std::fabs(v) < 2e-3f) {
            x = target;
            v = 0;
        }
    }
};

// How the fillets' radius moves while the bubble comes out: no neck (the rest fillet all along), a
// neck (wide fillets pulling the drop out of the bar, falling to the rest fillet), a longer or a
// shorter one.
enum class Neck { None = 0, Neck, Long, Short };
inline const char *neckName(Neck n) {
    switch (n) {
    case Neck::None: return "no neck (fillet only)";
    case Neck::Neck: return "neck";
    case Neck::Long: return "long neck";
    case Neck::Short: return "short neck";
    }
    return "?";
}

struct SpringTune {
    float stiffness, damping;
};

// Every length in px at the output's scale (the lab multiplies them by --scale).
struct Params {
    // The popout at rest.
    float width = 380, height = 344, radius = 22, fillet = 14;
    // The drop it starts as, and how far inside the bar its far edge starts (a delay: nothing
    // shows until it crosses the bar's bottom line).
    float dropWidth = 46, hide = 14;
    // The neck: the fillets' radius while the bubble comes out, falling to `fillet` as it is out
    // (an exponent on grow: > 1 keeps the neck longer), and no more than neckGrowth px per px the
    // drop has travelled (from `hide` px).
    float neckK = 64, neckCurve = 1.6f, neckGrowth = 1.5f;
    Neck neck = Neck::Neck;
    // Opening: grow leads, spread lags. Closing: spread leads, grow follows.
    SpringTune openGrow{190, 0.62f}, openSpread{95, 0.78f};
    SpringTune closeGrow{150, 0.95f}, closeSpread{260, 1.0f};
    // What reads the distance past the outline, for the damage bound: the shadow (its reach past
    // the edge, and how far down it is cast) and the lens (its band inside the edge).
    float shadowReach = 26, shadowDrop = 6, lensBand = 18;
    // A popout this close to an end of a rounded bar (a floating bar, an island) is put flush with
    // that end: the L. Closer than the bar's corner and the fillet there is no room for the bar's
    // end beside the popout, so it snaps from the bar's radius + fillet + this.
    float snap = 24;
};

struct V2 {
    float x = 0, y = 0;
};
inline V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
inline V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
inline V2 operator*(V2 a, float s) { return {a.x * s, a.y * s}; }
inline float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline float len(V2 a) { return std::sqrt(dot(a, a)); }

constexpr float kPi = 3.14159265358979f;

// A piece of an outline, in the outline's direction: a segment a -> b, or an arc of the circle
// (c, r) from angle t0 to t1 (screen angles, y down: growing angles turn clockwise on screen). Its
// parameter: 0..1 along a segment, the angle along an arc.
struct Piece {
    bool arc = false;
    V2 a, b;
    V2 c;
    float r = 0, t0 = 0, t1 = 0;

    static Piece seg(V2 a, V2 b) { Piece p; p.a = a; p.b = b; return p; }
    static Piece arcOf(V2 c, float r, float t0, float t1) {
        Piece p;
        p.arc = true;
        p.c = c, p.r = r, p.t0 = t0, p.t1 = t1;
        p.a = p.point(t0), p.b = p.point(t1);
        return p;
    }
    float u0() const { return arc ? t0 : 0.0f; }
    float u1() const { return arc ? t1 : 1.0f; }
    V2 point(float u) const { return arc ? V2{c.x + r * std::cos(u), c.y + r * std::sin(u)} : a + (b - a) * u; }
    float length() const { return arc ? r * std::fabs(t1 - t0) : len(b - a); }
    Piece sub(float ua, float ub) const { return arc ? arcOf(c, r, ua, ub) : seg(point(ua), point(ub)); }
    // The parameter of its point nearest q.
    float nearest(V2 q) const {
        if (!arc) {
            const V2 d = b - a;
            const float l2 = dot(d, d);
            return l2 > 0 ? std::clamp(dot(q - a, d) / l2, 0.0f, 1.0f) : 0.0f;
        }
        const float mid = 0.5f * (t0 + t1);
        const float u = mid + std::remainder(std::atan2(q.y - c.y, q.x - c.x) - mid, 2 * kPi);
        return std::clamp(u, std::min(t0, t1), std::max(t0, t1));
    }
};

// A rounded rect with a radius per corner (tl tr br bl).
struct RRect {
    float l = 0, t = 0, r = 0, b = 0;
    float rad[4] = {0, 0, 0, 0};
};

// Its outline, clockwise from the top edge's left end. Zero-length pieces are left out.
inline std::vector<Piece> contour(const RRect &q) {
    const float tl = q.rad[0], tr = q.rad[1], br = q.rad[2], bl = q.rad[3];
    std::vector<Piece> o;
    auto add = [&](Piece p) { if (p.length() > 1e-4f) o.push_back(p); };
    add(Piece::seg({q.l + tl, q.t}, {q.r - tr, q.t}));
    add(Piece::arcOf({q.r - tr, q.t + tr}, tr, -0.5f * kPi, 0));
    add(Piece::seg({q.r, q.t + tr}, {q.r, q.b - br}));
    add(Piece::arcOf({q.r - br, q.b - br}, br, 0, 0.5f * kPi));
    add(Piece::seg({q.r - br, q.b}, {q.l + bl, q.b}));
    add(Piece::arcOf({q.l + bl, q.b - bl}, bl, 0.5f * kPi, kPi));
    add(Piece::seg({q.l, q.b - bl}, {q.l, q.t + tl}));
    add(Piece::arcOf({q.l + tl, q.t + tl}, tl, kPi, 1.5f * kPi));
    return o;
}

// A place on a contour: its piece and the parameter there (the nearest to a point; ties go to
// the earlier piece).
struct Cut {
    int i = 0;
    float u = 0;
};
inline Cut cutAt(const std::vector<Piece> &c, V2 q) {
    Cut best;
    float bd = 1e30f;
    for (int i = 0; i < int(c.size()); ++i) {
        const float u = c[i].nearest(q);
        const float d = len(c[i].point(u) - q);
        if (d < bd - 1e-4f) bd = d, best = {i, u};
    }
    return best;
}
// The contour from one place forward to another (around the end if need be), onto `out`.
inline void walk(const std::vector<Piece> &c, Cut from, Cut to, std::vector<Piece> &out) {
    const int n = int(c.size());
    if (n == 0) return;
    auto push = [&](Piece p) { if (p.length() > 1e-4f) out.push_back(p); };
    if (from.i == to.i && from.u <= to.u + 1e-6f) {
        push(c[from.i].sub(from.u, to.u));
        return;
    }
    push(c[from.i].sub(from.u, c[from.i].u1()));
    for (int i = (from.i + 1) % n; i != to.i; i = (i + 1) % n) push(c[i]);
    push(c[to.i].sub(c[to.i].u0(), to.u));
}

// A rounded rect grown by f, as what its boundary is made of: the sides (axis lines over a range)
// and the corners (circles of radius r + f over a quadrant).
struct Grown {
    struct El {
        int kind;          // 0 horizontal line, 1 vertical line, 2 circle
        float v, lo, hi;   // a line: y (or x), over x (or y) lo..hi
        V2 c;              // a circle
        float r, sx, sy;   // its radius and quadrant (signs of x - cx, y - cy)
    };
    El el[8];
    Grown(const RRect &q, float f) {
        const float tl = q.rad[0], tr = q.rad[1], br = q.rad[2], bl = q.rad[3];
        el[0] = {0, q.t - f, q.l + tl, q.r - tr, {}, 0, 0, 0};
        el[1] = {1, q.r + f, q.t + tr, q.b - br, {}, 0, 0, 0};
        el[2] = {0, q.b + f, q.l + bl, q.r - br, {}, 0, 0, 0};
        el[3] = {1, q.l - f, q.t + tl, q.b - bl, {}, 0, 0, 0};
        el[4] = {2, 0, 0, 0, {q.l + tl, q.t + tl}, tl + f, -1, -1};
        el[5] = {2, 0, 0, 0, {q.r - tr, q.t + tr}, tr + f, 1, -1};
        el[6] = {2, 0, 0, 0, {q.r - br, q.b - br}, br + f, 1, 1};
        el[7] = {2, 0, 0, 0, {q.l + bl, q.b - bl}, bl + f, -1, 1};
    }
};
// Where two grown rounded rects' boundaries cross.
inline void crossings(const Grown &A, const Grown &B, std::vector<V2> &out) {
    constexpr float e = 1e-3f;
    auto onEl = [&](const Grown::El &g, V2 p) {
        if (g.kind == 0) return std::fabs(p.y - g.v) < 0.01f && p.x >= g.lo - e && p.x <= g.hi + e;
        if (g.kind == 1) return std::fabs(p.x - g.v) < 0.01f && p.y >= g.lo - e && p.y <= g.hi + e;
        return g.sx * (p.x - g.c.x) >= -e && g.sy * (p.y - g.c.y) >= -e;
    };
    auto lineCircle = [&](const Grown::El &l, const Grown::El &c, V2 *p) {
        const float d = l.v - (l.kind == 0 ? c.c.y : c.c.x);
        if (std::fabs(d) > c.r) return 0;
        const float h = std::sqrt(std::max(0.0f, c.r * c.r - d * d));
        const float m = l.kind == 0 ? c.c.x : c.c.y;
        for (int i = 0; i < 2; ++i) {
            const float w = m + (i ? h : -h);
            p[i] = l.kind == 0 ? V2{w, l.v} : V2{l.v, w};
        }
        return 2;
    };
    for (const auto &a : A.el)
        for (const auto &b : B.el) {
            V2 p[2];
            int n = 0;
            if (a.kind < 2 && b.kind < 2) {
                if (a.kind == b.kind) continue;
                p[0] = a.kind == 0 ? V2{b.v, a.v} : V2{a.v, b.v};
                n = 1;
            } else if (a.kind < 2) {
                n = lineCircle(a, b, p);
            } else if (b.kind < 2) {
                n = lineCircle(b, a, p);
            } else {
                const V2 d = b.c - a.c;
                const float D = len(d);
                if (D < 1e-6f || D > a.r + b.r || D < std::fabs(a.r - b.r)) continue;
                const float x = (D * D + a.r * a.r - b.r * b.r) / (2 * D);
                const float h = std::sqrt(std::max(0.0f, a.r * a.r - x * x));
                const V2 u = d * (1 / D), m = a.c + u * x, nrm{-u.y, u.x};
                p[0] = m + nrm * h, p[1] = m - nrm * h;
                n = 2;
            }
            for (int i = 0; i < n; ++i)
                if (onEl(a, p[i]) && onEl(b, p[i])) out.push_back(p[i]);
        }
}

// A fillet: the circle (c, f) touching the bar at ta and the popout at tb. f == 0: none (a flush
// side), the outline steps straight from ta to tb.
struct Fillet {
    V2 c, ta, tb;
    float f = 0;
};

// The field the shader draws, in window px.
struct Field {
    Rect bar;            // the bar's box
    float barRadius = 0; // its corner radius (0: a full-width strip)
    bool hasBox = false; // the popout shows (its far edge is past the bar's bottom line)
    Rect box;            // the popout's body below the bar's bottom line (hit tests, the HUD)
    Fillet fillet[2];    // left, right
    std::vector<Piece> outline;  // closed: the bar over the top, a fillet, the popout, a fillet
    std::vector<int> loops;      // where each closed loop after the first starts in `outline` (a
                                 // shape broken away from the bar is a loop of its own; the shader's
                                 // crossing parity takes any number)
    Rect bound2;                 // a broken-away shape's own bound (empty: none)
    Rect bound;          // what the outline changes from the bar's (the popout, its fillets and the
                         // part of the bar's outline they replace)
    Rect near;           // bound out by what reads the distance: past it the field is the bar's
    float deep[4] = {0, 0, 0, 0};  // l t r b: inside the body, further than the lens band from any edge
    float fWant = 0;     // the neck's radius this frame (each side's may be less: what fits)
    bool flushL = false, flushR = false;
    Rect content;        // where the content sits at rest (whole px): uncovered in place
};

// The outline as the shader takes it: pieces that run one way in y (an arc split at its top and
// bottom), each two float4s: (a, b) and (c, r, side), side the arc's half of its circle (-1 left,
// +1 right; 0 a segment), doubled for a concave arc. The outline runs clockwise on screen: a
// segment's outside is to its left as it runs (e.y, -e.x).
struct Prim {
    float a[4], b[4];
};
inline void prims(const std::vector<Piece> &outline, std::vector<Prim> &out);
// Several closed loops (`loops`: where each after the first starts): each joined up on its own.
inline void prims(const std::vector<Piece> &outline, const std::vector<int> &loops, std::vector<Prim> &out) {
    if (loops.empty()) return prims(outline, out);
    out.clear();
    std::vector<Prim> one;
    for (size_t k = 0; k <= loops.size(); ++k) {
        const int from = k ? loops[k - 1] : 0, to = k < loops.size() ? loops[k] : int(outline.size());
        if (to <= from) continue;
        prims(std::vector<Piece>(outline.begin() + from, outline.begin() + to), one);
        out.insert(out.end(), one.begin(), one.end());
    }
}
inline void prims(const std::vector<Piece> &outline, std::vector<Prim> &out) {
    out.clear();
    auto emit = [&](const Piece &p) {
        if (p.length() < 1e-4f) return;
        Prim q{};
        q.a[0] = p.a.x, q.a[1] = p.a.y, q.a[2] = p.b.x, q.a[3] = p.b.y;
        if (p.arc) {
            q.b[0] = p.c.x, q.b[1] = p.c.y, q.b[2] = p.r;
            // The half of its circle; doubled for a concave arc (a fillet: run with falling
            // angles on the clockwise outline, the shape outside its circle).
            q.b[3] = (std::cos(0.5f * (p.t0 + p.t1)) < 0 ? -1.0f : 1.0f) * (p.t1 < p.t0 ? 2.0f : 1.0f);
        }
        out.push_back(q);
    };
    for (const Piece &p : outline) {
        if (!p.arc) {
            emit(p);
            continue;
        }
        // Split at the angles where sin = +-1 (pi/2 + k pi) strictly inside the sweep.
        const float lo = std::min(p.t0, p.t1), hi = std::max(p.t0, p.t1);
        float cuts[8];
        int n = 0;
        for (float k = std::ceil((lo - 0.5f * kPi) / kPi); 0.5f * kPi + k * kPi < hi && n < 8; k += 1) {
            const float t = 0.5f * kPi + k * kPi;
            if (t > lo + 1e-5f && t < hi - 1e-5f) cuts[n++] = t;
        }
        if (p.t1 < p.t0) std::reverse(cuts, cuts + n);
        float from = p.t0;
        for (int i = 0; i < n; ++i) emit(p.sub(from, cuts[i])), from = cuts[i];
        emit(p.sub(from, p.t1));
    }
    // One point per join, bit for bit: each piece starts where the one before ends (an arc's end
    // from cos/sin is a hair off a segment's; on that pixel row a ray would cross both, or neither).
    for (size_t i = 0; i < out.size(); ++i) {
        const Prim &prev = out[(i + out.size() - 1) % out.size()];
        out[i].a[0] = prev.a[2], out[i].a[1] = prev.a[3];
    }
}

inline Rect boundsOf(const Piece &p) {
    float l = std::min(p.a.x, p.b.x), r = std::max(p.a.x, p.b.x);
    float t = std::min(p.a.y, p.b.y), b = std::max(p.a.y, p.b.y);
    if (p.arc) {
        const float lo = std::min(p.t0, p.t1), hi = std::max(p.t0, p.t1);
        for (float k = std::ceil(lo / (0.5f * kPi)); k * 0.5f * kPi <= hi; k += 1) {
            const V2 q = p.point(k * 0.5f * kPi);
            l = std::min(l, q.x), r = std::max(r, q.x), t = std::min(t, q.y), b = std::max(b, q.y);
        }
    }
    return {l, t, std::max(r - l, 1e-3f), std::max(b - t, 1e-3f)};
}

class Bubble {
public:
    Params p;

    void setBar(Rect bar, float barRadius) {
        bar_ = bar;
        barRadius_ = barRadius;
    }
    // Where the popout comes out: its final rect centred on x and kept on the screen; on a rounded
    // bar (a floating bar, an island) put flush with an end it is near (the L). A popout no wider
    // than the bar stays under it; a wider one runs past the bar's ends (flush with one of them
    // when it is near, the one on the side clicked). The drop it comes out as sits inside the bar,
    // clear of its rounded ends (or in the flushed end).
    void place(float x, float screenW) {
        flushL_ = flushR_ = false;
        const float W = p.width, m = 8;
        float L = x - W * 0.5f;
        auto clampScreen = [&] { L = std::clamp(L, m, std::max(m, screenW - m - W)); };
        if (barRadius_ <= 0) {
            clampScreen();
        } else {
            const float room = barRadius_ + p.fillet + p.snap;
            if (W <= bar_.w) {
                L = std::clamp(L, bar_.x, bar_.r() - W);
                flushL_ = L < bar_.x + room;
                flushR_ = L + W > bar_.r() - room;
                if (flushL_ && flushR_) L = bar_.x + (bar_.w - W) * 0.5f;
                else if (flushL_) L = bar_.x;
                else if (flushR_) L = bar_.r() - W;
            } else {
                clampScreen();
                // Near an end: the popout's own end is (its centre a half width in), or the place
                // asked for is (a click at an island's end: the popout runs away from that end).
                const bool nearL = std::fabs(L - bar_.x) < room || x < bar_.x + room;
                const bool nearR = std::fabs(L + W - bar_.r()) < room || x > bar_.r() - room;
                const bool right = nearL && nearR ? x >= bar_.x + bar_.w * 0.5f : nearR;
                if (nearL || nearR) {
                    const float want = right ? bar_.r() - W : bar_.x;
                    const float was = L;
                    L = want;
                    clampScreen();
                    if (std::fabs(L - want) < 0.5f) (right ? flushR_ : flushL_) = true;
                    else L = was;
                }
            }
        }
        contentL_ = std::round(L);
        finalL_ = contentL_;
        finalR_ = finalL_ + W;
        // Flush with both ends (a popout as wide as the bar, near enough): the shape is the bar's
        // width, the content stays centred in it.
        if (flushL_ && flushR_) finalL_ = bar_.x, finalR_ = bar_.r();
        // The drop.
        const float dw = std::min(p.dropWidth, finalR_ - finalL_);
        if (barRadius_ <= 0) {
            dropL_ = (finalL_ + finalR_ - dw) * 0.5f;
        } else if (flushL_ && flushR_) {
            dropL_ = bar_.x, dropR_ = bar_.r();
            anchor_ = (finalL_ + finalR_) * 0.5f;
            return;
        } else if (flushR_) {
            dropL_ = bar_.r() - dw;
        } else if (flushL_) {
            dropL_ = bar_.x;
        } else {
            const float lo = bar_.x + barRadius_, hi = std::max(lo, bar_.r() - barRadius_ - dw);
            dropL_ = std::clamp((finalL_ + finalR_ - dw) * 0.5f, lo, hi);
        }
        dropR_ = dropL_ + dw;
        anchor_ = (finalL_ + finalR_) * 0.5f;
    }
    float anchor() const { return anchor_; }
    bool flushLeft() const { return flushL_; }
    bool flushRight() const { return flushR_; }
    // The popout at rest, where its content sits (whole px).
    Rect finalRect() const { return {contentL_, bar_.b(), std::round(p.width), std::round(p.height)}; }

    void open(bool on) {
        opening_ = on;
        grow_.target = spread_.target = on ? 1.0f : 0.0f;
    }
    bool isOpen() const { return opening_; }
    bool moving() const { return !grow_.atRest() || !spread_.atRest(); }

    void step(float dt) {
        const SpringTune g = opening_ ? p.openGrow : p.closeGrow;
        const SpringTune s = opening_ ? p.openSpread : p.closeSpread;
        grow_.step(dt, g.stiffness, g.damping);
        spread_.step(dt, s.stiffness, s.damping);
    }
    // Scrubbing (paused): both springs put at one progress, at rest there.
    void scrub(float t) {
        grow_ = {t, 0, t};
        spread_ = {t, 0, t};
        opening_ = t > 0.5f;
    }
    float grow() const { return grow_.x; }
    float spread() const { return spread_.x; }

    Field field() const {
        Field f;
        f.bar = bar_;
        f.barRadius = barRadius_;
        f.flushL = flushL_;
        f.flushR = flushR_;
        f.content = finalRect();
        const float g = grow_.x, s = std::clamp(spread_.x, -0.2f, 1.3f), sc = std::clamp(s, 0.0f, 1.0f);
        const float yB = bar_.b(), Rb = barRadius_;
        // The far edge: `hide` px inside the bar at 0, the full height out at 1.
        const float Y = yB + (-p.hide + (p.height + p.hide) * g);
        const float d = Y - yB;
        // The sides: each from the drop's to the final one (spread).
        const float L = dropL_ + (finalL_ - dropL_) * s, R = std::max(L + 1.0f, dropR_ + (finalR_ - dropR_) * s);
        f.box = {L, yB, R - L, std::max(0.0f, d)};
        // The neck.
        {
            const float curve = p.neck == Neck::Long ? p.neckCurve * 1.6f : p.neck == Neck::Short ? p.neckCurve * 0.6f : p.neckCurve;
            const float out = std::pow(std::clamp(std::min(g, sc + 0.25f), 0.0f, 1.0f), curve);
            const float travelled = std::max(0.0f, Y - (yB - p.hide));
            f.fWant = p.neck == Neck::None ? p.fillet
                                           : std::min(p.neckK + (p.fillet - p.neckK) * out, p.hide + travelled * p.neckGrowth);
            f.fWant = std::max(f.fWant, 0.0f);
        }
        f.hasBox = d > 0.01f;
        if (!f.hasBox) return f;

        // The popout's corners. Far: a drop's half width, eased to the popout's radius. Top (where
        // it meets the bar): rounded as much as the fillet there, or as far as it runs past the
        // bar's end, up to the popout's radius (inside the fillet's pocket under the bar, the
        // popout's own corner past the end). Flush: the outer side carries the bar's end down (its
        // top at the bar's lower corner), its far corner the bar's radius while within one radius
        // of the bar's bottom, easing to the popout's over the next two.
        const float dw = std::min(p.dropWidth, finalR_ - finalL_);
        const float farR = std::max(0.0f, dw * 0.5f + (p.radius - dw * 0.5f) * sc);
        float outerR;
        {
            const float e = std::clamp((d - Rb) / std::max(2.0f * Rb, 1.0f), 0.0f, 1.0f);
            outerR = Rb + (p.radius - Rb) * e * e * (3 - 2 * e);
        }
        const bool flush[2] = {flushL_ && Rb > 0, flushR_ && Rb > 0};
        float over[2] = {0, 0};
        if (Rb > 0) {
            over[0] = std::max(0.0f, bar_.x - L);
            over[1] = std::max(0.0f, R - bar_.r());
        }
        float top[2], ty[2], bot[2];
        for (int i = 0; i < 2; ++i) {
            top[i] = flush[i] ? 0.0f : std::min(p.radius, std::max(f.fWant, over[i]));
            ty[i] = flush[i] ? yB - Rb : yB;
            bot[i] = flush[i] ? outerR : farR;
        }
        // Fit: each side's corners within its height, each edge's within the width.
        const float w = R - L;
        for (int i = 0; i < 2; ++i) {
            const float h = Y - ty[i];
            if (top[i] + bot[i] > h) {
                const float k = h / (top[i] + bot[i]);
                top[i] *= k, bot[i] *= k;
            }
        }
        if (top[0] + top[1] > w) { const float k = w / (top[0] + top[1]); top[0] *= k, top[1] *= k; }
        if (bot[0] + bot[1] > w) { const float k = w / (bot[0] + bot[1]); bot[0] *= k, bot[1] *= k; }
        // Each side's body (its own top; the other side's column fitted to that height). They share
        // the far edge and its corners.
        RRect body[2];
        for (int i = 0; i < 2; ++i) {
            RRect &q = body[i];
            q.l = L, q.r = R, q.t = ty[i], q.b = Y;
            q.rad[0] = top[0], q.rad[1] = top[1], q.rad[2] = bot[1], q.rad[3] = bot[0];
            const int o = 1 - i;  // the other column: tl/bl (0) or tr/br (1)
            const float h = Y - q.t;
            float &ot = q.rad[o == 0 ? 0 : 1], &ob = q.rad[o == 0 ? 3 : 2];
            if (ot + ob > h) { const float k = h / (ot + ob); ot *= k, ob *= k; }
        }
        RRect barRR{bar_.x, bar_.y, bar_.r(), yB, {Rb, Rb, Rb, Rb}};

        // The fillets.
        for (int i = 0; i < 2; ++i) {
            Fillet &fl = f.fillet[i];
            if (flush[i]) {
                fl.f = 0;
                fl.ta = fl.tb = {i == 0 ? bar_.x : bar_.r(), yB - Rb};
                continue;
            }
            fl = solveFillet(barRR, body[i], i == 0 ? -1 : 1, f.fWant);
        }

        // The outline: the bar from the left fillet over the top to the right one, the right
        // fillet, the popout from there round its far edge to the left fillet, the left fillet.
        const std::vector<Piece> cb = contour(barRR), cR = contour(body[1]), cL = contour(body[0]);
        walk(cb, cutAt(cb, f.fillet[0].ta), cutAt(cb, f.fillet[1].ta), f.outline);
        const size_t barEnd = f.outline.size();
        connector(f.fillet[1], true, f.outline);
        const V2 mid{(L + bot[0] + R - bot[1]) * 0.5f, Y};
        walk(cR, cutAt(cR, f.fillet[1].tb), cutAt(cR, mid), f.outline);
        walk(cL, cutAt(cL, mid), cutAt(cL, f.fillet[0].tb), f.outline);
        connector(f.fillet[0], false, f.outline);
        // What changed from the bar's outline.
        Rect bd{L, yB, R - L, d};
        for (size_t i = barEnd; i < f.outline.size(); ++i) bd = bd.unite(boundsOf(f.outline[i]));
        for (const Fillet &fl : f.fillet) bd = bd.unite(Rect{fl.ta.x, fl.ta.y, 1e-3f, 1e-3f});
        f.bound = bd;
        f.near = bd.outset(std::max(p.shadowReach, p.lensBand) + 2.0f);
        // Deep inside: the body inset by the lens band and its largest corner (a point that far in
        // from both sides of a corner is that far from its arc too).
        {
            const float m = p.lensBand + 2.0f + std::max({top[0], top[1], bot[0], bot[1]});
            f.deep[0] = L + m, f.deep[1] = yB + m, f.deep[2] = R - m, f.deep[3] = Y - m;
        }
        return f;
    }

    // What the frame redraws for the shape: where the distance differs from the bar's alone and is
    // read (the edge, the lens band inside, the shadow's reach outside: `near`), and that moved down
    // by the shadow's drop (the shadow reads the field above the pixel). Empty with no popout.
    static Rect reach(const Field &f, const Params &p) {
        if (!f.hasBox) return {};
        Rect r = f.near.outset(1.0f);  // the normal reads half a pixel further
        Rect sh = r;
        sh.y += p.shadowDrop;
        r = r.unite(sh);
        // Above the bar's top nothing changes (the fillets stay below its upper corners).
        const float top = f.bar.y - 2.0f;
        if (r.y < top) {
            r.h = r.b() - top;
            r.y = top;
        }
        return r;
    }

private:
    // The circle of radius f touching the bar and the body on one side (-1 left, +1 right): where
    // the two grown by f cross (the crossing furthest to that side). It must touch the bar below its
    // upper corners (else it would climb an island's end): the widest f up to `want` that does.
    Fillet solveFillet(const RRect &bar, const RRect &body, int side, float want) const {
        const std::vector<Piece> cb = contour(bar), cx = contour(body);
        const float lowest = bar.t + barRadius_ - 1e-3f;
        auto at = [&](float f, Fillet &out) {
            std::vector<V2> pts;
            crossings(Grown(bar, f), Grown(body, f), pts);
            if (pts.empty()) return false;
            V2 c = pts[0];
            for (const V2 &q : pts)
                if (side * q.x > side * c.x) c = q;
            const Cut ka = cutAt(cb, c), kb = cutAt(cx, c);
            out.c = c, out.f = f;
            out.ta = cb[ka.i].point(ka.u);
            out.tb = cx[kb.i].point(kb.u);
            return out.ta.y >= lowest;
        };
        const float fMin = 0.02f;
        Fillet best;
        if (at(std::max(want, fMin), best)) return best;
        float lo = fMin, hi = std::max(want, fMin);
        if (!at(lo, best)) {
            // No room at all (should not happen): a corner, no fillet.
            Fillet none;
            const Cut kb = cutAt(cx, {side < 0 ? body.l : body.r, body.t});
            none.tb = cx[kb.i].point(kb.u);
            const Cut ka = cutAt(cb, none.tb);
            none.ta = cb[ka.i].point(ka.u);
            return none;
        }
        for (int it = 0; it < 18; ++it) {
            const float m = 0.5f * (lo + hi);
            Fillet t;
            if (at(m, t)) lo = m, best = t;
            else hi = m;
        }
        return best;
    }
    // A fillet's arc (the short way round its circle), or the step of a flush side.
    static void connector(const Fillet &fl, bool barToBody, std::vector<Piece> &out) {
        const V2 a = barToBody ? fl.ta : fl.tb, b = barToBody ? fl.tb : fl.ta;
        Piece p;
        if (fl.f > 0) {
            const float ta = std::atan2(a.y - fl.c.y, a.x - fl.c.x), tb = std::atan2(b.y - fl.c.y, b.x - fl.c.x);
            p = Piece::arcOf(fl.c, fl.f, ta, ta + std::remainder(tb - ta, 2 * kPi));
            p.a = a, p.b = b;  // the very points the bar's and the body's pieces end at
        } else {
            p = Piece::seg(a, b);
        }
        if (p.length() > 1e-4f) out.push_back(p);
    }

    Rect bar_;
    float barRadius_ = 0;
    float anchor_ = 400;
    float finalL_ = 0, finalR_ = 0, contentL_ = 0, dropL_ = 0, dropR_ = 0;
    bool flushL_ = false, flushR_ = false;
    bool opening_ = false;
    Spring grow_, spread_;
};

}  // namespace fusionlab
