// The break-out: a window (the scratchpad, the clipboard) that leaves the bar as a drop, the neck
// stretching until it pinches off, the drop then flying to the window's place and growing into
// it; closing, the window shrinks back into a drop that flies to the bar, the bar and the drop
// reach for each other, they join and the drop is drawn back in. Plain C++ like fusion_model.hpp
// (it moves into the plugin as is).
//
// The same declared outline as the popout's (fusion_model.hpp): rounded rects joined by
// rolling-ball fillets, solved exactly. Nothing new is needed for the neck itself: the fillets of
// a bar and a drop that has moved off it still touch both while the gap is under twice their
// radius, and that is the neck. It pinches where the two fillet circles meet: from there they
// would overlap and the outline would cross itself. At that moment the shape is the bar with two
// arcs meeting at a point below it, and the drop with two arcs meeting at the same point above
// it. Each part is then drawn as its own fused shape: the bar with a stub (the bar fused with a
// tip, a tiny circle, at that point) and the drop with a tail (a tip fused to the drop). The two
// tips then spring back into their shapes. Closing runs it backwards: the stub and the tail reach
// out to that point as the drop comes back, and the outline joins up there (the fillet circles
// part again) without a jump.
//
// Everything works in the canonical frame (the bar on top, the window below it, as emerge::Edge
// maps it for the other sides). Every length is in px at the output's scale.
#pragma once

#include "fusion_model.hpp"

