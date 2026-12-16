// The wallpaper's perspective camera (internal to libs/wallpaper). World: x east, y south (the
// map's down), z up, in pixels; the camera aims at the world origin on the ground, from a
// distance where one world pixel there is one screen pixel.
//
//   yaw    turns the view round the vertical: 0 looks north (land at the top), 90 looks east
//   pitch  tips it from straight down (0) toward the horizon; clamped so every screen corner
//          still sees the ground well below the horizon
//   roll   turns the picture round the view axis
//   fov    the vertical field of view: small = flat, almost orthographic; large = strong perspective
#pragma once

#include "wallpaper/coast.hpp"

#include <algorithm>
#include <cmath>

namespace sw::wallpaper::detail {

struct V3 {
    float x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline V3 normalized(V3 a) {
    const float l = std::sqrt(dot(a, a));
    return l > 0 ? a * (1.f / l) : a;
}

constexpr float kDeg = 3.14159265f / 180.f;

struct View {
    float W = 0, H = 0, F = 1, cx = 0, cy = 0;  // screen size, focal length, centre (pixels)
    V3 C, r, u, f;                              // eye; screen right, screen up, forward (unit)
    float pitch = 0;                            // radians, after the clamp

    V3 toCam(V3 p) const {
        const V3 d = p - C;
        return {dot(d, r), dot(d, u), dot(d, f)};
    }
    float depth(V3 p) const { return dot(p - C, f); }
    // Pixels per world pixel at p.
    float scaleAt(V3 p) const { return F / std::max(1e-3f, depth(p)); }
    bool project(V3 p, float &sx, float &sy) const {
        const V3 q = toCam(p);
        if (q.z <= 1e-3f) return false;
        sx = cx + F * q.x / q.z;
        sy = cy - F * q.y / q.z;
        return true;
    }
    V3 ray(float sx, float sy) const { return normalized(f + r * ((sx - cx) / F) + u * (-(sy - cy) / F)); }
    // Where the ray through a screen point meets the plane z = h.
    bool hit(float sx, float sy, float h, float &x, float &y) const {
        const V3 d = ray(sx, sy);
        if (d.z > -1e-4f) return false;
        const float t = (h - C.z) / d.z;
        x = C.x + d.x * t;
        y = C.y + d.y * t;
        return true;
    }
};

inline View makeView(const Params &p) {
    View v;
    v.W = float(std::max(p.width, 64));
    v.H = float(std::max(p.height, 64));
    v.cx = v.W * 0.5f;
    v.cy = v.H * 0.5f;
    const float fov = std::clamp(p.fovDeg, 10.f, 90.f) * kDeg;
    v.F = v.H * 0.5f / std::tan(fov * 0.5f);
    const float yaw = p.cameraYawDeg * kDeg, roll = p.cameraRollDeg * kDeg;
    const V3 back = {std::sin(yaw), std::cos(yaw), 0.f};  // from the target toward the eye, level
    const V3 r0 = {std::cos(yaw), -std::sin(yaw), 0.f};
    auto build = [&](float pitch) {
        const V3 out = back * std::sin(pitch) + V3{0, 0, std::cos(pitch)};
        v.C = out * v.F;
        v.f = out * -1.f;
        const V3 u0 = cross(v.f, r0);
        v.r = r0 * std::cos(roll) + u0 * std::sin(roll);
        v.u = u0 * std::cos(roll) - r0 * std::sin(roll);
        v.pitch = pitch;
    };
    float pitch = std::clamp(p.cameraPitchDeg, 0.f, 80.f) * kDeg;
    for (;;) {
        build(pitch);
        bool ok = true;
        for (const float sx : {0.f, v.W})
            for (const float sy : {0.f, v.H}) ok &= v.ray(sx, sy).z <= -0.3f;
        if (ok || pitch <= 0.f) break;
        pitch = std::max(0.f, pitch - 0.5f * kDeg);
    }
    return v;
}

}  // namespace sw::wallpaper::detail
