#pragma once
// A popout emerging from the bar (or island) it hangs from, and fusing back into it: the shape the
// two make together, declared, not blended (tools/fusion-lab, where it was tuned, draws the same
// model). Each frame it works out one closed outline of segments and circular arcs:
//  - the bar (a rounded rect; a screen-wide strip reaches past the screen, so it has no edge there),
//  - the popout's body (a rounded rect standing on the bar's inner line),
//  - where the two meet, a fillet on each side: the circle of radius f touching both (solved
//    exactly: the two grown by f cross at its centre). A rolling-ball fillet moves continuously
//    with them, so the drop coming out, widening past an island's end or settling needs no special
//    case; every length is in logical px, so it holds at any scale.
// The core measures the exact distance to that outline (node_edge_outline): the glass's lens, its
// rim and bloom read true values next to every edge, and where the popout and the bar carry on
// into each other there is no edge at all.
//
// The neck: f is wide while the drop comes out (it pulls the drop out of the bar's edge) and falls
// to the popout's fillet as it settles; where a fillet that wide doesn't fit (it would climb an
// island's end above its corners), the largest that does is used.
//
// Two springs carry it: grow (how far the far edge is out, 0 hidden inside the bar, 1 the
// popout's height) and spread (its sides, from the drop's to the popout's own). Opening, grow
// leads and spread lags (a drop comes out, then widens); closing, spread leads and grow follows.
//
// Flush with a rounded bar's end (the L): no fillet on that side; the popout's outer side runs
// straight on from the bar's end, its far corner the bar's radius while short, the popout's once out.
//
// The model works with the bar on top and the popout below it (u along the bar, v away from it, the
// bar's inner line at v = 0); Edge maps that onto the screen for each side a bar can be on.
#include <algorithm>
#include <cstdint>
#include <vector>

#include "stillwater/plugin.h"

namespace stillwater::ui::emerge {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
    float r() const { return x + w; }
    float b() const { return y + h; }
    Rect outset(float d) const { return {x - d, y - d, w + 2 * d, h + 2 * d}; }
    Rect unite(const Rect &o) const;
};

// A value easing toward `target` (a slide: one cubic bezier, no overshoot or wobble; the
// name and its tunes kept from when it was a spring). A new target starts a new ease from where it
// is; one that only drifts a little (a target that follows something moving) is followed in the
// same ease. Assigning {x, v, target} starts afresh. `v` is 1 while it moves, 0 at rest.
struct Spring {
    float x = 0, v = 0, target = 0;
    bool atRest() const { return x == target && v == 0; }
    // `stiffness` sets the pace (the ease lasts about 4 / sqrt(stiffness) s); damping is unused.
    void step(float dt, float stiffness, float damping);
    float from = 0, aim = __builtin_nanf(""), t = 0;  // the ease in progress
};

struct SpringTune {
    float stiffness, damping;
};

// Every length in logical px.
struct Params {
    // The popout at rest: its height away from the bar (its width along it is configure()'s).
    float height = 344, radius = 22, fillet = 14;
    // The drop it starts as, and how far inside the bar its far edge starts (nothing shows until it
    // crosses the bar's inner line).
    float dropWidth = 46, hide = 14;
    // The neck: the fillets' radius while it comes out, falling to `fillet` as it is out (an
    // exponent on grow: > 1 keeps the neck longer), no more than neckGrowth px per px travelled.
    float neckK = 64, neckCurve = 1.6f, neckGrowth = 1.5f;
    SpringTune openGrow{190, 0.62f}, openSpread{95, 0.78f};
    SpringTune closeGrow{150, 0.95f}, closeSpread{260, 1.0f};
    // What reads the distance past the outline (the damage bound): the shadow's reach and the
    // lens's band inside the edge.
    float shadowReach = 26, lensBand = 18;
};

struct V2 {
    float x = 0, y = 0;
};

// A piece of an outline, in its direction: a segment a -> b, or an arc of the circle (c, r) from
// angle t0 to t1 (y down: growing angles turn clockwise on screen).
struct Piece {
    bool arc = false;
    V2 a, b, c;
    float r = 0, t0 = 0, t1 = 0;
    static Piece seg(V2 a, V2 b);
    static Piece arcOf(V2 c, float r, float t0, float t1);
    float u0() const { return arc ? t0 : 0.0f; }
    float u1() const { return arc ? t1 : 1.0f; }
    V2 point(float u) const;
    float length() const;
    Piece sub(float ua, float ub) const;
    float nearest(V2 q) const;
};

struct Fillet {
    V2 c, ta, tb;  // centre; where it touches the bar and the body
    float f = 0;   // 0: none (a flush side)
};

