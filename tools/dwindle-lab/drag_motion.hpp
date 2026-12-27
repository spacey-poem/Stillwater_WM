// How a tile drag moves: the outlines of the layout a drop would leave, travelling and resizing
// from tile to tile, and the carried window's symbolic. It follows the interface layer's own drag
// (plugin/stillwater/roles/tile_drag.cpp), so taking it there is a matter of who runs the springs:
//
//   here                      there
//   Outlines::show()          dragOutlines(): an MS_NODE_OUTLINE per window, its rect set on
//                             MS_CURVE_WINDOW_RESIZE, its opacity on MS_CURVE_WINDOW_FADE; the core
//                             springs them. What to show is outlined() on Lanes::dropAt()'s result.
//   Symbolic, Carry           createHero / carryTick: the window closes into the card (MS_CURVE_HERO)
//   Symbolic, Fly             the landing: the card to its tile (MS_CURVE_OVERVIEW) until inside it
//   Symbolic, Grow            dragExpand / heroFromCard: the card grows into the window (HERO)
//   the other tiles           layoutWorkspace(): each to its new tile (WINDOW_RESIZE)
//
// A spring keeps its speed when its target changes, so sweeping over several targets is one
// movement, never a restart.
#pragma once

#include "lanes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace stillwater::tiling {

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    Box() = default;
    Box(float x, float y, float w, float h) : x(x), y(y), w(w), h(h) {}
    Box(const ms_rect &r) : x(float(r.x)), y(float(r.y)), w(float(r.w)), h(float(r.h)) {}
    float cx() const { return x + w / 2; }
    float cy() const { return y + h / 2; }
};
inline Box mix(const Box &a, const Box &b, float t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.w + (b.w - a.w) * t, a.h + (b.h - a.h) * t};
}

// crates/common/src/motion.rs: the Glide style's one rate for every curve used here, critically damped.
constexpr float kRate = 14.142136f;

struct Spring {
    float value = 0, speed = 0, target = 0;
    void reset(float v) { value = target = v, speed = 0; }
    // False once it's there (`near`: close enough to land).
    bool tick(float dt, float near) {
        const int steps = std::max(1, int(std::ceil(dt * 240)));
        const float h = dt / float(steps);
        for (int i = 0; i < steps; ++i) {
            speed += (kRate * kRate * (target - value) - 2 * kRate * speed) * h;
            value += speed * h;
        }
        if (std::abs(target - value) >= near || std::abs(speed) >= near * 2) return true;
        value = target, speed = 0;
        return false;
    }
};
struct BoxSpring {
    Spring x, y, w, h;
    void reset(const Box &b) { x.reset(b.x), y.reset(b.y), w.reset(b.w), h.reset(b.h); }
    void to(const Box &b) { x.target = b.x, y.target = b.y, w.target = b.w, h.target = b.h; }
    Box now() const { return {x.value, y.value, w.value, h.value}; }
    bool tick(float dt) {
        bool m = false;
        for (Spring *s : {&x, &y, &w, &h}) m |= s->tick(dt, 0.05f);
        return m;
    }
};

using Rects = std::vector<std::pair<uint64_t, ms_rect>>;

// The outlines for a drop that turns `before` into `after`: the tiles that change, and the carried
// window's own always.
inline Rects outlined(const Rects &before, const Rects &after, uint64_t carried) {
    Rects out;
    for (auto &[id, r] : after) {
        bool changed = id == carried;
        for (auto &[was, b] : before)
            if (was == id) changed |= b.x != r.x || b.y != r.y || b.w != r.w || b.h != r.h;
        if (changed) out.push_back({id, r});
    }
    return out;
}

