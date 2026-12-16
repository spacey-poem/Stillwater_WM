// The shell's motion curves for the plugin's own drawing: a value that
// moves from where it is to a target on a named curve of the user's motion
// style (Theme.motion; MotionAnimation.qml in the SDK), sampled at the
// frame's time. The same curves and durations as the QML, so a canvas
// moves as the shell does.
#pragma once

#include "ui/bar_theme.hpp"

#include <cstdint>
#include <vector>

namespace stillwater::ui {

// Qt's easing.bezierCurve: segments of (c1, c2, end) from (0,0) to (1,1);
// the y at progress x (0..1).
float bezierSpline(const std::vector<float> &pts, float x);

// A number animating towards its target (MotionAnimation in a Behavior):
// set() starts from wherever it is now, so a reversal is smooth.
class Anim {
public:
    explicit Anim(float v = 0) : from_(v), to_(v) {}
    void set(float target, const Motion &m, bool firm, uint64_t nowMs);
    // The system hero's spring (critically damped, rate omega /s) instead of a bezier.
    void setSpring(float target, float omega, uint64_t nowMs);
    float at(uint64_t nowMs) const;
    bool moving(uint64_t nowMs) const { return nowMs < start_ + duration_ && from_ != to_; }
    float target() const { return to_; }

private:
    float from_, to_;
    uint64_t start_ = 0;
    uint32_t duration_ = 0;
    std::vector<float> curve_;
    float omega_ = 0;  // > 0: a spring, not curve_
};

}  // namespace stillwater::ui