// One frame of the shape, in the model's frame (bar on top).
struct Field {
    bool hasBox = false;          // the popout shows (its far edge is past the bar's inner line)
    Rect box;                     // the body past the bar's line
    float corners[4] = {0, 0, 0, 0};  // the body's: bar-side low u, bar-side high u, far high u, far low u
    Fillet fillet[2];             // low u, high u
    std::vector<Piece> outline;   // closed, clockwise
    std::vector<int> loops;       // where each loop after the first starts in `outline` (a shape
                                  // broken away from the bar is a loop of its own: Breakout)
    Rect bound;                   // what differs from the bar's own outline
    Rect bound2;                  // Breakout: the broken-away shape's own (empty: none)
    Rect join;                    // Breakout: the outline's parts off the body (the neck; the
                                  // stub and the tail), down to the body's near edge
};

struct RRect;  // a rounded rect (emerge.cpp)

class Bubble {
public:
    Params p;

    // The bar (model frame: its inner line at v = 0, so its rect ends at y 0) and its radius (0: a
    // strip that reaches past the screen).
    void setBar(Rect bar, float radius);
    // The popout at rest from u0 to u1 along the bar; the drop it starts as centred on `from`
    // (kept inside the bar, clear of its rounded ends). Flush with a rounded bar's end where it
    // ends within half a px of it.
    void configure(float u0, float u1, float from);
    bool flushLow() const { return flushL_; }
    bool flushHigh() const { return flushR_; }
    float dropCentre() const { return 0.5f * (dropL_ + dropR_); }

    void open(bool on);
    bool opening() const { return opening_; }
    bool moving() const { return !grow_.atRest() || !spread_.atRest(); }
    void step(float dt);
    // Both springs put at one progress, at rest there (a gesture; a sheet taken over).
    void hold(float t, bool opening);
    float grow() const { return grow_.x; }
    float spread() const { return spread_.x; }

    Field field() const;

private:
    Fillet solveFillet(const RRect &bar, const RRect &body, int side, float want) const;
    Rect bar_;
    float barRadius_ = 0;
    float finalL_ = 0, finalR_ = 0, dropL_ = 0, dropR_ = 0;
    bool flushL_ = false, flushR_ = false;
    bool opening_ = false;
    Spring grow_, spread_;
};

// A card breaking out of the bar (a card or window opened from a bar button, set off the bar: the
// clipboard's, the notifications', a plugin app's): it leaves the bar as a drop under the button,
// the neck stretching until it pinches off, the drop then flying to the card's place and growing
// into it; closing, the card shrinks back into a drop that flies to the bar and coalesces with it
// (tools/fusion-lab's break-out, M, opens the same way).
//
// The same declared outline as Bubble's: rounded rects joined by rolling-ball fillets, solved
// exactly. The fillets of a bar and a drop that has moved off it still touch both while the gap is
// under twice their radius: that is the neck. It pinches where the two fillets' arcs cross (past
// that the outline would cross itself); at that moment the shape is the bar with two arcs meeting
// at a point below it and the drop with two arcs meeting there above it. From then each part is a
// loop of its own: the bar with a stub (fused with a tip, a tiny circle, at that point) and the
// drop with a tail (a tip fused to it), and the two tips recoil. Closing is not that backwards (a
// pinch doesn't un-happen): the drop comes back round, nothing reaching out, and where it touches
// the bar a bridge grows from nothing (fillets from 0, fast: coalescence) while the drop drains up
// into the bar along it. Model frame, logical px, as Bubble.
struct BreakParams {
    float radius = 18;  // the card's corners
    // The drop it leaves as (its diameter; no more than the bar is thick), how far inside it starts.
    float drop = 46, hide = 14;
    // The neck's fillets: wide as the drop comes out (no more than `growth` px per px travelled),
    // `neck` by the pinch.
    float neckWide = 40, neck = 16, growth = 1.5f;
    float tip = 1;  // the tips the stub and the tail end in
    // How far past the pinch the pull aims; how far out the drop coming back hovers while it is
    // still big (per unit of size; it touches the bar once it is a drop).
    float pullPast = 10, hover = 12;
    // Flying out it grows away from the bar: its near edge kept this far off it (no further than
    // the card at rest is).
    float clear = 12;
    // Coming back the drop coalesces: on touching the bar a bridge grows from nothing to `bridge`
    // px fillets, fast, and the drop drains into the bar along it.
    float bridge = 44;
    // Closing, straight in (a window minimizing; 0: off, the drop's own eases aimed at the button):
    // over this many seconds the body shrinks into a drop while it swings round in front of its
    // button (by 60 % of the time), then comes straight at the bar, slowing as it nears it.
    float straightIn = 0;
    // Growing into the card its height (away from the bar) and width (along it) ease together
    // (every Spring here is a slide, see Spring). Only the stiffness (the pace) of these is used.
    SpringTune pull{230, 0.72f}, fly{150, 0.82f}, grow{190, 0.62f}, widen{190, 0.62f}, snap{420, 0.5f};
    SpringTune shrink{300, 1.0f}, flyBack{170, 0.9f}, coalesce{900, 0.75f}, drain{160, 1.0f}, draw{200, 0.95f};
};

class Breakout {
public:
    enum class Phase { Hidden, Pulling, Flying, Landed, Returning, Joining };
    BreakParams p;

