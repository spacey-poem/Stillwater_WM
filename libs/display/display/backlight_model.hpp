#pragma once

#include <string>
#include <vector>

namespace stillwater::iface {

// The user's backlight calibration (AdaptiveBrightness): points tuned by eye
// with the crossfade test, each a normal level, the boosted level wanted with
// it, and the shroud opacity that held bright things still across the swap.
// Levels are fractions of the panel's maximum.
//
// From them, one brightness setting (normal) drives everything:
//   - boosted(normal): the points' own boosted levels, interpolated in
//     log-log between them; past either end, the end point's ratio.
//   - shroudAlpha(normal, boosted): from a fitted model of the panel's light,
//     E(x) = (x - floor)^gamma. A shroud cancels a boost when its
//     transmission (1 - alpha)^2.2 equals E(normal) / E(boosted), so each
//     point says something about gamma and floor; fit() finds the pair that
//     reproduces the chosen opacities best (least squares over the points;
//     floor only with two or more points).
struct BacklightPoint {
    double normal = 0.0;
    double boosted = 0.0;
    double alpha = 0.0;
};

class BacklightModel {
public:
    // "n:b:a;n:b:a" ("" or "-" = none). Out-of-range values are clamped,
    // points sorted by normal, and one replacing another at (nearly) the same
    // normal level wins.
    static std::vector<BacklightPoint> parse(const std::string &text);
    static std::string format(const std::vector<BacklightPoint> &points);

    void setPoints(std::vector<BacklightPoint> points);
    const std::vector<BacklightPoint> &points() const { return points_; }
    bool empty() const { return points_.empty(); }
    // A point gives a boost (boosted above normal) and an opacity to fit.
    bool canFitShroud() const { return fitted_; }

    double boosted(double normal) const;
    // The fitted opacity for that pair (0..0.6); -1 without a fit.
    double shroudAlpha(double normal, double boosted) const;

    double gamma() const { return gamma_; }
    double floor() const { return floor_; }
    // Root-mean-square difference between the fitted and the chosen
    // opacities over the points.
    double rms() const { return rms_; }

private:
    void fit();

    std::vector<BacklightPoint> points_;
    bool fitted_ = false;
    double gamma_ = 1.0;
    double floor_ = 0.0;
    double rms_ = 0.0;
};

}  // namespace stillwater::iface
