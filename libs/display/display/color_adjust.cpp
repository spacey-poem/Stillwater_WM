#include "color_adjust.hpp"

#include <algorithm>
#include <cmath>

namespace stillwater::iface {

bool ColorAdjustment::isIdentity() const {
    return temperatureK == kNeutralTemperatureK && contrast == 1.f && gamma == 1.f && !invert;
}

namespace {
// Blackbody colour at `kelvin`, in [0,1] per channel: Tanner Helland's curve
// fit (the one gammastep/redshift-style tools use). Only ever evaluated at
// or below 6500 K, clear of the fit's seam at 6600 K.
void blackbodyRgb(double kelvin, double out[3]) {
    const double t = kelvin / 100.0;
    const double r = 255.0;
    const double g = 99.4708025861 * std::log(t) - 161.1195681661;
    const double b = t <= 19.0 ? 0.0 : 138.5177312231 * std::log(t - 10.0) - 305.0447927307;
    out[0] = std::clamp(r / 255.0, 0.0, 1.0);
    out[1] = std::clamp(g / 255.0, 0.0, 1.0);
    out[2] = std::clamp(b / 255.0, 0.0, 1.0);
}
}  // namespace

std::vector<uint16_t> colorAdjustmentRamp(const ColorAdjustment &adj, size_t size) {
    if (adj.isIdentity() || size < 2) return {};

    // Normalized against the neutral point itself, so 6500 K is exactly
    // (1,1,1) rather than the fit's slightly-off-white value there.
    double neutral[3], warm[3], whitepoint[3];
    blackbodyRgb(ColorAdjustment::kNeutralTemperatureK, neutral);
    blackbodyRgb(std::clamp(adj.temperatureK, ColorAdjustment::kMinTemperatureK, ColorAdjustment::kNeutralTemperatureK), warm);
    for (int c = 0; c < 3; ++c) whitepoint[c] = warm[c] / neutral[c];

    const double contrast = std::max(0.f, adj.contrast);
    const double invGamma = 1.0 / std::max(0.1f, adj.gamma);

    std::vector<uint16_t> ramp(size * 3);
    uint16_t *r = ramp.data(), *g = r + size, *b = g + size;
    for (size_t i = 0; i < size; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(size - 1);
        double y = std::clamp((x - 0.5) * contrast + 0.5, 0.0, 1.0);
        y = std::pow(y, invGamma);
        // Before the white point, so night light still warms an inverted
        // screen instead of turning into a blue shift.
        if (adj.invert) y = 1.0 - y;
        r[i] = static_cast<uint16_t>(std::lround(y * whitepoint[0] * 65535.0));
        g[i] = static_cast<uint16_t>(std::lround(y * whitepoint[1] * 65535.0));
        b[i] = static_cast<uint16_t>(std::lround(y * whitepoint[2] * 65535.0));
    }
    return ramp;
}

}  // namespace stillwater::iface
