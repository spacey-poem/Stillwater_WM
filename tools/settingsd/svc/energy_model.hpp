// The fitted relation between what RAPL sees and what the battery pays (the
// shell's EnergyModel, same file and same numbers):
//
//     battery W ≈ regulator * package W
//                 + panelOn * (panel + screenPerPercent * brightness%)
//                 + baseline
//
// "learn" fits it online by recursive least squares with forgetting (0.998
// per minute: an observation's weight halves in about 6 h), one observation
// per minute on battery; "manual" uses the values set in Settings. Both,
// and the fit's state, live in ~/.config/myshell/energy.json.
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace settingsd {

class EnergyModel {
public:
    static constexpr int N = 4;  // regulator, screenPerPercent, panel, baseline
    using Vec = std::array<double, N>;
    using Mat = std::array<Vec, N>;

    explicit EnergyModel(std::string path);

    bool learning() const { return mode_ != "manual"; }
    const std::string &mode() const { return mode_; }
    double regulator() const { return learning() ? theta_[0] : manual_[0]; }
    double screenPerPercent() const { return learning() ? theta_[1] : manual_[1]; }
    double panel() const { return learning() ? theta_[2] : manual_[2]; }
    double baseline() const { return learning() ? theta_[3] : manual_[3]; }
    double sd(int i) const;
    int samples() const { return samples_; }
    double rmsError() const;
    bool screenModelled() const;
    const Vec &learned() const { return theta_; }
    const Vec &manual() const { return manual_; }
    const std::string &path() const { return path_; }

    double screenWatts(bool screenOn, double brightness) const;
    double predict(double packageW, bool screenOn, double brightness) const;

    // One minute's averages on battery; false when rejected as an outlier.
    bool observe(double packageW, double panelOn, double litBrightness, double batteryW);

    void setMode(const std::string &mode);
    void setManual(double regulator, double screenPerPercent, double panel, double baseline);
    void adoptLearned();
    void resetLearning();

    // Re-reads the file when someone else wrote it since (the old shell's
    // Settings page); true when it did.
    bool reloadIfChanged();
    std::string json() const;  // the state for "energy"'s model object

    static Vec priorTheta();
    static Mat priorCovariance();

private:
    void load();
    void save();

    std::string path_;
    std::string mode_ = "learn";
    Vec theta_ = priorTheta();
    Mat P_ = priorCovariance();
    Vec manual_ = priorTheta();
    int samples_ = 0;
    double meanSqError_ = 0;
    int64_t mtime_ = -1;
    bool persist_ = true;
};

}  // namespace settingsd
