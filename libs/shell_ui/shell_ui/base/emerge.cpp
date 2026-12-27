#include "shell_ui/base/emerge.hpp"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::emerge {

namespace {
constexpr float kPi = 3.14159265358979f;

V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
V2 operator*(V2 a, float s) { return {a.x * s, a.y * s}; }
float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
float len(V2 a) { return std::sqrt(dot(a, a)); }
}  // namespace

// A rounded rect with a radius per corner (tl tr br bl).
struct RRect {
    float l = 0, t = 0, r = 0, b = 0;
    float rad[4] = {0, 0, 0, 0};
};

Rect Rect::unite(const Rect &o) const {
    if (empty()) return o;
    if (o.empty()) return *this;
    const float l = std::min(x, o.x), t = std::min(y, o.y);
    return {l, t, std::max(r(), o.r()) - l, std::max(b(), o.b()) - t};
}

namespace {
// The slide's ease: cubic-bezier(0.42, 0, 0.58, 1), ease-in-out (slow out, quick through the
// middle, slow in), y at x by Newton's method on the curve's x (bisection where that stalls).
float ease(float u) {
    if (u <= 0) return 0;
    if (u >= 1) return 1;
    constexpr float x1 = 0.42f, y1 = 0.0f, x2 = 0.58f, y2 = 1.0f;
    auto bx = [](float s) { return 3 * (1 - s) * (1 - s) * s * x1 + 3 * (1 - s) * s * s * x2 + s * s * s; };
    auto dbx = [](float s) { return 3 * (1 - s) * (1 - s) * x1 + 6 * (1 - s) * s * (x2 - x1) + 3 * s * s * (1 - x2); };
    float s = u;
    for (int i = 0; i < 8; ++i) {
        const float d = dbx(s);
        if (std::fabs(d) < 1e-5f) break;
        s = std::clamp(s - (bx(s) - u) / d, 0.0f, 1.0f);
    }
    if (std::fabs(bx(s) - u) > 1e-5f) {
        float lo = 0, hi = 1;
        for (int k = 0; k < 24; ++k) {
            s = (lo + hi) * 0.5f;
            (bx(s) < u ? lo : hi) = s;
        }
    }
    return 3 * (1 - s) * (1 - s) * s * y1 + 3 * (1 - s) * s * s * y2 + s * s * s;
}
}  // namespace

void Spring::step(float dt, float stiffness, float) {
    if (x == target && (v == 0 || t >= 1)) {
        v = 0, aim = target, from = x, t = 1;
        return;
    }
    // A new ease: the first step, one finished, or a target moved by more than a quarter of the
    // way it had to go (a turn back, a new place); a smaller drift is followed in this one.
    const float span = std::fabs(aim - from);
    if (std::isnan(aim) || t >= 1 || std::fabs(target - aim) > 0.25f * std::max(span, 1e-3f)) from = x, t = 0;
    aim = target;
    const float dur = std::clamp(4.0f / std::sqrt(std::max(stiffness, 1.0f)), 0.12f, 0.6f);
    t = std::min(1.0f, t + dt / dur);
    x = from + (target - from) * ease(t);
    v = 1;
    if (t >= 1) x = target, v = 0;
}

Piece Piece::seg(V2 a, V2 b) {
    Piece p;
    p.a = a, p.b = b;
    return p;
}
Piece Piece::arcOf(V2 c, float r, float t0, float t1) {
    Piece p;
    p.arc = true;
    p.c = c, p.r = r, p.t0 = t0, p.t1 = t1;
    p.a = p.point(t0), p.b = p.point(t1);
    return p;
}
V2 Piece::point(float u) const { return arc ? V2{c.x + r * std::cos(u), c.y + r * std::sin(u)} : a + (b - a) * u; }
float Piece::length() const { return arc ? r * std::fabs(t1 - t0) : len(b - a); }
Piece Piece::sub(float ua, float ub) const { return arc ? arcOf(c, r, ua, ub) : seg(point(ua), point(ub)); }
float Piece::nearest(V2 q) const {
    if (!arc) {
        const V2 d = b - a;
        const float l2 = dot(d, d);
        return l2 > 0 ? std::clamp(dot(q - a, d) / l2, 0.0f, 1.0f) : 0.0f;
    }
    const float mid = 0.5f * (t0 + t1);
    const float u = mid + std::remainder(std::atan2(q.y - c.y, q.x - c.x) - mid, 2 * kPi);
    return std::clamp(u, std::min(t0, t1), std::max(t0, t1));
}

