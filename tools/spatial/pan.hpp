// A window's stereo between two speakers, for when no engine does it (engine.hpp). x: -1 the left speaker, 1 the right one; the screen's width is all of it.
#pragma once

#include "spatial/where.hpp"

#include <algorithm>
#include <cmath>

namespace spatial {

// What of the app's left and right each speaker gets.
struct Gains {
    float ll = 1, lr = 0;  // the app's left: in the left speaker, in the right one
    float rl = 0, rr = 1;  // its right
};

// The app's left is heard from `left`, its right from `right`, `quieter` dB down. -1 and 1: as the app made it, to the bit.
inline Gains gainsFor(float left, float right, float quieter) {
    left = std::clamp(left, -1.f, 1.f), right = std::clamp(right, -1.f, 1.f);
    Gains g{(1 - left) / 2, (1 + left) / 2, (1 - right) / 2, (1 + right) / 2};
    // Never louder than the app at its loudest: with both its sides in one speaker they would add up over full scale.
    const float most = std::max({1.f, g.ll + g.rl, g.lr + g.rr});
    const float level = std::pow(10.f, -std::max(0.f, quieter) / 20) / most;
    g.ll *= level, g.lr *= level, g.rl *= level, g.rr *= level;
    return g;
}

// The ends of a window's stereo, and dB quieter: 6 a screen away, 12 at most. A frame of a few px from the edge is at the edge.
struct Sides {
    float left = -1, right = 1, quieter = 0;
};
inline Sides sidesOf(const Place &p) {
    auto edge = [](float v) { return v < -.98f ? -1.f : v > .98f ? 1.f : v; };
    if (p.plain || p.minimized) return {-1, 1, 6 * std::clamp(p.away, 0.f, 2.f)};
    return {edge(p.left), edge(p.right), 6 * std::clamp(p.away, 0.f, 2.f)};
}

}  // namespace spatial
