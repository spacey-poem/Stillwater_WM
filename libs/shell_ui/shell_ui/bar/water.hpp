#pragma once
// Popouts beside the islands come up as if out of water (the fusion lab's reveal,
// tools/fusion-lab/reveal.hpp, with the settings chosen there). The popout rests at its place, a
// gap off its island, from the first frame to the last; no fusing with the island, no break-out:
//  - the reveal and the move, one curve, done at `moveEnd`: a straight front, square to the line
//    from the button that opened it to the card's centre, sweeps across the card away from the
//    button (clear at the front, whole `fade` px behind it) while the card grows from
//    `startScale` about its centre and slides `shift` px toward the button; the first unblur
//    with them (`preClear` of the blur and haze);
//  - the clearing: from `clearFrom` to the end a second front on the same line takes off the rest
//    of the blur and haze over `band` px, a thin waterline bending what is behind it.
// Closing runs the clock back.
//
// How it is drawn (no core change): while a run is out the popout's own node is hidden (opacity 0,
// still painted, in place: its texture is read here) and a compose canvas over it draws the card
// whole (shadow, glass from what is under it, tint, rim, the popout's texture), blurred and swept
// as the model says. Landed, the overlay goes and the popout's node shows again in the same frame.
#include "stillwater/plugin.hpp"

#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "include/core/SkRefCnt.h"

class SkRuntimeEffect;
class SkImage;
class SkCanvas;
class SkSurface;

namespace stillwater::ui {
class Gpu;
}

namespace stillwater::ui::water {

struct V2 {
    float x = 0, y = 0;
};
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float r() const { return x + w; }
    float b() const { return y + h; }
    Rect outset(float d) const { return {x - d, y - d, w + 2 * d, h + 2 * d}; }
};

// cubic-bezier(x1, y1, x2, y2) at t.
float bezier(float t, float x1, float y1, float x2, float y2);
inline float easeInOut(float t) { return bezier(t, 0.42f, 0, 0.58f, 1); }
inline float easeOut(float t) { return bezier(t, 0, 0, 0.58f, 1); }

// Lengths in logical px (scaled to the output's px by Reveal::scaled()).
struct Params {
    float gap = 10;           // the card off its island
    float sigma = 15;         // the blur while it is uncovered
    float haze = 0.45f;       // under water: mixed this much toward the glass's tint
    float fade = 100;         // the fade behind the front
    float band = 280;         // behind the clearing front: blurred to sharp over this
    float startScale = 0.85f;
    float shift = 56;         // the slide toward the button
    float moveEnd = 0.6f;     // share of the run: revealed and at its place
    float clearFrom = 0.4f;   // share of the run: the clearing front starts
    float preClear = 0.75f;   // share of the blur and haze the move takes off
    float openS = 0.6f, closeS = 0.4f;
    bool waterline = true;
    float lineWidth = 12, lineBend = 5;
    float shadowReach = 26, shadowDrop = 6;
    Params scaled(float s) const {
        Params q = *this;
        for (float *v : {&q.gap, &q.sigma, &q.fade, &q.band, &q.shift, &q.lineWidth, &q.lineBend, &q.shadowReach, &q.shadowDrop}) *v *= s;
        return q;
    }
};

class Reveal {
public:
    Params p;
    void place(Rect card, V2 origin);
    void open(bool on) { target_ = on ? 1.0f : 0.0f; }
    bool isOpen() const { return target_ > 0.5f; }
    bool moving() const { return t_ != target_; }
    void step(float dt) {
        const float d = dt / (target_ > t_ ? p.openS : p.closeS);
        t_ = target_ > t_ ? std::min(target_, t_ + d) : std::max(target_, t_ - d);
    }
    void scrub(float t) { t_ = target_ = std::clamp(t, 0.0f, 1.0f); }
    float t() const { return t_; }
    float motion() const { return easeOut(t_ / std::max(0.05f, p.moveEnd)); }
    float sharp() const { return easeInOut((t_ - p.clearFrom) / std::max(0.05f, 1 - p.clearFrom)); }
    float bend() const { return p.waterline ? p.lineBend * std::clamp(sharp() * 8, 0.0f, 1.0f) : 0.0f; }
    float residual() const { return 1 - p.preClear * motion(); }
    float front() const { return near_ + motion() * (far_ - near_ + p.fade); }
    float clearFront() const { return near_ + sharp() * (far_ - near_ + p.band); }
    float scale() const { return p.startScale + (1 - p.startScale) * motion(); }
    V2 offset() const {
        const float k = p.shift * (1 - motion());
        return {dir_.x * k, dir_.y * k};
    }
    Rect card() const { return card_; }
    V2 origin() const { return origin_; }
    V2 dir() const { return dir_; }

private:
    Rect card_;
    V2 origin_, dir_{0, 1};
    float near_ = 0, far_ = 1;
    float t_ = 0, target_ = 0;
};

// The overlay's reach past the card (logical px): the slide, the blur and the shadow.
inline float reach(const Params &p) { return p.shift + 3 * p.sigma + p.shadowReach + p.shadowDrop; }