namespace {

// A rounded rect's outline, clockwise from the top edge's left end (no zero-length pieces).
std::vector<Piece> contour(const RRect &q) {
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

// A place on a contour: its piece and the parameter there (the nearest to a point; ties go to the
// earlier piece).
struct Cut {
    int i = 0;
    float u = 0;
};
Cut cutAt(const std::vector<Piece> &c, V2 q) {
    Cut best;
    float bd = 1e30f;
    for (int i = 0; i < int(c.size()); ++i) {
        const float u = c[i].nearest(q);
        const float d = len(c[i].point(u) - q);
        if (d < bd - 1e-4f) bd = d, best = {i, u};
    }
    return best;
}
// The contour from one place forward to another (round the end if need be), onto `out`.
void walk(const std::vector<Piece> &c, Cut from, Cut to, std::vector<Piece> &out) {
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

// A rounded rect grown by f: its sides (axis lines over a range) and corners (circles of radius
// r + f over a quadrant).
struct Grown {
    struct El {
        int kind;         // 0 horizontal line, 1 vertical line, 2 circle
        float v, lo, hi;  // a line: y (or x), over x (or y) lo..hi
        V2 c;             // a circle
        float r, sx, sy;  // its radius and quadrant (signs of x - cx, y - cy)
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
void crossings(const Grown &A, const Grown &B, std::vector<V2> &out) {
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

Rect boundsOf(const Piece &p) {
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

// A fillet's arc (the short way round its circle), or the step of a flush side.
void connector(const Fillet &fl, bool barToBody, std::vector<Piece> &out) {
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

}  // namespace

void Bubble::setBar(Rect bar, float radius) {
    bar_ = bar;
    barRadius_ = radius;
}

void Bubble::configure(float u0, float u1, float from) {
    const float Rb = barRadius_;
    flushL_ = Rb > 0 && std::fabs(u0 - bar_.x) < 0.5f;
    flushR_ = Rb > 0 && std::fabs(u1 - bar_.r()) < 0.5f;
    finalL_ = u0, finalR_ = std::max(u0 + 1.0f, u1);
    // Flush with both ends (as long as the island): the shape is the bar's own length.
    if (flushL_ && flushR_) finalL_ = bar_.x, finalR_ = bar_.r();
    const float dw = std::min(p.dropWidth, finalR_ - finalL_);
    if (Rb <= 0) {
        dropL_ = std::clamp(from - dw * 0.5f, finalL_, finalR_ - dw);
    } else if (flushL_ && flushR_) {
        dropL_ = bar_.x, dropR_ = bar_.r();
        return;
    } else if (flushR_) {
        dropL_ = bar_.r() - dw;
    } else if (flushL_) {
        dropL_ = bar_.x;
    } else {
        const float lo = bar_.x + Rb, hi = std::max(lo, bar_.r() - Rb - dw);
        dropL_ = std::clamp(from - dw * 0.5f, lo, hi);
    }
    dropR_ = dropL_ + dw;
}

void Bubble::open(bool on) {
    opening_ = on;
    grow_.target = spread_.target = on ? 1.0f : 0.0f;
}

void Bubble::step(float dt) {
    const SpringTune g = opening_ ? p.openGrow : p.closeGrow;
    const SpringTune s = opening_ ? p.openSpread : p.closeSpread;
    grow_.step(dt, g.stiffness, g.damping);
    spread_.step(dt, s.stiffness, s.damping);
}

void Bubble::hold(float t, bool opening) {
    grow_ = {t, 0, t};
    spread_ = {t, 0, t};
    opening_ = opening;
}

Field Bubble::field() const {
    Field f;
    const float g = grow_.x, s = std::clamp(spread_.x, -0.2f, 1.3f), sc = std::clamp(s, 0.0f, 1.0f);
    const float yB = bar_.b(), Rb = barRadius_;
    // The far edge: `hide` px inside the bar at 0, the full height out at 1.
    const float Y = yB + (-p.hide + (p.height + p.hide) * g);
    const float d = Y - yB;
    // The sides: each from the drop's to the final one.
    const float L = dropL_ + (finalL_ - dropL_) * s, R = std::max(L + 1.0f, dropR_ + (finalR_ - dropR_) * s);
    f.box = {L, yB, R - L, std::max(0.0f, d)};
    // The neck.
    float fWant;
    {
        const float out = std::pow(std::clamp(std::min(g, sc + 0.25f), 0.0f, 1.0f), p.neckCurve);
        const float travelled = std::max(0.0f, Y - (yB - p.hide));
        fWant = std::max(0.0f, std::min(p.neckK + (p.fillet - p.neckK) * out, p.hide + travelled * p.neckGrowth));
    }
    f.hasBox = d > 0.01f;
    if (!f.hasBox) return f;

    // The body's corners. Far: a drop's half width, eased to the popout's radius. Bar side: as much
    // as the fillet there, or as far as it runs past the bar's end, up to the popout's radius.
    // Flush: the outer side carries the bar's end on (its top at the bar's lower corner), its far
    // corner the bar's radius while within one radius of the bar, easing to the popout's over the
    // next two.
    const float dw = std::min(p.dropWidth, finalR_ - finalL_);
    const float farR = std::max(0.0f, dw * 0.5f + (p.radius - dw * 0.5f) * sc);
    float outerR;
    {
        const float e = std::clamp((d - Rb) / std::max(2.0f * Rb, 1.0f), 0.0f, 1.0f);
        outerR = Rb + (p.radius - Rb) * e * e * (3 - 2 * e);
    }
    const bool flush[2] = {flushL_ && Rb > 0, flushR_ && Rb > 0};
    float over[2] = {0, 0};
    if (Rb > 0) over[0] = std::max(0.0f, bar_.x - L), over[1] = std::max(0.0f, R - bar_.r());
    float top[2], ty[2], bot[2];
    for (int i = 0; i < 2; ++i) {
        top[i] = flush[i] ? 0.0f : std::min(p.radius, std::max(fWant, over[i]));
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
    f.corners[0] = top[0], f.corners[1] = top[1], f.corners[2] = bot[1], f.corners[3] = bot[0];
    // Each side's body (its own top; the other side's column fitted to that height). They share the
    // far edge and its corners.
    RRect body[2];
    for (int i = 0; i < 2; ++i) {
        RRect &q = body[i];
        q.l = L, q.r = R, q.t = ty[i], q.b = Y;
        q.rad[0] = top[0], q.rad[1] = top[1], q.rad[2] = bot[1], q.rad[3] = bot[0];
        const int o = 1 - i;
        const float h = Y - q.t;
        float &ot = q.rad[o == 0 ? 0 : 1], &ob = q.rad[o == 0 ? 3 : 2];
        if (ot + ob > h) { const float k = h / (ot + ob); ot *= k, ob *= k; }
    }
    const RRect barRR{bar_.x, bar_.y, bar_.r(), yB, {Rb, Rb, Rb, Rb}};

    for (int i = 0; i < 2; ++i) {
        Fillet &fl = f.fillet[i];
        if (flush[i]) {
            fl.f = 0;
            fl.ta = fl.tb = {i == 0 ? bar_.x : bar_.r(), yB - Rb};
            continue;
        }
        fl = solveFillet(barRR, body[i], i == 0 ? -1 : 1, fWant);
    }

    // The bar from the low fillet over its far side to the high one, that fillet, the body from
    // there round its far edge to the low fillet, that fillet.
    const std::vector<Piece> cb = contour(barRR), cR = contour(body[1]), cL = contour(body[0]);
    walk(cb, cutAt(cb, f.fillet[0].ta), cutAt(cb, f.fillet[1].ta), f.outline);
    const size_t barEnd = f.outline.size();
    connector(f.fillet[1], true, f.outline);
    const V2 mid{(L + bot[0] + R - bot[1]) * 0.5f, Y};
    walk(cR, cutAt(cR, f.fillet[1].tb), cutAt(cR, mid), f.outline);
    walk(cL, cutAt(cL, mid), cutAt(cL, f.fillet[0].tb), f.outline);
    connector(f.fillet[0], false, f.outline);
    Rect bd{L, yB, R - L, d};
    for (size_t i = barEnd; i < f.outline.size(); ++i) bd = bd.unite(boundsOf(f.outline[i]));
    for (const Fillet &fl : f.fillet) bd = bd.unite(Rect{fl.ta.x, fl.ta.y, 1e-3f, 1e-3f});
    f.bound = bd;
    return f;
}

// The circle of radius f touching the bar and the body on one side (-1 low u, +1 high u): where the
// two grown by f cross (the crossing furthest to that side). It must touch the bar below its far
// corners (else it would climb an island's end): the widest f up to `want` that does.
Fillet Bubble::solveFillet(const RRect &bar, const RRect &body, int side, float want) const {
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
        // No room at all: a corner, no fillet.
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

// ---- the screen ---------------------------------------------------------------------------------

V2 Edge::toScreen(V2 m) const {
    switch (side) {
    case Side::Down: return {m.x, line + m.y};
    case Side::Up: return {m.x, line - m.y};
    case Side::Right: return {line + m.y, m.x};
    case Side::Left: return {line - m.y, m.x};
    }
    return m;
}

Rect Edge::toScreen(const Rect &m) const {
    switch (side) {
    case Side::Down: return {m.x, line + m.y, m.w, m.h};
    case Side::Up: return {m.x, line - m.b(), m.w, m.h};
    case Side::Right: return {line + m.y, m.x, m.h, m.w};
    case Side::Left: return {line - m.b(), m.x, m.h, m.w};
    }
    return m;
}

Rect Edge::toModel(const Rect &s) const {
    switch (side) {
    case Side::Down: return {s.x, s.y - line, s.w, s.h};
    case Side::Up: return {s.x, line - s.b(), s.w, s.h};
    case Side::Right: return {s.y, s.x - line, s.h, s.w};
    case Side::Left: return {s.y, line - s.r(), s.h, s.w};
    }
    return s;
}

void Edge::cornersToScreen(const float m[4], float out[4]) const {
    // m: bar side low u, bar side high u, far high u, far low u.
    int k[4] = {0, 1, 2, 3};  // tl tr br bl from m
    switch (side) {
    case Side::Down: break;
    case Side::Up: k[0] = 3, k[1] = 2, k[2] = 1, k[3] = 0; break;
    case Side::Right: k[0] = 0, k[1] = 3, k[2] = 2, k[3] = 1; break;
    case Side::Left: k[0] = 3, k[1] = 0, k[2] = 1, k[3] = 2; break;
    }
    for (int i = 0; i < 4; ++i) out[i] = m[k[i]];
}

std::vector<Piece> Edge::toScreen(const std::vector<Piece> &m) const {
    // An arc's angles under each map: c + r (cos t, sin t) lands at c' + r (cos t', sin t').
    auto angle = [&](float t) {
        switch (side) {
        case Side::Down: return t;
        case Side::Up: return -t;
        case Side::Right: return 0.5f * kPi - t;
        case Side::Left: return 0.5f * kPi + t;
        }
        return t;
    };
    const bool mirror = side == Side::Up || side == Side::Right;
    std::vector<Piece> out;
    out.reserve(m.size());
    for (const Piece &p : m) {
        Piece q = p;
        q.a = toScreen(p.a), q.b = toScreen(p.b);
        if (p.arc) q.c = toScreen(p.c), q.t0 = angle(p.t0), q.t1 = angle(p.t1);
        if (mirror) std::swap(q.a, q.b), std::swap(q.t0, q.t1);
        out.push_back(q);
    }
    if (mirror) std::reverse(out.begin(), out.end());
    return out;
}

uint32_t pieces(const std::vector<Piece> &screen, V2 origin, float k, ms_outline_piece *out, uint32_t max) {
    const float ik = k > 0 ? 1.0f / k : 1.0f;
    auto at = [&](V2 v) { return V2{(v.x - origin.x) * ik, (v.y - origin.y) * ik}; };
    uint32_t n = 0;
    bool full = false;
    auto emit = [&](const Piece &p) {
        if (p.length() < 1e-4f) return;
        if (n >= max) {
            full = true;
            return;
        }
        ms_outline_piece q{};
        const V2 a = at(p.a), b = at(p.b);
        q.ax = a.x, q.ay = a.y, q.bx = b.x, q.by = b.y;
        if (p.arc) {
            const V2 c = at(p.c);
            q.cx = c.x, q.cy = c.y, q.r = p.r * ik;
            // The half of its circle; doubled for a concave arc (a fillet: run with falling angles
            // on the clockwise outline, the shape outside its circle).
            q.side = (std::cos(0.5f * (p.t0 + p.t1)) < 0 ? -1.0f : 1.0f) * (p.t1 < p.t0 ? 2.0f : 1.0f);
        }
        out[n++] = q;
    };
    for (const Piece &p : screen) {
        if (!p.arc) {
            emit(p);
            continue;
        }
        // Split where sin = +-1 (pi/2 + k pi) strictly inside the sweep: one way in y each.
        const float lo = std::min(p.t0, p.t1), hi = std::max(p.t0, p.t1);
        float cuts[8];
        int c = 0;
        for (float j = std::ceil((lo - 0.5f * kPi) / kPi); 0.5f * kPi + j * kPi < hi && c < 8; j += 1) {
            const float t = 0.5f * kPi + j * kPi;
            if (t > lo + 1e-5f && t < hi - 1e-5f) cuts[c++] = t;
        }
        if (p.t1 < p.t0) std::reverse(cuts, cuts + c);
        float from = p.t0;
        for (int i = 0; i < c; ++i) {
            Piece s = p.sub(from, cuts[i]);
            if (i == 0) s.a = p.a;
            emit(s);
            from = cuts[i];
        }
        Piece s = p.sub(from, p.t1);
        if (c == 0) s.a = p.a;
        s.b = p.b;
        emit(s);
    }
    if (full || n == 0) return 0;
    // One point per join, bit for bit: each piece starts where the one before ends (an arc's end
    // from cos/sin is a hair off a segment's; on that pixel row a ray would cross both, or neither).
    for (uint32_t i = 0; i < n; ++i) {
        const ms_outline_piece &prev = out[(i + n - 1) % n];
        out[i].ax = prev.bx, out[i].ay = prev.by;
    }
    return n;
}

// ---- several loops ------------------------------------------------------------------------------

uint32_t pieces(const std::vector<std::vector<Piece>> &loops, V2 origin, float k, ms_outline_piece *out, uint32_t max) {
    uint32_t n = 0;
    for (const auto &l : loops) {
        if (l.empty()) continue;
        const uint32_t m = pieces(l, origin, k, out + n, max - n);
        if (m == 0) return 0;
        n += m;
    }
    return n;
}

std::vector<std::vector<Piece>> loopsToScreen(const Edge &e, const Field &f) {
    std::vector<std::vector<Piece>> out;
    for (size_t k = 0; k <= f.loops.size(); ++k) {
        const int from = k ? f.loops[k - 1] : 0, to = k < f.loops.size() ? f.loops[k] : int(f.outline.size());
        if (to <= from) continue;
        out.push_back(e.toScreen(std::vector<Piece>(f.outline.begin() + from, f.outline.begin() + to)));
    }
    return out;
}

// ---- the break-out ------------------------------------------------------------------------------

namespace {

// Two shapes, A above B, joined by fillets.
struct Fuse {
    int state = 0;  // 0 apart, 1 joined, 2 pinched
    Fillet fl[2];
    int aPieces = 0;  // how many of the outline's pieces are A's own (first)
};

bool onArc(const Piece &a, V2 q) {
    const float lo = std::min(a.t0, a.t1), hi = std::max(a.t0, a.t1), mid = 0.5f * (lo + hi);
    const float t = mid + std::remainder(std::atan2(q.y - a.c.y, q.x - a.c.x) - mid, 2 * kPi);
    return t > lo + 1e-5f && t < hi - 1e-5f;
}

// The neck has pinched when the two fillets' arcs cross (their circles overlap long before, while
// the drop is still coming out: the arcs are short then and stay apart).
bool arcsCross(const Fillet &l, const Fillet &r) {
    const V2 d = r.c - l.c;
    const float D = len(d);
    if (D < 1e-5f) return true;
    if (D >= l.f + r.f || D <= std::fabs(l.f - r.f)) return false;
    std::vector<Piece> al, ar;
    connector(l, true, al);
    connector(r, true, ar);
    if (al.empty() || ar.empty() || !al[0].arc || !ar[0].arc) return false;
    const float x = (D * D + l.f * l.f - r.f * r.f) / (2 * D);
    const float h = std::sqrt(std::max(0.0f, l.f * l.f - x * x));
    const V2 u = d * (1 / D), m = l.c + u * x, n{-u.y, u.x};
    for (const V2 q : {m + n * h, m - n * h})
        if (onArc(al[0], q) && onArc(ar[0], q)) return true;
    return false;
}

// The fillet of radius f on one side (-1 low u, +1 high u): where A and B grown by f cross (below
// minY only), the crossing furthest that way.
bool filletAt(const RRect &A, const RRect &B, const std::vector<Piece> &cA, const std::vector<Piece> &cB, int side, float f,
              Fillet &out, float minY) {
    std::vector<V2> pts;
    crossings(Grown(A, f), Grown(B, f), pts);
    pts.erase(std::remove_if(pts.begin(), pts.end(), [&](const V2 &q) { return q.y < minY; }), pts.end());
    if (pts.empty()) return false;
    V2 c = pts[0];
    for (const V2 &q : pts)
        if (side * q.x > side * c.x) c = q;
    const Cut ka = cutAt(cA, c), kb = cutAt(cB, c);
    out.c = c, out.f = f;
    out.ta = cA[ka.i].point(ka.u);
    out.tb = cB[kb.i].point(kb.u);
    return true;
}

// A and B joined by fillets of radius `want`, each touching A no higher than aMinY (the widest up
// to `want` that does). `pinch`: two shapes of their own (they pinch apart); a tip never does. The
// outline (A over the top, the high-u fillet, B round the far side, the low-u fillet) onto `out`.
Fuse fuse(const RRect &A, const RRect &B, float want, float aMinY, bool pinch, std::vector<Piece> *out) {
    Fuse r;
    const std::vector<Piece> cA = contour(A), cB = contour(B);
    // (A bar's fillets hang under its middle, never over its top.)
    const float minY = pinch ? 0.5f * (A.t + A.b) : -1e9f;
    for (int i = 0; i < 2; ++i) {
        const int side = i ? 1 : -1;
        Fillet &fl = r.fl[i];
        const float f = std::max(want, 0.05f);
        if (!filletAt(A, B, cA, cB, side, f, fl, minY)) return r;
        if (fl.ta.y < aMinY) {
            float lo = 0.05f, hi = f;
            Fillet best;
            bool any = false;
            for (int it = 0; it < 18; ++it) {
                const float m = 0.5f * (lo + hi);
                Fillet t;
                if (filletAt(A, B, cA, cB, side, m, t, minY) && t.ta.y >= aMinY) lo = m, best = t, any = true;
                else hi = m;
            }
            if (!any) return r;
            fl = best;
        }
    }
    if (pinch && arcsCross(r.fl[0], r.fl[1])) {
        r.state = 2;
        return r;
    }
    r.state = 1;
    if (!out) return r;
    const size_t at = out->size();
    walk(cA, cutAt(cA, r.fl[0].ta), cutAt(cA, r.fl[1].ta), *out);
    r.aPieces = int(out->size() - at);
    connector(r.fl[1], true, *out);
    walk(cB, cutAt(cB, r.fl[1].tb), cutAt(cB, r.fl[0].tb), *out);
    connector(r.fl[0], false, *out);
    return r;
}

RRect rrectOf(const Rect &q, float rad) {
    rad = std::clamp(rad, 0.0f, 0.5f * std::min(q.w, q.h));
    return {q.x, q.y, q.r(), q.b(), {rad, rad, rad, rad}};
}
RRect tipAt(V2 c, float r) { return {c.x - r, c.y - r, c.x + r, c.y + r, {r, r, r, r}}; }

}  // namespace

void Breakout::setBar(Rect bar, float radius, Rect real) {
    bar_ = bar;
    real_ = real.w > 0 && real.h > 0 ? real : bar;
    barRadius_ = radius;
}

void Breakout::configure(Rect card, float axis) {
    card_ = card;
    const float lo = real_.x + barRadius_ + rd() + p.neck, hi = real_.r() - barRadius_ - rd() - p.neck;
    axis_ = std::clamp(axis, lo, std::max(lo, hi));
    if (phase_ == Phase::Hidden) x_ = {axis_, 0, axis_}, y_ = {hiddenY(), 0, hiddenY()};
    if (phase_ == Phase::Landed) {
        const float cx = card_.x + card_.w * 0.5f, cy = card_.y + card_.h * 0.5f;
        x_ = {cx, 0, cx}, y_ = {cy, 0, cy};
    } else if (phase_ == Phase::Flying) {
        aim(card_.x + card_.w * 0.5f, card_.y + card_.h * 0.5f);
    }
}

void Breakout::reaim(float axis) {
    const float lo = real_.x + barRadius_ + rd() + p.neck, hi = real_.r() - barRadius_ - rd() - p.neck;
    axis_ = std::clamp(axis, lo, std::max(lo, hi));
    if (phase_ == Phase::Returning && inU_ < 0) x_.target = axis_;
    else if (phase_ == Phase::Joining) x_.target = axis_;
}

// The drop fits in the bar's thickness, hidden inside it at the start.
float Breakout::rd() const { return std::max(2.0f, std::min(p.drop * 0.5f, real_.h * 0.5f - 1)); }
float Breakout::hide() const { return std::clamp(p.hide, 0.0f, std::max(0.0f, real_.h - 2 * rd() - 1)); }
float Breakout::hiddenY() const { return bar_.b() - hide() - rd(); }
// The drop's centre where the neck pinches (the fillet circles meet on the axis when each is `neck`
// off it).
float Breakout::pinchY() const { return bar_.b() + p.neck + std::sqrt(rd() * rd() + 2 * rd() * p.neck); }
float Breakout::halfH() const { return std::max(1.0f, rd() + (card_.h * 0.5f - rd()) * std::max(size_.x, 0.0f)); }
// Flying out, the body grows (height first, faster than it travels) away from the bar: its centre
// is held far enough out that its near edge stays `clear` off the bar (no more than the card at
// rest is), so it never swells back into it. Continuous at the pinch (the drop is further out).
float Breakout::halfW() const { return std::max(1.0f, rd() + (card_.w * 0.5f - rd()) * std::max(wide_.x, 0.0f)); }
// Within [lo, hi] as far as a body `half` across fits there.
static float within(float c, float half, float lo, float hi) {
    return hi - lo >= 2 * half ? std::clamp(c, lo + half, hi - half) : c;
}
float Breakout::centreY() const {
    if (phase_ != Phase::Flying) return y_.x;
    const float clear = std::min(p.clear, std::max(0.0f, card_.y - bar_.b()));
    float y = y_.x;
    if (!screen_.empty()) {
        const Rect in = screen_.unite(card_);
        y = within(y, halfH(), in.y, in.b());
    }
    return std::max(y, bar_.b() + clear + halfH());
}
float Breakout::centreX() const {
    if (phase_ != Phase::Flying || screen_.empty()) return x_.x;
    const Rect in = screen_.unite(card_);
    return within(x_.x, halfW(), in.x, in.r());
}
float Breakout::aMinY() const { return bar_.y + barRadius_ - 1e-3f; }

void Breakout::toCard() {
    phase_ = Phase::Flying;
    aim(card_.x + card_.w * 0.5f, card_.y + card_.h * 0.5f);
    size_.target = wide_.target = 1;
    stub_.target = tail_.target = 0;
}

void Breakout::open(bool on) {
    opening_ = on;
    if (on) {
        inU_ = -1;
        if (phase_ == Phase::Hidden || phase_ == Phase::Joining) {
            phase_ = Phase::Pulling;
            coalescing_ = false;
            aim(axis_, pinchY() + p.pullPast);
            size_.target = wide_.target = 0;
        } else if (phase_ == Phase::Returning) {
            toCard();
        }
        return;
    }
    if (phase_ == Phase::Pulling) {
        phase_ = Phase::Joining;
        coalescing_ = false;
        aim(axis_, hiddenY());
    } else if (phase_ == Phase::Flying || phase_ == Phase::Landed) {
        // Back as a drop: it rounds and shrinks on the way, nothing reaching out of it or the bar.
        if (p.straightIn > 0) {
            inX0_ = centreX(), inY0_ = centreY(), inGap0_ = centreY() - halfH() - bar_.b();
            inS0_ = size_.x, inW0_ = wide_.x, inU_ = 0, inAxis_ = axis_;
            x_ = {inX0_, 0, inX0_}, y_ = {centreY(), 0, centreY()};
        }
        phase_ = Phase::Returning;
        size_.target = wide_.target = 0;
        stub_.target = tail_.target = 0;
        x_.target = axis_;
    }
}

void Breakout::hold(bool landed) {
    inU_ = -1;
    stub_ = tail_ = bridge_ = {0, 0, 0};
    coalescing_ = false;
    pinch_ = {axis_, bar_.b() + p.neck};
    tailLen_ = std::max(0.0f, pinchY() - rd() + p.tip + 2 - pinch_.y);
    if (landed) {
        phase_ = Phase::Landed, opening_ = true;
        const float cx = card_.x + card_.w * 0.5f, cy = card_.y + card_.h * 0.5f;
        x_ = {cx, 0, cx}, y_ = {cy, 0, cy}, size_ = wide_ = {1, 0, 1};
    } else {
        phase_ = Phase::Hidden, opening_ = false;
        x_ = {axis_, 0, axis_}, y_ = {hiddenY(), 0, hiddenY()}, size_ = wide_ = {0, 0, 0};
    }
}

// In steps of no more than 4 ms: the pinch (and the join) lie within a few px of travel.
void Breakout::step(float dt) {
    while (dt > 0) {
        const float h = std::min(dt, 0.004f);
        stepOnce(h);
        dt -= h;
    }
}

// Straight in: one path, not two eases (each axis its own, the drop would cut across to the
// button at a slant). Along the bar it swings round in front of the button while it shrinks into a
// drop (by 60 % of the way); across, its centre comes in timed to slow to the bar, so the last
// stretch is the drop alone coming straight at it, gently, aimed a little into it (it touches
// still moving). While big its near edge keeps off the bar (a window already against it shrinks
// away from it first).
void Breakout::straightStep(float dt) {
    inU_ = std::min(1.0f, inU_ + dt / p.straightIn);
    const float u = inU_;
    const float g = std::clamp(u / 0.6f, 0.0f, 1.0f), along = g * g * (3 - 2 * g), shrink = 1 - along;
    size_ = {inS0_ * shrink, 0, inS0_ * shrink}, wide_ = {inW0_ * shrink, 0, inW0_ * shrink};
    // 1 - (1-u)^3 (1+3u): at rest at the start, fastest a third of the way, a long slow end.
    const float q = 1 - (1 - u) * (1 - u) * (1 - u) * (1 + 3 * u);
    const float end = bar_.b() + 0.5f * rd();  // a drop's centre half a drop into the bar
    inAxis_ += (axis_ - inAxis_) * std::min(1.0f, dt * 12);  // (a reaim eased over)
    const float x = inX0_ + (inAxis_ - inX0_) * along;
    const float y = std::max(inY0_ + (end - inY0_) * q, bar_.b() + std::min(p.clear, std::max(inGap0_, 0.0f)) * shrink + halfH());
    x_ = {x, 0, x}, y_ = {y, 0, y};
}

float Breakout::drained() const {
    if (phase_ == Phase::Hidden) return 1;
    if (phase_ != Phase::Joining || !coalescing_) return -1;
    const float span = touch_.y - hiddenY();
    return span > 1e-3f ? std::clamp((touch_.y - y_.x) / span, 0.0f, 1.0f) : 1.0f;
}

void Breakout::stepOnce(float dt) {
    if (phase_ == Phase::Hidden || phase_ == Phase::Landed) return;
    const bool back = phase_ == Phase::Returning || phase_ == Phase::Joining;
    const bool straight = phase_ == Phase::Returning && inU_ >= 0;
    if (straight) straightStep(dt);
    if (phase_ == Phase::Returning && !straight) {
        // The body's top aims half a drop into the bar, held out while it is still big: it touches
        // as a drop, still moving (aimed at the edge it would brake to a stop beside it first).
        const float s = std::max(size_.x, 0.0f);
        y_.target = bar_.b() - rd() + p.hover * s * s + halfH();
    }
    const SpringTune mv = phase_ == Phase::Pulling ? p.pull
                        : phase_ == Phase::Flying  ? p.fly
                        : phase_ == Phase::Returning ? p.flyBack
                        : coalescing_ ? p.drain : p.draw;
    if (!straight) {
        x_.step(dt, mv.stiffness, mv.damping);
        y_.step(dt, mv.stiffness, mv.damping);
    }
    // (Settled within 0.01 px: near rest a float step is too small to land the spring's own 2e-4
    // at a few hundred px.)
    for (Spring *sp : {&x_, &y_})
        if (std::fabs(sp->x - sp->target) < 0.01f && std::fabs(sp->v) < 0.5f) sp->x = sp->target, sp->v = 0;
    const SpringTune sz = back ? p.shrink : p.grow, sw = back ? p.shrink : p.widen;
    if (!straight) {
        size_.step(dt, sz.stiffness, sz.damping);
        wide_.step(dt, sw.stiffness, sw.damping);
    }
    const SpringTune tp = p.snap;  // (the stub and the tail only ever recoil)
    stub_.step(dt, tp.stiffness, tp.damping);
    tail_.step(dt, tp.stiffness, tp.damping);
    bridge_.step(dt, p.coalesce.stiffness, p.coalesce.damping);

    switch (phase_) {
    case Phase::Pulling: {
        const RRect bar{bar_.x, bar_.y, bar_.r(), bar_.b(), {barRadius_, barRadius_, barRadius_, barRadius_}};
        float rad = 0;
        const Rect bd = body(rad);
        const Fuse fz = fuse(bar, rrectOf(bd, rad), filletNow(), aMinY(), true, nullptr);
        if (fz.state == 2 || (fz.state == 0 && y_.x > bar_.b())) {
            // Pinched: where the fillet circles meet the stub and the tail start from; the drop
            // flies on (its speed kept) to the card.
            pinch_ = fz.state == 2 ? (fz.fl[0].c + fz.fl[1].c) * 0.5f : V2{axis_, bar_.b() + p.neck};
            tailLen_ = len(pinch_ - tailRoot());
            stub_ = {1, 0, 0};
            tail_ = {1, 0, 0};
            toCard();
        }
        break;
    }
    case Phase::Flying:
        if (x_.atRest() && y_.atRest() && size_.atRest() && wide_.atRest() && stub_.atRest() && tail_.atRest()) phase_ = Phase::Landed;
        break;
    case Phase::Returning: {
        // Touching: a bridge from nothing at the contact, widening fast; the drop drains up into
        // the bar along it.
        float rad = 0;
        if (body(rad).y <= bar_.b() + 0.25f) {
            inU_ = -1;
            touch_ = {centreX(), centreY()}, touchHalf_ = std::min(halfW(), halfH());
            phase_ = Phase::Joining;
            coalescing_ = true;
            bridge_ = {0, 0, 1};
            aim(axis_, hiddenY());
            stub_ = tail_ = {0, 0, 0};
        }
        break;
    }
    case Phase::Joining:
        if (x_.atRest() && y_.atRest() && size_.atRest() && wide_.atRest() && (!coalescing_ || bridge_.atRest())) phase_ = Phase::Hidden, coalescing_ = false;
        break;
    default: break;
    }
}

float Breakout::filletNow() const {
    if (coalescing_) return std::max(0.5f, std::max(bridge_.x, 0.0f) * p.bridge);
    const float travel = std::max(0.0f, y_.x - hiddenY());
    const float s = std::clamp(travel / std::max(1.0f, pinchY() - hiddenY()), 0.0f, 1.0f);
    const float f = p.neck + (p.neckWide - p.neck) * (1 - s) * (1 - s);
    return std::max(0.5f, std::min(f, hide() + travel * p.growth));
}

Rect Breakout::body(float &radius) const {
    // (Past 1 while it squishes: the body overshoots the card's size about its centre.)
    const float s = std::max(size_.x, 0.0f), w = std::max(wide_.x, 0.0f);
    const float hw = halfW(), hh = halfH();
    radius = std::min(rd() + (p.radius - rd()) * std::min(std::min(s, w), 1.0f), std::min(hw, hh));
    return {centreX() - hw, centreY() - hh, 2 * hw, 2 * hh};
}

int Breakout::joinedNow() const {
    const RRect bar{bar_.x, bar_.y, bar_.r(), bar_.b(), {barRadius_, barRadius_, barRadius_, barRadius_}};
    float rad = 0;
    const Rect b = body(rad);
    return fuse(bar, rrectOf(b, rad), filletNow(), aMinY(), true, nullptr).state;
}

V2 Breakout::stubTip() const {
    const V2 in{pinch_.x, bar_.b() - p.tip - 2};
    return in + (pinch_ - in) * std::max(stub_.x, 0.0f);
}
V2 Breakout::tailRoot() const { return {centreX(), centreY() - halfH() + p.tip + 2}; }
V2 Breakout::tailTip() const {
    const V2 a = tailRoot(), d = pinch_ - a;
    const float l = len(d);
    if (l < 1e-4f) return a;
    return a + d * (std::min(std::max(tail_.x, 0.0f) * tailLen_, l) / l);
}

V2 Breakout::contentShift() const {
    if (phase_ != Phase::Returning && phase_ != Phase::Joining) return {};
    return {x_.x - (card_.x + card_.w * 0.5f), y_.x - (card_.y + card_.h * 0.5f)};
}
V2 Breakout::rideShift() const {
    if (phase_ == Phase::Hidden || phase_ == Phase::Landed) return {};
    return {centreX() - (card_.x + card_.w * 0.5f), centreY() - (card_.y + card_.h * 0.5f)};
}
float Breakout::contentAlpha() const {
    if (phase_ != Phase::Returning && phase_ != Phase::Joining) return 1;
    const float t = std::clamp((size_.x - 0.35f) / 0.5f, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

Field Breakout::field() const {
    Field f;
    const RRect bar{bar_.x, bar_.y, bar_.r(), bar_.b(), {barRadius_, barRadius_, barRadius_, barRadius_}};
    float rad = 0;
    const Rect bd = body(rad);  // (first: it sets rad)
    const RRect b = rrectOf(bd, rad);
    f.box = {b.l, b.t, b.r - b.l, b.b - b.t};
    for (float &c : f.corners) c = b.rad[0];
    if (phase_ == Phase::Hidden || b.b <= bar_.b() + 0.01f) return f;
    f.hasBox = true;
    auto boundAfter = [&](size_t from, Rect with, const Fuse &fz) {
        Rect bd = with;
        for (size_t i = from; i < f.outline.size(); ++i) bd = bd.unite(boundsOf(f.outline[i]));
        for (const Fillet &fl : fz.fl) bd = bd.unite(Rect{fl.ta.x, fl.ta.y, 1e-3f, 1e-3f});
        return bd;
    };
    if (phase_ == Phase::Pulling || phase_ == Phase::Joining) {
        const Fuse fz = fuse(bar, b, filletNow(), aMinY(), true, &f.outline);
        if (fz.state == 1) {
            f.fillet[0] = fz.fl[0], f.fillet[1] = fz.fl[1];
            f.bound = boundAfter(size_t(fz.aPieces), f.box, fz);
            // The neck: its two fillets, from the bar to where they touch the drop.
            Rect j;
            for (const Fillet &fl : fz.fl) {
                const float l = std::min(fl.ta.x, fl.tb.x) - fl.f, r = std::max(fl.ta.x, fl.tb.x) + fl.f;
                j = j.unite(Rect{l, std::min(fl.ta.y, fl.tb.y), r - l, std::max(0.01f, std::fabs(fl.tb.y - fl.ta.y))});
            }
            f.join = j;
            return f;
        }
        f.outline.clear();  // (pinched this very step: drawn apart below)
    }
    // Apart: the bar with its stub, then the card with its tail, each a loop of its own.
    Fuse fs;
    if (stub_.x > 0.001f) fs = fuse(bar, tipAt(stubTip(), p.tip), p.neck, aMinY(), false, &f.outline);
    if (fs.state == 1) {
        f.fillet[0] = fs.fl[0], f.fillet[1] = fs.fl[1];
        f.bound = boundAfter(size_t(fs.aPieces), {}, fs);
    } else {
        f.outline = contour(bar);
    }
    f.loops.push_back(int(f.outline.size()));
    const size_t at = f.outline.size();
    Fuse ft;
    if (tail_.x > 0.001f) ft = fuse(tipAt(tailTip(), p.tip), b, p.neck, -1e9f, false, &f.outline);
    if (ft.state != 1) {
        const std::vector<Piece> cb = contour(b);
        f.outline.insert(f.outline.end(), cb.begin(), cb.end());
    }
    Rect b2, tail;
    for (size_t i = at; i < f.outline.size(); ++i) {
        const Rect q = boundsOf(f.outline[i]);
        b2 = b2.unite(q);
        // The tail: what reaches past the body's near edge.
        if (q.y < f.box.y - 0.01f) tail = tail.unite(Rect{q.x, q.y, q.w, std::max(0.01f, std::min(q.b(), f.box.y) - q.y)});
    }
    f.bound2 = b2;
    f.join = f.bound.unite(tail);
    return f;
}

}  // namespace stillwater::ui::emerge
