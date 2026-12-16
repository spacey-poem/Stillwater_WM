#include "display/backlight_model.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace stillwater::iface {

namespace {

constexpr double kMinLevel = 0.001;
constexpr double kMaxAlpha = 0.6;
// Points this close in normal level are the same point.
constexpr double kSameNormal = 0.005;

} // namespace

std::vector<BacklightPoint> BacklightModel::parse(const std::string &text) {
    std::vector<BacklightPoint> out;
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item, ';')) {
        double n = 0, b = 0, a = 0;
        if (std::sscanf(item.c_str(), "%lf:%lf:%lf", &n, &b, &a) != 3) continue;
        BacklightPoint p{ std::clamp(n, kMinLevel, 1.0), std::clamp(b, kMinLevel, 1.0), std::clamp(a, 0.0, kMaxAlpha) };
        auto same = std::find_if(out.begin(), out.end(),
                                 [&](const BacklightPoint &q) { return std::fabs(q.normal - p.normal) < kSameNormal; });
        if (same != out.end()) *same = p;
        else out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](const auto &x, const auto &y) { return x.normal < y.normal; });
    return out;
}

std::string BacklightModel::format(const std::vector<BacklightPoint> &points) {
    if (points.empty()) return "-";
    std::string s;
    char buf[64];
    for (const auto &p : points) {
        std::snprintf(buf, sizeof(buf), "%s%.4f:%.4f:%.3f", s.empty() ? "" : ";", p.normal, p.boosted, p.alpha);
        s += buf;
    }
    return s;
}

void BacklightModel::setPoints(std::vector<BacklightPoint> points) {
    points_ = std::move(points);
    fit();
}

double BacklightModel::boosted(double normal) const {
    if (points_.empty()) return normal;
    normal = std::max(normal, kMinLevel);
    // log(boosted / normal) against log(normal): a constant ratio past the
    // ends, straight lines between points.
    auto ratioAt = [](const BacklightPoint &p) { return std::log(p.boosted / p.normal); };
    double r;
    if (normal <= points_.front().normal) {
        r = ratioAt(points_.front());
    } else if (normal >= points_.back().normal) {
        r = ratioAt(points_.back());
    } else {
        size_t i = 1;
        while (i < points_.size() && points_[i].normal < normal) ++i;
        const auto &p0 = points_[i - 1], &p1 = points_[i];
        const double u = (std::log(normal) - std::log(p0.normal)) / (std::log(p1.normal) - std::log(p0.normal));
        r = ratioAt(p0) + (ratioAt(p1) - ratioAt(p0)) * u;
    }
    return std::clamp(normal * std::exp(r), kMinLevel, 1.0);
}

double BacklightModel::shroudAlpha(double normal, double boosted) const {
    if (!fitted_) return -1.0;
    if (boosted <= normal) return 0.0;
    const double n = normal - floor_, b = boosted - floor_;
    if (n <= 0.0 || b <= 0.0) return kMaxAlpha;
    const double t = std::pow(n / b, gamma_);              // linear-light transmission
    return std::clamp(1.0 - std::pow(t, 1.0 / 2.2), 0.0, kMaxAlpha);
}

void BacklightModel::fit() {
    fitted_ = false;
    gamma_ = 1.0;
    floor_ = 0.0;
    rms_ = 0.0;
    std::vector<BacklightPoint> usable;
    for (const auto &p : points_) {
        if (p.boosted > p.normal * 1.001 && p.alpha > 0.0005) usable.push_back(p);
    }
    if (usable.empty()) return;

    // For a floor f: y = 2.2 ln(1 - alpha) = gamma * ln((n - f) / (b - f)) = gamma * z,
    // so gamma is a one-line least squares; f by search. One point can't
    // tell the two apart, so it only fits gamma.
    double minNormal = 1.0;
    for (const auto &p : usable) minNormal = std::min(minNormal, p.normal);
    const int steps = usable.size() >= 2 ? 60 : 0;
    double bestErr = 1e9;
    for (int k = 0; k <= steps; ++k) {
        const double f = steps ? 0.9 * minNormal * k / steps : 0.0;
        double syz = 0, szz = 0;
        for (const auto &p : usable) {
            const double y = 2.2 * std::log(1.0 - p.alpha);
            const double z = std::log((p.normal - f) / (p.boosted - f));
            syz += y * z;
            szz += z * z;
        }
        if (szz <= 0.0) continue;
        const double g = std::clamp(syz / szz, 0.2, 5.0);
        double err = 0;
        for (const auto &p : usable) {
            const double a = 1.0 - std::pow((p.normal - f) / (p.boosted - f), g / 2.2);
            err += (a - p.alpha) * (a - p.alpha);
        }
        err = std::sqrt(err / usable.size());
        if (err < bestErr) {
            bestErr = err;
            gamma_ = g;
            floor_ = f;
        }
    }
    rms_ = bestErr;
    fitted_ = bestErr < 1e8;
}

}  // namespace stillwater::iface
