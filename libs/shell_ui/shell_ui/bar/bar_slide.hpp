// How far a bar that hides over a covering window is past its edge: the interface moves it itself, frame by frame, so
// what opens from it meanwhile moves with it as one piece (hero::Gate::slid) and a finger can draw it out of the edge
// (BarView::touchDrag). The bar says what one share is in px; it is asked for each frame by Interface::onFrame.
#pragma once

#include "ui/motion.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace stillwater::ui {

class BarSlide {
public:
    // 0: all there, 1: past its edge.
    float share(uint64_t nowMs) const { return held_ ? std::clamp(at_, 0.f, 1.f) : run_.at(nowMs); }
    // On its way, or under a finger.
    bool busy(uint64_t nowMs) const { return held_ || run_.moving(nowMs); }
    // Out or away from where it is, a finger's hold on it over.
    // (A spring at about the pace of what comes out of a bar, not a curve that is there before that has begun.)
    void go(bool out, uint64_t nowMs, double slow = 1) {
        if (held_) run_ = Anim(share(nowMs));
        held_ = false;
        run_.setSpring(out ? 0.f : 1.f, float(kRate / slow), nowMs);
    }

    // A finger has it: `px` is the way it goes, `inward` how far the finger went since, off the edge.
    void hold(float px, uint64_t nowMs) {
        at_ = share(nowMs), px_ = std::max(1.f, px), speed_ = 0, last_ = nowMs;
        held_ = true;
    }
    void pull(float inward, uint64_t nowMs) {
        if (!held_) return;
        at_ -= inward / px_;
        speed_ = 0.5f * speed_ + 0.5f * inward / float(std::max<uint64_t>(1, nowMs - last_));
        last_ = nowMs;
    }
    bool held() const { return held_; }
    // Lifted now: whether it stays out: flicked one way, else more than half there.
    bool stays(uint64_t nowMs) const {
        if (nowMs - last_ < 80 && std::abs(speed_) > kFlick) return speed_ > 0;
        return share(nowMs) <= 0.5f;
    }

private:
    static constexpr double kRate = 22;     // /s: there in a third of a second
    static constexpr float kFlick = 0.15f;  // px/ms
    Anim run_{0};
    bool held_ = false;
    float at_ = 0, px_ = 1, speed_ = 0;
    uint64_t last_ = 0;
};

}  // namespace stillwater::ui