namespace fusionlab {

// Two shapes, A above B, joined by fillets of radius f.
struct Fuse {
    enum State { Apart, Joined, Pinched } state = Apart;
    Fillet fl[2];
    int aPieces = 0;  // how many of the outline's pieces are A's own (first)
};

// A fillet's arc, the short way round its circle, from A to B (or back).
inline void filletArc(const Fillet &fl, bool aToB, std::vector<Piece> &out) {
    const V2 a = aToB ? fl.ta : fl.tb, b = aToB ? fl.tb : fl.ta;
    Piece p;
    if (fl.f > 0) {
        const float ta = std::atan2(a.y - fl.c.y, a.x - fl.c.x), tb = std::atan2(b.y - fl.c.y, b.x - fl.c.x);
        p = Piece::arcOf(fl.c, fl.f, ta, ta + std::remainder(tb - ta, 2 * kPi));
        p.a = a, p.b = b;
    } else {
        p = Piece::seg(a, b);
    }
    if (p.length() > 1e-4f) out.push_back(p);
}

// Whether q (on the arc's circle) lies within the arc's sweep.
inline bool onArc(const Piece &a, V2 q) {
    const float lo = std::min(a.t0, a.t1), hi = std::max(a.t0, a.t1), mid = 0.5f * (lo + hi);
    const float t = mid + std::remainder(std::atan2(q.y - a.c.y, q.x - a.c.x) - mid, 2 * kPi);
    return t > lo + 1e-5f && t < hi - 1e-5f;
}
// The neck has pinched when the two fillets' arcs (A to B on each side) cross: past that the
// outline would cross itself. (Their circles may overlap long before, while the drop is still
// coming out of the bar: the arcs are short then and stay apart.)
inline bool arcsCross(const Fillet &l, const Fillet &r) {
    const V2 d = r.c - l.c;
    const float D = len(d);
    if (D < 1e-5f) return true;
    if (D >= l.f + r.f || D <= std::fabs(l.f - r.f)) return false;
    std::vector<Piece> al, ar;
    filletArc(l, true, al);
    filletArc(r, true, ar);
    if (al.empty() || ar.empty() || !al[0].arc || !ar[0].arc) return false;
    const float x = (D * D + l.f * l.f - r.f * r.f) / (2 * D);
    const float h = std::sqrt(std::max(0.0f, l.f * l.f - x * x));
    const V2 u = d * (1 / D), m = l.c + u * x, n{-u.y, u.x};
    for (const V2 q : {m + n * h, m - n * h})
        if (onArc(al[0], q) && onArc(ar[0], q)) return true;
    return false;
}

// The fillet of radius f on one side (-1 left, +1 right): where A and B grown by f cross, the
// crossing furthest that way. False if they don't (further apart than 2f).
inline bool filletAt(const RRect &A, const RRect &B, const std::vector<Piece> &cA, const std::vector<Piece> &cB, int side,
                     float f, Fillet &out, float minY = -1e9f) {
    std::vector<V2> pts;
    crossings(Grown(A, f), Grown(B, f), pts);
    // (Only below minY: a bar's fillets hang under its middle, never over its top.)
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

// A and B joined by fillets of radius `want`, each touching A no higher than aMinY (an island's
// end: the widest f up to `want` that does). `pinch`: two shapes of their own, which pinch apart
// where the fillet circles meet; a tip (a stub, a tail) never does. The outline (one closed loop,
// clockwise: A over the top, the right fillet, B round the bottom, the left fillet) goes onto
// `out` when joined.
inline Fuse fuse(const RRect &A, const RRect &B, float want, float aMinY, bool pinch, std::vector<Piece> *out) {
    Fuse r;
    const std::vector<Piece> cA = contour(A), cB = contour(B);
    const float minY = pinch ? 0.5f * (A.t + A.b) : -1e9f;
    for (int i = 0; i < 2; ++i) {
        const int side = i ? 1 : -1;
        Fillet &fl = r.fl[i];
        float f = std::max(want, 0.05f);
        if (!filletAt(A, B, cA, cB, side, f, fl, minY)) return r;
        if (fl.ta.y < aMinY) {
            // Too wide for where it may touch A: the widest that fits.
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
        r.state = Fuse::Pinched;
        return r;
    }
    r.state = Fuse::Joined;
    if (!out) return r;
    const size_t at = out->size();
    walk(cA, cutAt(cA, r.fl[0].ta), cutAt(cA, r.fl[1].ta), *out);
    r.aPieces = int(out->size() - at);
    filletArc(r.fl[1], true, *out);
    walk(cB, cutAt(cB, r.fl[1].tb), cutAt(cB, r.fl[0].tb), *out);
    filletArc(r.fl[0], false, *out);
    return r;
}

inline RRect rrectOf(const Rect &q, float rad) {
    rad = std::clamp(rad, 0.0f, 0.5f * std::min(q.w, q.h));
    return {q.x, q.y, q.r(), q.b(), {rad, rad, rad, rad}};
}
inline RRect tipAt(V2 c, float r) { return {c.x - r, c.y - r, c.x + r, c.y + r, {r, r, r, r}}; }

struct BreakParams {
    // The window it becomes, and its corners.
    float width = 420, height = 344, radius = 18;
    // The drop it leaves the bar as (its diameter), and how far inside the bar it starts.
    float drop = 46, hide = 14;
    // The neck's fillets: wide as the drop comes out (no more than `growth` px per px it has
    // travelled), narrowing to `neck` by the time it pinches. The pinch point follows from these.
    float neckWide = 40, neck = 16, growth = 1.5f;
    // The tips the stub and the tail end in.
    float tip = 1;
    // How far past the pinch the pull aims (it pinches on the way), and how far short of it the
    // drop coming back aims (it joins on the way).
    float pullPast = 10, meetShort = 4;
    // The window's place below the bar's line (target 0).
    float gap = 48, margin = 16;
    // Opening: the pull (out of the bar to the pinch); then the flight to the window's centre and
    // the growth to its size (lagging); the stub and the tail springing back (a wobble).
    SpringTune pull{230, 0.72f}, fly{150, 0.82f}, grow{110, 0.86f}, snap{420, 0.5f};
    // Closing: the shrink leads, the flight back follows, the stub and tail reach out; joined,
    // the drop drawn back in.
    SpringTune shrink{300, 1.0f}, flyBack{170, 0.9f}, reach{300, 0.9f}, draw{200, 0.95f};
    // What reads the distance past the outline (as the popout's).
    float shadowReach = 26, shadowDrop = 6, lensBand = 18;
};

class Breakout {
public:
    enum class Phase { Hidden, Pulling, Flying, Landed, Returning, Joining };
    BreakParams p;

    void setBar(Rect bar, float barRadius) {
        bar_ = bar;
        barRadius_ = barRadius;
    }
    // Where it breaks out (the button's x) and where the window goes: 0 below the button, 1 the
    // screen's middle, 2 the right under the bar.
    void place(float x, float screenW, float screenH, int target) {
        const float rd = this->rd(), yB = bar_.b();
        float lo = bar_.x + barRadius_ + rd + p.neck, hi = bar_.r() - barRadius_ - rd - p.neck;
        if (barRadius_ <= 0) lo = std::max(lo, rd + p.margin), hi = std::min(hi, screenW - rd - p.margin);
        axis_ = std::clamp(x, lo, std::max(lo, hi));
        float L, T = yB + p.gap;
        switch (target) {
        case 1: L = (screenW - p.width) * 0.5f, T = std::max(T, (screenH - p.height) * 0.5f); break;
        case 2: L = screenW - p.margin - p.width; break;
        default: L = axis_ - p.width * 0.5f; break;
        }
        L = std::clamp(L, p.margin, std::max(p.margin, screenW - p.margin - p.width));
        window_ = {std::round(L), std::round(T), std::round(p.width), std::round(p.height)};
        target_ = target;
        if (phase_ == Phase::Hidden) x_ = {axis_, 0, axis_}, y_ = {hiddenY(), 0, hiddenY()};
    }
    Rect window() const { return window_; }
    float axis() const { return axis_; }
    int target() const { return target_; }
    Phase phase() const { return phase_; }
    static const char *phaseName(Phase ph) {
        static const char *n[] = {"hidden", "pulling", "flying", "landed", "returning", "joining"};
        return n[int(ph)];
    }
    bool isOpen() const { return opening_; }
    bool moving() const {
        return phase_ != Phase::Hidden && phase_ != Phase::Landed;
    }
    float size() const { return std::clamp(size_.x, 0.0f, 1.0f); }
    // The window's picture: opening, uncovered in place where the window will be (never scaled:
    // no jagged text); closing, its last picture held in the body, moving with it, and gone by the
    // time the body is two thirds of the way back to a drop. Its offset from the window's place and
    // its alpha.
    V2 contentShift() const {
        if (phase_ != Phase::Returning && phase_ != Phase::Joining) return {};
        return {x_.x - (window_.x + window_.w * 0.5f), y_.x - (window_.y + window_.h * 0.5f)};
    }
    float contentAlpha() const {
        if (phase_ != Phase::Returning && phase_ != Phase::Joining) return 1;
        const float t = std::clamp((size_.x - 0.35f) / 0.5f, 0.0f, 1.0f);
        return t * t * (3 - 2 * t);
    }

    void open(bool on) {
        opening_ = on;
        if (on) {
            if (phase_ == Phase::Hidden || phase_ == Phase::Joining) {
                phase_ = Phase::Pulling;
                aim(axis_, pullY());
                size_.target = 0;
            } else if (phase_ == Phase::Returning) {
                toWindow();
            }
        } else {
            if (phase_ == Phase::Pulling) {
                phase_ = Phase::Joining;
                aim(axis_, hiddenY());
            } else if (phase_ == Phase::Flying || phase_ == Phase::Landed) {
                phase_ = Phase::Returning;
                aim(axis_, pinchY() - p.meetShort);
                size_.target = 0;
                stub_.target = tail_.target = 1;
            }
        }
    }

    // In steps of no more than 4 ms: the pinch (and the join) lie within a few px of travel, which
    // a frame at full speed could step over.
    void step(float dt) {
        while (dt > 0) {
            const float h = std::min(dt, 0.004f);
            stepOnce(h);
            dt -= h;
        }
    }
    void stepOnce(float dt) {
        if (phase_ == Phase::Hidden || phase_ == Phase::Landed) return;
        const bool back = phase_ == Phase::Returning || phase_ == Phase::Joining;
        const SpringTune mv = phase_ == Phase::Pulling ? p.pull : phase_ == Phase::Flying ? p.fly
                              : phase_ == Phase::Returning ? p.flyBack : p.draw;
        x_.step(dt, mv.stiffness, mv.damping);
        y_.step(dt, mv.stiffness, mv.damping);
        const SpringTune sz = back ? p.shrink : p.grow;
        size_.step(dt, sz.stiffness, sz.damping);
        // (In px: settled within 0.01 px. Float steps near rest are too small to land the
        // spring's own 2e-4 at a few hundred px.)
        for (Spring *sp : {&x_, &y_})
            if (std::fabs(sp->x - sp->target) < 0.01f && std::fabs(sp->v) < 0.5f) sp->x = sp->target, sp->v = 0;
        const SpringTune tp = back ? p.reach : p.snap;
        stub_.step(dt, tp.stiffness, tp.damping);
        tail_.step(dt, tp.stiffness, tp.damping);

        switch (phase_) {
        case Phase::Pulling:
            if (const Fuse fz = fuse(barRR(), body(), filletNow(), aMinY(), true, nullptr);
                fz.state == Fuse::Pinched || (fz.state == Fuse::Apart && y_.x > bar_.b())) {
                // Pinched: the point where the fillet circles meet is where the stub and the tail
                // start from; the drop flies on (its speed kept) to the window.
                pinch_ = fz.state == Fuse::Pinched ? (fz.fl[0].c + fz.fl[1].c) * 0.5f : V2{axis_, bar_.b() + p.neck};
                tailLen_ = len(pinch_ - tailRoot());
                stub_ = {1, 0, 0};
                tail_ = {1, 0, 0};
                toWindow();
            }
            break;
        case Phase::Flying:
            if (x_.atRest() && y_.atRest() && size_.atRest() && stub_.atRest() && tail_.atRest()) phase_ = Phase::Landed;
            break;
        case Phase::Returning:
            // The body's top aims where the drop's would meet the bar: a body still shrinking waits
            // that much further out (never reaching for the bar wider than a drop).
            y_.target = pinchY() - p.meetShort + (halfH() - rd());
            // (Joined only once it is a drop again.)
            if (size_.x < 0.03f && joinedNow() == Fuse::Joined) {
                phase_ = Phase::Joining;
                aim(axis_, hiddenY());
                stub_ = tail_ = {0, 0, 0};
            }
            break;
        case Phase::Joining:
            if (x_.atRest() && y_.atRest() && size_.atRest()) phase_ = Phase::Hidden;
            break;
        default: break;
        }
    }

    // Paused at a time into the open run (0..1 of 1.4 s), or the close run from the window.
    void scrub(float t, bool opening) {
        reset(!opening);
        open(opening);
        for (float ms = 0, end = t * 1400; ms < end; ms += 4) step(0.004f);
    }
    void reset(bool landed) {
        stub_ = tail_ = {0, 0, 0};
        if (landed) {
            phase_ = Phase::Landed, opening_ = true;
            const float cx = window_.x + window_.w * 0.5f, cy = window_.y + window_.h * 0.5f;
            x_ = {cx, 0, cx}, y_ = {cy, 0, cy}, size_ = {1, 0, 1};
            pinch_ = {axis_, bar_.b() + p.neck};
            tailLen_ = std::max(0.0f, pinchY() - rd() + p.tip + 2 - pinch_.y);
        } else {
            phase_ = Phase::Hidden, opening_ = false;
            x_ = {axis_, 0, axis_}, y_ = {hiddenY(), 0, hiddenY()}, size_ = {0, 0, 0};
        }
    }

    Field field() const {
        Field f;
        f.bar = bar_;
        f.barRadius = barRadius_;
        f.content = window_;
        f.deep[0] = f.deep[1] = 1, f.deep[2] = f.deep[3] = 0;  // none
        const RRect bar = barRR(), b = body();
        const Rect bodyR{b.l, b.t, b.r - b.l, b.b - b.t};
        f.box = bodyR;
        if (phase_ == Phase::Hidden || b.b <= bar_.b() + 0.01f) return f;
        f.hasBox = true;
        f.fWant = filletNow();
        const bool joined = phase_ == Phase::Pulling || phase_ == Phase::Joining;
        if (joined) {
            const Fuse fz = fuse(bar, b, f.fWant, aMinY(), true, &f.outline);
            if (fz.state == Fuse::Joined) {
                f.fillet[0] = fz.fl[0], f.fillet[1] = fz.fl[1];
                f.bound = boundAfter(f.outline, fz.aPieces, bodyR, fz);
                finish(f);
                return f;
            }
            f.outline.clear();  // (pinched this very step: drawn apart below)
        }
        // Apart: the bar with its stub, then the drop with its tail, each a loop of its own.
        Fuse fs;
        if (stub_.x > 0.001f) fs = fuse(bar, tipAt(stubTip(), p.tip), p.neck, aMinY(), false, &f.outline);
        if (fs.state == Fuse::Joined) {
            f.fillet[0] = fs.fl[0], f.fillet[1] = fs.fl[1];
            f.bound = boundAfter(f.outline, fs.aPieces, {}, fs);
        } else {
            f.outline = contour(bar);
        }
        f.loops.push_back(int(f.outline.size()));
        Fuse ft;
        const size_t at = f.outline.size();
        if (tail_.x > 0.001f) ft = fuse(tipAt(tailTip(), p.tip), b, p.neck, -1e9f, false, &f.outline);
        if (ft.state != Fuse::Joined) {
            const std::vector<Piece> cb = contour(b);
            f.outline.insert(f.outline.end(), cb.begin(), cb.end());
        }
        Rect b2;
        for (size_t i = at; i < f.outline.size(); ++i) b2 = b2.unite(boundsOf(f.outline[i]));
        f.bound2 = b2;
        // Deep inside the window's body.
        const float m = p.lensBand + 2.0f + b.rad[0];
        f.deep[0] = b.l + m, f.deep[1] = b.t + m, f.deep[2] = b.r - m, f.deep[3] = b.b - m;
        finish(f);
        return f;
    }

    // What the frame redraws: each part's bound out by the shadow and the lens, and moved down by
    // the shadow's drop (up to two rectangles: the bar's part, the broken-away shape).
    void reaches(const Field &f, Rect out[2]) const {
        const Rect parts[2] = {f.bound, f.bound2};
        for (int i = 0; i < 2; ++i) {
            out[i] = {};
            if (!f.hasBox || parts[i].empty()) continue;
            Rect r = parts[i].outset(std::max(p.shadowReach, p.lensBand) + 3.0f);
            Rect sh = r;
            sh.y += p.shadowDrop;
            r = r.unite(sh);
            const float top = f.bar.y - 2.0f;
            if (r.y < top) r.h = r.b() - top, r.y = top;
            out[i] = r;
        }
    }

private:
    // The drop fits in the bar's height (an island is shorter than the drop on a strip), hidden
    // inside it at the start.
    float rd() const { return std::max(2.0f, std::min(p.drop * 0.5f, bar_.h * 0.5f - 1)); }
    float hide() const { return std::clamp(p.hide, 0.0f, std::max(0.0f, bar_.h - 2 * rd() - 1)); }
    float hiddenY() const { return bar_.b() - hide() - rd(); }
    // The drop's centre where the neck pinches (a flat bar's line, fillets of `neck`: the circles
    // meet on the axis when each is `neck` off it), and where the pull aims.
    float pinchY() const { return bar_.b() + p.neck + std::sqrt(rd() * rd() + 2 * rd() * p.neck); }
    float pullY() const { return pinchY() + p.pullPast; }
    float aMinY() const { return bar_.y + barRadius_ - 1e-3f; }
    RRect barRR() const { return {bar_.x, bar_.y, bar_.r(), bar_.b(), {barRadius_, barRadius_, barRadius_, barRadius_}}; }
    void aim(float x, float y) { x_.target = x, y_.target = y; }
    void toWindow() {
        phase_ = Phase::Flying;
        aim(window_.x + window_.w * 0.5f, window_.y + window_.h * 0.5f);
        size_.target = 1;
        stub_.target = tail_.target = 0;
    }
    float halfH() const { return std::max(1.0f, rd() + (window_.h * 0.5f - rd()) * std::max(size_.x, 0.0f)); }
    // The body: the drop grown toward the window's size about its centre.
    RRect body() const {
        const float s = std::max(size_.x, 0.0f);
        const float hw = std::max(1.0f, rd() + (window_.w * 0.5f - rd()) * s);
        const float hh = halfH();
        const float rad = rd() + (p.radius - rd()) * std::min(s, 1.0f);
        return rrectOf({x_.x - hw, y_.x - hh, 2 * hw, 2 * hh}, rad);
    }
    // The neck's fillets: wide coming out, `neck` by the pinch (by how far the drop is from where
    // it starts to the pinch; the same going back, so it joins as it parted).
    float filletNow() const {
        const float travel = std::max(0.0f, y_.x - hiddenY());
        const float s = std::clamp(travel / std::max(1.0f, pinchY() - hiddenY()), 0.0f, 1.0f);
        const float f = p.neck + (p.neckWide - p.neck) * (1 - s) * (1 - s);
        return std::max(0.5f, std::min(f, hide() + travel * p.growth));
    }
    Fuse::State joinedNow() const { return fuse(barRR(), body(), filletNow(), aMinY(), true, nullptr).state; }
    // The stub: from inside the bar out to the pinch point. The tail: from inside the body toward
    // the pinch point, no longer than it was when it pinched.
    V2 stubTip() const {
        const V2 in{pinch_.x, bar_.b() - p.tip - 2};
        return in + (pinch_ - in) * std::max(stub_.x, 0.0f);
    }
    V2 tailRoot() const {
        const RRect b = body();
        return {x_.x, b.t + p.tip + 2};
    }
    V2 tailTip() const {
        const V2 a = tailRoot(), d = pinch_ - a;
        const float l = len(d);
        if (l < 1e-4f) return a;
        return a + d * (std::min(std::max(tail_.x, 0.0f) * tailLen_, l) / l);
    }
    // What the pieces after A's own change from the bar's outline (with B's rect and the contacts).
    static Rect boundAfter(const std::vector<Piece> &o, int aPieces, Rect with, const Fuse &fz) {
        Rect bd = with;
        for (size_t i = aPieces; i < o.size(); ++i) bd = bd.unite(boundsOf(o[i]));
        for (const Fillet &fl : fz.fl) bd = bd.unite(Rect{fl.ta.x, fl.ta.y, 1e-3f, 1e-3f});
        return bd;
    }
    void finish(Field &f) const {
        const float out = std::max(p.shadowReach, p.lensBand) + 2.0f;
        f.near = f.bound.empty() ? f.bound2.outset(out) : f.bound.unite(f.bound2).outset(out);
        if (f.bound.empty() && f.bound2.empty()) f.hasBox = false;
    }

    Rect bar_, window_;
    float barRadius_ = 0, axis_ = 400;
    int target_ = 0;
    Phase phase_ = Phase::Hidden;
    bool opening_ = false;
    Spring x_, y_, size_, stub_, tail_;
    V2 pinch_;
    float tailLen_ = 0;
};

}  // namespace fusionlab
