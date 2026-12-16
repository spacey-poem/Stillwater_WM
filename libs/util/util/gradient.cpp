// The original's renderBackground, line for line but for the byte order
// (RGBA here: the core imports R first; the original wrote BGRA).

#include "gradient.hpp"

#include <algorithm>
#include <cmath>

namespace stillwater::iface {

namespace {
struct Rgb {
    float r, g, b;
};

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float smoothstep(float e0, float e1, float x) {
    float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
Rgb mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
Rgb rgb(const float c[3]) { return {c[0], c[1], c[2]}; }

// Cheap per-pixel hash in [0,1): dither for the gradient, which bands
// visibly in 8 bits across a dark, nearly flat range like this one.
float hashNoise(uint32_t x, uint32_t y) {
    uint32_t h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xffffu) / 65536.0f;
}

void putPremul(uint8_t *p, Rgb c, float a) {
    a = clamp01(a);
    p[0] = static_cast<uint8_t>(std::clamp(c.r * a + 0.5f, 0.0f, 255.0f));
    p[1] = static_cast<uint8_t>(std::clamp(c.g * a + 0.5f, 0.0f, 255.0f));
    p[2] = static_cast<uint8_t>(std::clamp(c.b * a + 0.5f, 0.0f, 255.0f));
    p[3] = static_cast<uint8_t>(a * 255.0f + 0.5f);
}
}  // namespace

std::vector<uint8_t> renderGradient(const SplashPalette &p, int w, int h) {
    w = std::max(1, w);
    h = std::max(1, h);
    const Rgb base = rgb(p.base);
    const Rgb stops[3] = {mix(base, rgb(p.sweep[0]), p.strength), mix(base, rgb(p.sweep[1]), p.strength * 0.8f),
                          mix(base, rgb(p.sweep[2]), p.strength * 0.6f)};
    // Unit vector along the top-left -> bottom-right diagonal, so the
    // gradient runs corner to corner whatever the aspect ratio.
    const float len = std::sqrt(float(w) * w + float(h) * h);
    const float ux = w / len, uy = h / len;
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        const float shade = 1.0f - p.shade * smoothstep(0.0f, 1.0f, float(y) / h);
        for (int x = 0; x < w; ++x) {
            float t = smoothstep(0.0f, 1.0f, (x * ux + y * uy) / len);
            Rgb c = t < 0.5f ? mix(stops[0], stops[1], t * 2.0f) : mix(stops[1], stops[2], (t - 0.5f) * 2.0f);
            float n = hashNoise(x, y) - 0.5f;
            c = {c.r * shade + n, c.g * shade + n, c.b * shade + n};
            putPremul(&px[(static_cast<size_t>(y) * w + x) * 4], c, 1.0f);
        }
    }
    return px;
}

int backdropShadowReach(int w, int h) {
    const float minDim = static_cast<float>(std::min(std::max(1, w), std::max(1, h)));
    const float sigmaAmb = std::max(1.0f, minDim * 0.028f);
    return std::max(1, static_cast<int>(std::ceil(3.5f * sigmaAmb)));
}

std::vector<uint8_t> renderBackdropShadowRect(int w, int h, int sx, int sy, int sw, int sh) {
    w = std::max(1, w);
    h = std::max(1, h);
    sw = std::max(1, sw);
    sh = std::max(1, sh);
    constexpr float kInvSqrt2 = 0.70710678f;
    const float minDim = static_cast<float>(std::min(w, h));
    // Two-lobe separable erfc inset shadow: a tighter top-lit key shadow
    // plus a wider soft ambient wrap, free of corner cutouts or hard cutoffs.
    const float sigmaKeyTop = std::max(1.0f, minDim * 0.015f);
    const float sigmaKeySide = std::max(1.0f, minDim * 0.012f);
    const float sigmaKeyBot = std::max(1.0f, minDim * 0.010f);
    const float sigmaAmb = std::max(1.0f, minDim * 0.028f);
    const float topOffset = minDim * 0.004f;

    auto edgeT = [&](float d, float sigma, float strength) {
        const float penumbra = 0.5f * std::erfc(d * kInvSqrt2 / sigma);
        return 1.0f - strength * penumbra;
    };

    std::vector<float> tx(static_cast<size_t>(sw));
    for (int i = 0; i < sw; ++i) {
        const int x = sx + i;
        const float dl = x + 0.5f;
        const float dr = w - x - 0.5f;
        const float key = edgeT(dl, sigmaKeySide, 0.22f) * edgeT(dr, sigmaKeySide, 0.22f);
        const float amb = edgeT(dl, sigmaAmb, 0.16f) * edgeT(dr, sigmaAmb, 0.16f);
        tx[i] = key * amb;
    }

    std::vector<float> ty(static_cast<size_t>(sh));
    for (int j = 0; j < sh; ++j) {
        const int y = sy + j;
        const float dt = y + 0.5f;
        const float db = h - y - 0.5f;
        const float key = edgeT(dt - topOffset, sigmaKeyTop, 0.34f) * edgeT(db, sigmaKeyBot, 0.14f);
        const float amb = edgeT(dt, sigmaAmb, 0.16f) * edgeT(db, sigmaAmb, 0.16f);
        ty[j] = key * amb;
    }

    std::vector<uint8_t> px(static_cast<size_t>(sw) * sh * 4, 0);
    for (int j = 0; j < sh; ++j) {
        const float yT = ty[j];
        const int y = sy + j;
        uint8_t *row = &px[static_cast<size_t>(j) * sw * 4];
        for (int i = 0; i < sw; ++i) {
            const float a = clamp01(1.0f - tx[i] * yT);
            const float dither = hashNoise(sx + i, y) - 0.5f;
            row[i * 4 + 3] = static_cast<uint8_t>(std::clamp(a * 255.0f + dither, 0.0f, 255.0f));
        }
    }
    return px;
}

}  // namespace stillwater::iface
