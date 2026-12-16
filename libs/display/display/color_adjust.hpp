#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace stillwater::iface {

// Settings > Display's colour adjustment (settings-v1 set_color_adjustment,
// the original's color_adjust.cpp): per-channel curves only, so it fits the
// display's hardware gamma LUT (host outputGamma) and costs nothing a frame.
struct ColorAdjustment {
    static constexpr uint32_t kMinTemperatureK = 1000;
    static constexpr uint32_t kNeutralTemperatureK = 6500;

    uint32_t temperatureK = kNeutralTemperatureK;
    float contrast = 1.f;  // around mid-grey
    float gamma = 1.f;     // above 1 lifts shadows
    bool invert = false;

    bool isIdentity() const;
};

// r, g, b of `size` entries each (0..65535), in that order; empty when
// identity (the LUT goes back to bypass).
std::vector<uint16_t> colorAdjustmentRamp(const ColorAdjustment &adj, size_t size);

}  // namespace stillwater::iface
