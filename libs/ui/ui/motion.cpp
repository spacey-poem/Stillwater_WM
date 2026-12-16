#include "ui/motion.hpp"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

float bezierSpline(const std::vector<float> &pts, float x) {
    x = std::clamp(x, 0.f, 1.f);
    if (pts.size() < 6) return x;
    float px = 0, py = 0;
    for (size_t i = 0; i + 5 < pts.size(); i += 6) {
        const float c1x = pts[i], c1y = pts[i + 1], c2x = pts[i + 2], c2y = pts[i + 3], ex = pts[i + 4], ey = pts[i + 5];
        if (x <= ex || i + 6 >= pts.size()) {
            // Solve x(t) = x on this segment (x is monotonic in t), then y(t).
            auto bx = [&](float t) {
                const float u = 1 - t;
                return u * u * u * px + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * ex;
            };
            float lo = 0, hi = 1, t = 0.5f;
            for (int k = 0; k < 24; ++k) {
                t = (lo + hi) / 2;
                if (bx(t) < x) lo = t;
                else hi = t;
            }
            const float u = 1 - t;
            return u * u * u * py + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * ey;
        }
        px = ex;
        py = ey;
    }
    return 1;
}

void Anim::set(float target, const Motion &m, bool firm, uint64_t nowMs) {
    if (target == to_ && (nowMs >= start_ + duration_ || duration_ == 0)) {
        from_ = to_;
        return;
    }
    if (target == to_) return;  // already on its way there
    from_ = at(nowMs);
    to_ = target;
    start_ = nowMs;
    duration_ = uint32_t(std::max(1, firm ? m.firmDuration : m.duration));
    curve_ = firm ? m.firmCurve : m.curve;
    omega_ = 0;
}

void Anim::setSpring(float target, float omega, uint64_t nowMs) {
    if (target == to_) return;
    from_ = at(nowMs);
    to_ = target;
    start_ = nowMs;
    omega_ = omega;
    duration_ = uint32_t(std::max(1.f, 8000.f / omega));  // 1-(1+8)e^-8 = 0.997
}

float Anim::at(uint64_t nowMs) const {
    if (duration_ == 0 || nowMs >= start_ + duration_) return to_;
    if (omega_ > 0) {
        const float wt = omega_ * float(nowMs - start_) / 1000.f;
        return from_ + (to_ - from_) * (1.f - (1.f + wt) * std::exp(-wt));
    }
    const float x = float(nowMs - start_) / float(duration_);
    return from_ + (to_ - from_) * bezierSpline(curve_, x);
}

}  // namespace stillwater::ui