    // The bar as drawn (a strip's reaching past the screen) and as it is on screen (what the drop
    // fits in and where along it the button can be); none: the same.
    void setBar(Rect bar, float radius, Rect real = {});
    // The screen (model frame): flying, the body keeps within it (and the card), not swung past its
    // edges while it grows faster than it travels. Empty: anywhere.
    void setScreen(Rect screen) { screen_ = screen; }
    // The card at rest (model frame, past the bar's line) and where along the bar its button is.
    void configure(Rect card, float axis);
    // The button moved (a tile laid out where it wasn't predicted) on the way back: aimed there now,
    // the drop easing over to it.
    void reaim(float axis);
    void open(bool on);
    bool opening() const { return opening_; }
    bool moving() const { return phase_ != Phase::Hidden && phase_ != Phase::Landed; }
    Phase phase() const { return phase_; }
    void step(float dt);
    // At rest: landed (the card where it goes) or hidden in the bar.
    void hold(bool landed);
    float size() const { return std::clamp(size_.x, 0.0f, 1.0f); }  // its height's (the width's lags)
    // The card's picture: opening, uncovered in place where it will be; closing, held in the body
    // (moving with it: this offset from its place) and gone by the time it is about a drop (alpha).
    V2 contentShift() const;
    float contentAlpha() const;
    // The body's centre off the card's at rest, in every phase out of the bar (a window carried in
    // the drop, opening as closing; none at rest).
    V2 rideShift() const;
    // `loops` set: the bar's part first, the card's second once apart. box: the body; corners all
    // its radius. bound: the bar's part (the neck and drop while joined, the stub apart); bound2:
    // the card's loop.
    Field field() const;
    // The body now (model frame), whatever the phase.
    Rect bodyNow() const {
        float r = 0;
        return body(r);
    }
    // Draining into the bar after touching it: how far (0 at the touch, 1 drained; < 0 not
    // draining), where the body's centre was at the touch and its half size then.
    float drained() const;
    V2 touchedAt() const { return touch_; }
    float touchedHalf() const { return touchHalf_; }

private:
    void stepOnce(float dt);
    void straightStep(float dt);
    float rd() const;
    float hide() const;
    float hiddenY() const;
    float pinchY() const;
    float halfH() const;
    float centreY() const;  // the body's centre across the bar (y_, held off the bar flying out)
    float centreX() const;  // along it (x_, held within the screen flying out)
    float halfW() const;
    Rect body(float &radius) const;  // the drop grown toward the card about its centre
    float aMinY() const;
    void aim(float x, float y) { x_.target = x, y_.target = y; }
    void toCard();
    float filletNow() const;
    int joinedNow() const;  // 0 apart, 1 joined, 2 pinched
    V2 stubTip() const;
    V2 tailRoot() const;
    V2 tailTip() const;
    Rect bar_, real_, card_, screen_;
    float barRadius_ = 0, axis_ = 0;
    Phase phase_ = Phase::Hidden;
    bool opening_ = false;
    Spring x_, y_, size_, wide_, stub_, tail_, bridge_;  // size_: the height's growth; wide_: the width's
    bool coalescing_ = false;  // Joining after Returning: the bridge, not the pull's neck
    V2 pinch_;
    float tailLen_ = 0;
    // Straight in (p.straightIn): its progress (< 0: not on it), where it set off (centre, gap off
    // the bar) and its sizes then; the touch.
    float inU_ = -1, inX0_ = 0, inY0_ = 0, inGap0_ = 0, inAxis_ = 0, inS0_ = 0, inW0_ = 0;
    V2 touch_;
    float touchHalf_ = 0;
};

// Where the bar is: which way the popout goes from it, and its inner line (screen px).
enum class Side { Down, Up, Left, Right };  // under a top bar, over a bottom bar, left of a right bar, right of a left one
struct Edge {
    Side side = Side::Down;
    float line = 0;
    V2 toScreen(V2 m) const;
    Rect toScreen(const Rect &m) const;
    Rect toModel(const Rect &s) const;
    // A body's corners (model order, see Field) as the screen's tl tr br bl.
    void cornersToScreen(const float m[4], float out[4]) const;
    // The outline on the screen: each piece mapped, the order turned back where the map mirrors,
    // so it still runs clockwise.
    std::vector<Piece> toScreen(const std::vector<Piece> &m) const;
};

// The outline as the core takes it (ms_outline_piece, one way in y each), in a node's px: node px =
// (screen - origin) / k. Returns how many (at most `max`; 0 if it doesn't fit).
uint32_t pieces(const std::vector<Piece> &screen, V2 origin, float k, ms_outline_piece *out, uint32_t max);
// Several closed loops (each joined up on its own), one after another.
uint32_t pieces(const std::vector<std::vector<Piece>> &loops, V2 origin, float k, ms_outline_piece *out, uint32_t max);
// A field's outline split into its loops, each mapped onto the screen (clockwise still).
std::vector<std::vector<Piece>> loopsToScreen(const Edge &e, const Field &f);

}  // namespace stillwater::ui::emerge