class Stage final : public hero::Water {
public:
    Stage(const Host &host, Gpu &gpu);
    ~Stage() override;
    Stage(const Stage &) = delete;
    Stage &operator=(const Stage &) = delete;
    // The glass's blur under the card (logical px, as the core's popout glass), the theme's rim,
    // the core's light model (its shadow over the desktop, as the real node casts it at rest).
    void configure(const Theme &theme, float glassSigma, const ms_shadow_params &shadow);
    // The core's glass a popout at this box has (the Interface's rule): the overlay wears the same,
    // fixed on the screen under the card as it comes up, so nothing of it moves or blurs twice.
    void glassOf(std::function<uint32_t(const ms_rect &)> f) { glassOf_ = std::move(f); }

    // hero::Water
    bool run(ms_handle canvas, const hero::Spec &spec, bool open) override;
    void update(ms_handle canvas, const hero::Spec &spec) override;
    int state(ms_handle canvas) const override;
    void stop(ms_handle canvas) override;
    void step(uint64_t nowUs) override;

    // A window instead of a popout's canvas (the interface layer's minimize, restore and plugin
    // apps, islands mode only): `surface` its item, pictured now (a snapshot the stage keeps) and
    // hidden while the overlay draws it (item opacity). A closing window: `node` its last picture
    // (the core's SNAPSHOT node), going under. The spec as a popout's (panel: its box on screen).
    bool runItem(ms_handle surface, const hero::Spec &spec, bool open);
    bool runSnapshot(ms_handle node, const hero::Spec &spec);
    // Window and snapshot runs that have landed since the last call: their handle and 1 (open: the
    // item shown again, as it was) or 2 (shut: still hidden). Popouts' go through hero::Sheet.
    std::vector<std::pair<ms_handle, int>> takeLanded();

    // Every canvas paint (before it is dispatched): a popout in a run keeps its texture here.
    void painted(ms_handle node, const ms_canvas_target &t);
    bool owns(ms_handle node) const;
    bool compose(ms_handle node, const ms_canvas_target &t, const ms_canvas_backdrop &b);
    std::string status() const;

private:
    enum Phase { Running, Fading, RestOpen, RestShut };  // Fading: landed, the node shown, the overlay fading off it
    struct Tex {
        uint32_t texture = 0, format = 0;
        int32_t w = 0, h = 0;
        uint64_t serial = 0;
    };
    enum class Source { Canvas, Item, Snapshot };
    struct Run {
        ms_handle canvas = 0, overlay = 0;  // canvas: the popout's node, the window's item or the snapshot node
        Source src = Source::Canvas;
        ms_handle snap = 0;  // Source::Item: the stage's own picture of the window
        Tex pic;             // Source::Item / Snapshot: that picture's texture
        uint32_t ticks = 0;  // Source::Item: frames since its picture was taken again
        uint32_t settle = 0;  // Source::Item: frames still pictured anew after a new size (its first
                              // frame at that size can be its old buffer stretched)
        bool waiting = false;  // Source::Item coming up: held at its start until the window has drawn
        uint64_t waitSince = 0;  // at its box's size (a restore's old buffer is smaller), a moment at most
        hero::Spec spec;
        Reveal rev;
        Phase phase = Running;
        ms_rect at{};          // the overlay on the screen (logical px)
        float s = 1;           // the output's scale
        int32_t tw = 0, th = 0;
        uint64_t levelsSerial = ~0ull;
        uint32_t cutSide = 0;  // the glass's side the water cuts (fused: no edge there), 0 none  // the content serial the levels were made from
        sk_sp<SkImage> levels[4];
        bool dirty = true;
        uint64_t heldAt = 0;  // STILLWATER_WATER_HOLD: when it landed
        uint64_t fadeAt = 0;
        bool fxOff = false;  // handing over: the node's own glass, rim and bloom off under the overlay
        float alpha = 1.f;    // the overlay's, fading off the node once landed
        // Let go while it was going under or fading (its owner destroyed the node on its own timer):
        // it plays out from the levels it has, then goes.
        bool orphan = false;
    };
    Run *find(ms_handle canvas);
    const Run *find(ms_handle canvas) const;
    void layout(Run &r);
    void overlayUp(Run &r);
    void overlayDown(Run &r);
    void showReal(Run &r, bool on);
    const Tex *pictureOf(const Run &r) const;
    bool start(Run *r, ms_handle key, const hero::Spec &spec, bool open);
    void repicture(Run &r);
    void landed(Run &r, int state);
    std::vector<std::pair<ms_handle, int>> landed_;
    bool makeLevels(Run &r, SkSurface *target, const ms_canvas_backdrop &b);

    const Host &host_;
    Gpu &gpu_;
    Theme theme_;
    float glassSigma_ = 10.f;
    std::function<uint32_t(const ms_rect &)> glassOf_;
    void glassStep(Run &r);
    void nodeFx(Run &r, bool on);
    ms_shadow_params shadow_{24.f, 8.f, 0.45f, 0.4f};
    Params params_;
    std::vector<std::unique_ptr<Run>> runs_;
    std::map<ms_handle, Tex> textures_;  // the popouts' own, as last painted in place
    std::set<ms_handle> kept_;           // canvases whose paints are recorded
    uint64_t serial_ = 0, lastUs_ = 0;
    sk_sp<SkRuntimeEffect> fx_;
};

}  // namespace stillwater::ui::water
