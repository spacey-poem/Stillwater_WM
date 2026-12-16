// The popout revealed in place, no fusion: the card sits at its final place, a gap off the bar,
// and comes up as if out of water. Curves of their own on one clock:
//  - the reveal and the move, one curve, done at `moveEnd` of the run: a straight front, square
//    to the line from the pointer that opened it to the card's centre, sweeps across the card away
//    from the pointer (the card clear at the front, fading in over `fade` px behind it), while the
//    card grows from `startScale` about its centre and slides `shift` px toward the pointer. With
//    them, the first unblur: the whole card's blur falls from `sigma` by `preClear` of it.
//  - the clearing: from `clearFrom` (before the card is at its place: the stages overlap, no
//    pause between them) to the end, a second front on the same line sweeps away from the pointer:
//    ahead of it the rest of the blur and haze, behind it sharp over `band` px (the water receding
//    off it). With `waterline`, a thin band at that front bends what is behind it, as a surface.
// Under water is mostly lost contrast and the water's colour: the card is hazed toward the
// glass's tint (`haze`) as much as it is blurred, so the blur can stay light.
// Closing runs the clock back: the blur comes back over it, it sinks back and away, the front
// sweeps back.
//
// No Skia and no Wayland here (as fusion_model.hpp): it moves into the plugin as is.
#pragma once

#include "fusion_model.hpp"

#include <algorithm>
#include <cmath>

namespace fusionlab {

// cubic-bezier(x1, y1, x2, y2) at t (no overshoot for y in 0..1).
inline float bezier(float t, float x1, float y1, float x2, float y2) {
    t = std::clamp(t, 0.0f, 1.0f);
    float lo = 0, hi = 1, s = t;
    for (int i = 0; i < 24; ++i) {
        s = (lo + hi) * 0.5f;
        const float x = 3 * (1 - s) * (1 - s) * s * x1 + 3 * (1 - s) * s * s * x2 + s * s * s;
        (x < t ? lo : hi) = s;
    }
    return 3 * (1 - s) * (1 - s) * s * y1 + 3 * (1 - s) * s * s * y2 + s * s * s;
}
// cubic-bezier(.42, 0, .58, 1): ease-in-out, as every motion in the shell (no overshoot).
inline float easeInOut(float t) { return bezier(t, 0.42f, 0, 0.58f, 1); }
// cubic-bezier(0, 0, .58, 1): ease-out: fast away, slowing into its place (closing, run
// backwards, it is an ease-in: slow away, fast out).
inline float easeOut(float t) { return bezier(t, 0, 0, 0.58f, 1); }

// Every length in px at the output's scale.
struct RevealParams {
    float gap = 10;           // the card off the bar
    float radius = 22;        // the card's corners
    float sigma = 15;         // the blur while it is uncovered (the haze does as much)
    float haze = 0.45f;       // under water: mixed this much toward the glass's tint
    float fade = 100;         // the fade from the front: clear at the line, whole this far in
    float band = 280;         // behind the unblur front: from blurred to sharp over this
    float sheen = 0;          // a light along the front (0: none; it draws the line)
    float startScale = 0.85f; // the card's size as it starts to come up
    float shift = 56;         // how far it slides toward the pointer (it starts this far away)
    float moveEnd = 0.6f;     // share of the run: revealed and at its place (size and slide)
    float clearFrom = 0.4f;   // share of the run: the clearing front starts (while it still moves)
    float preClear = 0.75f;   // share of the blur and haze cleared by the move (the rest by the front)
    float openS = 0.6f, closeS = 0.4f;  // the whole run, seconds
    bool waterline = true;    // the clearing front bends what is behind it (a surface)
    float lineWidth = 12;     // the waterline's band
    float lineBend = 5;       // how far it bends (px)
    float shadowReach = 26, shadowDrop = 6;
};

class Reveal {
public:
    RevealParams p;

    // `card`: where the popout rests; `origin`: the pointer (the button) that opened it.
    void place(Rect card, V2 origin) {
        card_ = card;
        origin_ = origin;
        // The sweep's direction: from the pointer to the card's centre.
        const V2 c{card.x + card.w * 0.5f, card.y + card.h * 0.5f};
        const float len = std::hypot(c.x - origin.x, c.y - origin.y);
        dir_ = len > 1e-3f ? V2{(c.x - origin.x) / len, (c.y - origin.y) / len} : V2{0, 1};
        // The card's near and far sides along it (distances from the pointer).
        near_ = 1e9f, far_ = -1e9f;
        for (V2 q : {V2{card.x, card.y}, V2{card.r(), card.y}, V2{card.x, card.b()}, V2{card.r(), card.b()}}) {
            const float s = (q.x - origin.x) * dir_.x + (q.y - origin.y) * dir_.y;
            near_ = std::min(near_, s), far_ = std::max(far_, s);
        }
    }
    void open(bool on) { target_ = on ? 1.0f : 0.0f; }
    bool isOpen() const { return target_ > 0.5f; }
    bool moving() const { return t_ != target_; }
    void step(float dt) {
        const float d = dt / (target_ > t_ ? p.openS : p.closeS);
        t_ = target_ > t_ ? std::min(target_, t_ + d) : std::max(target_, t_ - d);
    }
    void scrub(float t) { t_ = target_ = std::clamp(t, 0.0f, 1.0f); }

    float t() const { return t_; }
    // The curves, each 0..1.
    float motion() const { return easeOut(t_ / std::max(0.05f, p.moveEnd)); }
    float revealed() const { return motion(); }
    float sharp() const { return easeInOut((t_ - p.clearFrom) / std::max(0.05f, 1 - p.clearFrom)); }
    // The waterline's bend now: none before the clearing starts, full once under way.
    float bend() const { return p.waterline ? p.lineBend * std::clamp(sharp() * 8, 0.0f, 1.0f) : 0.0f; }
    // The blur ahead of the clearing front, 0..1 of sigma: what the move left of it.
    float residual() const { return 1 - p.preClear * motion(); }

    // The front's distance from the pointer along the sweep: at the card's near side shut, past
    // its far side by the fade revealed, so then nothing is faded.
    float front() const { return near_ + revealed() * (far_ - near_ + p.fade); }
    // The unblur front, as front(): at the near side until it starts, past the far side by the
    // band at the end, so then nothing is blurred.
    float clearFront() const { return near_ + sharp() * (far_ - near_ + p.band); }
    Rect card() const { return card_; }
    V2 origin() const { return origin_; }
    V2 dir() const { return dir_; }
    bool shows() const { return t_ > 0; }
    // The card's size (about its centre) and its offset from rest: away from the pointer.
    float scale() const { return p.startScale + (1 - p.startScale) * motion(); }
    V2 offset() const { const float k = p.shift * (1 - motion()); return {dir_.x * k, dir_.y * k}; }

    // What a frame redraws while it moves: the card, its shadow, the blur's reach and the slide.
    // At rest: nothing.
    Rect reach() const {
        if (!moving() && t_ == 0) return {};
        return bounds().outset(p.shift);
    }
    // The card's whole reach at rest (shadow and blur included): its picture's extent.
    Rect bounds() const {
        Rect r = card_.outset(3 * p.sigma + p.shadowReach);
        r.h += p.shadowDrop;
        return r;
    }

private:
    Rect card_;
    V2 origin_, dir_{0, 1};
    float near_ = 0, far_ = 1;
    float t_ = 0, target_ = 0;
};

}  // namespace fusionlab