class Outlines {
public:
    struct Line {
        uint64_t id = 0;
        size_t space = 0;  // the workspace whose px it's in
        BoxSpring box;
        Spring opacity;
    };
    // Outlines on workspace `space`: each window's goes there from where it is. A new one comes out
    // of its window's tile there (`tiles`), the carried one's, if it has none, out of `card`. Those
    // no longer wanted, and another workspace's, fade where they are.
    void show(size_t space, const Rects &want, const Rects &tiles, const Box &card) {
        std::map<uint64_t, Line> keep;
        for (auto &[id, r] : want) {
            Line l;
            if (auto it = lines_.find(id); it != lines_.end() && it->second.space == space) {
                l = it->second;
                lines_.erase(it);
            } else {
                l.id = id, l.space = space;
                l.box.reset(card);
                for (auto &[t, b] : tiles)
                    if (t == id) l.box.reset(b);
            }
            l.box.to(r);
            l.opacity.target = 1;
            keep.emplace(id, l);
        }
        hide();
        lines_ = std::move(keep);
    }
    void hide() {
        for (auto &[id, l] : lines_) {
            l.box.to(l.box.now());
            l.opacity.target = 0;
            fading_.push_back(l);
        }
        lines_.clear();
    }
    void drop() { lines_.clear(), fading_.clear(); }  // at once: the windows take their tiles
    bool tick(float dt) {
        bool m = false;
        for (auto &[id, l] : lines_) m |= l.box.tick(dt), m |= l.opacity.tick(dt, 0.002f);
        for (auto &l : fading_) m |= l.opacity.tick(dt, 0.002f);
        std::erase_if(fading_, [](const Line &l) { return l.opacity.value <= 0.002f; });
        return m;
    }
    std::vector<Line> all() const {  // the fading ones first (under)
        auto out = fading_;
        for (auto &[id, l] : lines_) out.push_back(l);
        return out;
    }

private:
    std::map<uint64_t, Line> lines_;
    std::vector<Line> fading_;
};

// The carried window: picked up it closes into a card round the pointer; dropped, the card flies to
// its tile and grows into the window. In screen px.
class Symbolic {
public:
    enum Phase { None, Carry, Fly, Grow };
    Phase phase() const { return phase_; }
    uint64_t id() const { return id_; }

    void pick(uint64_t id, const Box &window, float card, float px, float py) {
        id_ = id, phase_ = Carry, card_ = card, px_ = px, py_ = py;
        dx_ = window.x - px, dy_ = window.y - py, window_ = window;
        t_.reset(0), t_.target = 1;
    }
    void move(float px, float py) { px_ = px, py_ = py; }
    // Dropped: into `tile`. `grow`: it becomes the window there, else it goes as it arrives.
    void land(const Box &tile, bool grow) {
        if (phase_ != Carry) return;
        from_ = box(), tile_ = tile, grow_ = grow;
        fromT_ = t_.value;
        phase_ = Fly;
        t_.reset(0), t_.target = 1;
        if (grow && insideAt(0)) expand();
    }
    void drop() { phase_ = None, id_ = 0; }
    bool tick(float dt) {
        if (phase_ == None) return false;
        const bool m = t_.tick(dt, 0.005f);
        if (phase_ == Fly && ((grow_ && insideAt(t_.value)) || !m)) {
            if (grow_) expand();
            else drop();
            return true;
        }
        if (phase_ == Grow && !m) {
            drop();
            return true;
        }
        return m;
    }
    Box box() const {
        const Box c{px_ - card_ / 2, py_ - card_ / 2, card_, card_};
        if (phase_ == Carry) return mix({px_ + dx_, py_ + dy_, window_.w, window_.h}, c, t_.value);
        return mix(from_, phase_ == Fly ? flown() : tile_, t_.value);
    }
    // How much it is the window (1) and not the card (0): the window's picture shows from a third of
    // the way up, the icon is gone by 0.3.
    float window() const { return phase_ == Carry ? 1 - t_.value : phase_ == Fly ? 1 - fromT_ : t_.value; }
    float pictureAlpha() const { return std::clamp(window() / 0.35f, 0.f, 1.f); }
    float iconAlpha() const { return 1 - std::clamp(window() / 0.3f, 0.f, 1.f); }

private:
    Box flown() const {  // the card in the middle of its tile (or as small as the tile)
        const float w = grow_ ? from_.w : tile_.w, h = grow_ ? from_.h : tile_.h;
        return {tile_.cx() - w / 2, tile_.cy() - h / 2, w, h};
    }
    bool insideAt(float t) const {
        const Box b = mix(from_, flown(), t);
        const float ax = tile_.w >= b.w ? (tile_.w - b.w) / 2 : tile_.w / 2, ay = tile_.h >= b.h ? (tile_.h - b.h) / 2 : tile_.h / 2;
        return std::abs(b.cx() - tile_.cx()) <= ax + 0.5f && std::abs(b.cy() - tile_.cy()) <= ay + 0.5f;
    }
    void expand() {
        from_ = mix(from_, flown(), t_.value);
        phase_ = Grow;
        t_.reset(0), t_.target = 1;
    }

    Phase phase_ = None;
    uint64_t id_ = 0;
    Spring t_;
    float card_ = 0, px_ = 0, py_ = 0, dx_ = 0, dy_ = 0, fromT_ = 1;
    Box window_, from_, tile_;
    bool grow_ = true;
};

}  // namespace stillwater::tiling
