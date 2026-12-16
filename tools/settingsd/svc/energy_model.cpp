#include "svc/energy_model.hpp"
#include "jsonw.hpp"
#include "util.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cmath>

namespace settingsd {

namespace {
constexpr double kForgetting = 0.998;
constexpr double kErrorAlpha = 0.05;
constexpr double kOutlierW = 5.0;
constexpr double kMin[4] = {1.0, 0.0, 0.0, 0.0};
constexpr double kMax[4] = {1.8, 0.08, 4.0, 8.0};
}  // namespace

EnergyModel::Vec EnergyModel::priorTheta() {
    // Measured 2026-10-03 against BAT0: battery ≈ 1.2 * package + 2.1 W at
    // 21 % brightness, most of the 2.1 W the screen (see the shell's notes).
    return {1.2, 0.015, 0.9, 0.9};
}

EnergyModel::Mat EnergyModel::priorCovariance() {
    return {{{0.04, 0, 0, 0}, {0, 0.0004, 0, 0}, {0, 0, 0.36, 0}, {0, 0, 0, 0.64}}};
}

EnergyModel::EnergyModel(std::string path) : path_(std::move(path)) {
    persist_ = !path_.empty();
    load();
}

double EnergyModel::sd(int i) const { return std::sqrt(std::max(0.0, P_[i][i])); }
double EnergyModel::rmsError() const { return std::sqrt(meanSqError_); }

bool EnergyModel::screenModelled() const {
    if (!learning()) return panel() > 0 || screenPerPercent() > 0;
    // The panel term tightens only once the fit has seen the screen dark.
    return samples_ >= 60 && sd(2) < 0.6 * std::sqrt(priorCovariance()[2][2]);
}

double EnergyModel::screenWatts(bool screenOn, double brightness) const {
    return screenOn ? panel() + screenPerPercent() * std::max(0.0, brightness) : 0.0;
}

double EnergyModel::predict(double packageW, bool screenOn, double brightness) const {
    return regulator() * packageW + screenWatts(screenOn, brightness) + baseline();
}

bool EnergyModel::observe(double packageW, double panelOn, double litBrightness, double batteryW) {
    reloadIfChanged();
    const Vec x = {packageW, std::max(0.0, litBrightness), std::clamp(panelOn, 0.0, 1.0), 1.0};
    double fit = 0;
    for (int i = 0; i < N; ++i) fit += theta_[i] * x[i];
    const double err = batteryW - fit;
    if (std::abs(err) > kOutlierW) return false;

    meanSqError_ = samples_ == 0 ? err * err : (1 - kErrorAlpha) * meanSqError_ + kErrorAlpha * err * err;

    // k = P x / (λ + xᵀ P x);  θ += k e;  P = (P - k xᵀ P) / λ
    Vec Px{};
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j) Px[i] += P_[i][j] * x[j];
    double denom = kForgetting;
    for (int i = 0; i < N; ++i) denom += x[i] * Px[i];
    Vec k{};
    for (int i = 0; i < N; ++i) k[i] = Px[i] / denom;
    for (int i = 0; i < N; ++i) theta_[i] = std::clamp(theta_[i] + k[i] * err, kMin[i], kMax[i]);
    Mat P{};
    for (int i = 0; i < N; ++i)
        for (int j = 0; j < N; ++j) P[i][j] = (P_[i][j] - k[i] * Px[j]) / kForgetting;
    // An unexcited direction would grow by 1/λ a minute without bound: cap
    // each variance at the prior's.
    const Mat prior = priorCovariance();
    for (int i = 0; i < N; ++i) {
        if (P[i][i] > prior[i][i]) {
            const double s = std::sqrt(prior[i][i] / P[i][i]);
            for (int j = 0; j < N; ++j) {
                P[i][j] *= s;
                P[j][i] *= s;
            }
        }
    }
    for (int i = 0; i < N; ++i)
        for (int j = i + 1; j < N; ++j) P[i][j] = P[j][i] = (P[i][j] + P[j][i]) / 2;
    P_ = P;
    ++samples_;
    save();
    return true;
}

void EnergyModel::setMode(const std::string &mode) {
    reloadIfChanged();
    const std::string m = mode == "manual" ? "manual" : "learn";
    if (m == mode_) return;
    mode_ = m;
    save();
}

