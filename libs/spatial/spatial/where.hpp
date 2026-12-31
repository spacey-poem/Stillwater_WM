// Where a window is, for its sound to be heard from there, from where the window is on the screen: for the interface, which says it now and then
// (plugin/stillwater/parts/sound_places.*), and for the program that plays it, which reads the window's place as the core draws it
// (plugin.h ms_place) and works it out for each block of sound. Nothing here allocates or waits.
#pragma once

#include "stillwater/plugin.h"

#include <algorithm>
#include <cstdint>

namespace spatial {

// In parts of the screen: a window filling it is left -1, right 1, bottom -1, top 1; what is beyond is off it.
struct Place {
    float left = -1, right = 1, top = 1, bottom = -1;
    float away = 0;      // 0: all of it to be seen; 1: just off the screen; 2: a screen further
    bool plain = false;  // not at a place: as the app made it, on headphones too
    bool minimized = false;  // plain, but for what the engine does with a window put away
    bool operator==(const Place &) const = default;
};

// The main screen.
struct Screen {
    float x = 0, y = 0, w = 0, h = 0;  // what a window filling it has: such a one's sound is as the app made it
    float width = 0, height = 0;       // all of it
    bool operator==(const Screen &) const = default;
};

// The box x, y, w, h in the main screen's px. fades: it is one of the strip's, so further away the further it is off the screen; else
// (another monitor's, or in the hand) only to the side.
inline Place where(float x, float y, float w, float h, const Screen &s, bool fades) {
    if (s.w <= 0 || s.h <= 0 || s.width <= 0 || s.height <= 0) return {};
    w = std::max(w, 1.f), h = std::max(h, 1.f);
    auto at = [](float v, float from, float size) { return std::clamp((v - from) / size * 2 - 1, -20.f, 20.f); };
    Place p{at(x, s.x, s.w), at(x + w, s.x, s.w), -at(y, s.y, s.h), -at(y + h, s.y, s.h)};
    if (!fades) return p;
    const float inW = std::max(0.f, std::min(x + w, s.width) - std::max(x, 0.f)), inH = std::max(0.f, std::min(y + h, s.height) - std::max(y, 0.f));
    const float hidden = 1.f - inW * inH / (w * h);
    const float beyond = std::max({0.f, -(x + w), x - s.width}) / s.width + std::max({0.f, -(y + h), y - s.height}) / s.height;
    p.away = std::min(hidden + beyond, 20.f);
    return p;
}

// A slot of the core's page, whole. false: empty, or it was being written each time it was looked at (never waited for).
inline bool read(const ms_place &from, ms_place &to) {
    for (int look = 0; look < 4; ++look) {
        const uint32_t seq = __atomic_load_n(&from.seq, __ATOMIC_ACQUIRE);
        if (seq & 1) continue;
        to.seq = seq;
        to.on = __atomic_load_n(&from.on, __ATOMIC_RELAXED);
        to.at_ns = __atomic_load_n(&from.at_ns, __ATOMIC_RELAXED);
        for (int k = 0; k < 4; ++k) __atomic_load(&from.rect[k], &to.rect[k], __ATOMIC_RELAXED), __atomic_load(&from.speed[k], &to.speed[k], __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&from.seq, __ATOMIC_RELAXED) == seq) return to.on != 0;
    }
    return false;
}

inline bool moves(const ms_place &p) { return p.speed[0] != 0 || p.speed[1] != 0 || p.speed[2] != 0 || p.speed[3] != 0; }

// Where it will be when a sound made at `now` is heard, at `heard` (CLOCK_MONOTONIC, ns): on as it goes, as what is played now
// is heard a few hundredths of a second later. No frame came for a while: it has stopped. Never far ahead: a hand turns round.
inline void goOn(ms_place &p, int64_t now, int64_t heard) {
    constexpr int64_t kStopped = 40'000'000, kAhead = 80'000'000;
    if (!moves(p) || now - p.at_ns > kStopped) return;
    const float t = float(std::clamp<int64_t>(heard - p.at_ns, -kStopped, kAhead)) / 1e9f;
    for (int k = 0; k < 4; ++k) p.rect[k] += p.speed[k] * t;
}

}  // namespace spatial