void EnergyModel::setManual(double r, double s, double p, double b) {
    reloadIfChanged();
    manual_ = {std::clamp(r, kMin[0], kMax[0]), std::clamp(s, kMin[1], kMax[1]), std::clamp(p, kMin[2], kMax[2]),
               std::clamp(b, kMin[3], kMax[3])};
    save();
}

void EnergyModel::adoptLearned() {
    reloadIfChanged();
    manual_ = theta_;
    mode_ = "manual";
    save();
}

void EnergyModel::resetLearning() {
    theta_ = priorTheta();
    P_ = priorCovariance();
    samples_ = 0;
    meanSqError_ = 0;
    save();
}

bool EnergyModel::reloadIfChanged() {
    if (!persist_) return false;
    const int64_t m = mtimeNs(path_);
    if (m == mtime_) return false;
    load();
    return true;
}

void EnergyModel::load() {
    mtime_ = persist_ ? mtimeNs(path_) : -1;
    std::string text;
    if (!persist_ || !readFile(path_, text)) return;
    const stillwater::json::Value root = stillwater::json::parse(text);
    if (!root.isObject()) return;
    mode_ = root.str("mode") == "manual" ? "manual" : "learn";
    if (const auto *m = root.get("manual"); m && m->isObject()) {
        manual_ = {m->num("regulator", manual_[0]), m->num("screenPerPercent", manual_[1]), m->num("panel", manual_[2]),
                   m->num("baseline", manual_[3])};
        for (int i = 0; i < N; ++i) manual_[i] = std::clamp(manual_[i], kMin[i], kMax[i]);
    }
    const auto *l = root.get("learned");
    if (!l || !l->isObject()) return;
    const auto *th = l->get("theta");
    // A 3-term file from before the panel term doesn't map: keep the prior.
    if (!th || !th->isArray() || th->a.size() != N) return;
    for (int i = 0; i < N; ++i) theta_[i] = std::clamp(th->a[i].kind == stillwater::json::Value::Number ? th->a[i].n : theta_[i], kMin[i], kMax[i]);
    if (const auto *cov = l->get("covariance"); cov && cov->isArray() && cov->a.size() == N) {
        for (int i = 0; i < N; ++i) {
            const auto &row = cov->a[i];
            if (!row.isArray() || row.a.size() != N) continue;
            for (int j = 0; j < N; ++j)
                if (row.a[j].kind == stillwater::json::Value::Number) P_[i][j] = row.a[j].n;
        }
    }
    samples_ = int(l->num("samples"));
    meanSqError_ = l->num("meanSquareError");
}

void EnergyModel::save() {
    if (!persist_) return;
    JsonW j;
    j.beginObj().str("mode", mode_);
    j.beginObj("manual").num("regulator", manual_[0]).num("screenPerPercent", manual_[1]).num("panel", manual_[2])
        .num("baseline", manual_[3]).endObj();
    j.beginObj("learned").beginArr("theta");
    for (double v : theta_) j.num(v);
    j.endArr().beginArr("covariance");
    for (const Vec &row : P_) {
        j.beginArr();
        for (double v : row) j.num(v);
        j.endArr();
    }
    j.endArr().num("samples", samples_).num("meanSquareError", meanSqError_).str("updated", isoNow()).endObj().endObj();
    if (writeAtomic(path_, j.done() + "\n")) mtime_ = mtimeNs(path_);
}

std::string EnergyModel::json() const {
    JsonW j;
    j.beginObj().str("mode", mode_).num("regulator", regulator()).num("screenPerPercent", screenPerPercent())
        .num("panel", panel()).num("baseline", baseline())
        .num("learnedRegulator", theta_[0]).num("learnedScreenPerPercent", theta_[1]).num("learnedPanel", theta_[2])
        .num("learnedBaseline", theta_[3])
        .num("regulatorSd", sd(0)).num("screenSd", sd(1)).num("panelSd", sd(2)).num("baselineSd", sd(3))
        .num("samples", samples_).num("rmsError", rmsError()).boolean("screenModelled", screenModelled())
        .num("manualRegulator", manual_[0]).num("manualScreenPerPercent", manual_[1]).num("manualPanel", manual_[2])
        .num("manualBaseline", manual_[3]).str("configPath", path_).endObj();
    return j.done();
}

}  // namespace settingsd
