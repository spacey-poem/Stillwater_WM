// The Cooling page's steps (myshell-fand's Curve): what CoolingPage.qml kept
// as `draft`/`base` and edited with its helpers, as plain data. The daemon
// validates the same rules (validate_curve in the MyShell repo's
// system/fan/myshell-fand); these keep the editor inside them.
#pragma once

#include <string>
#include <vector>

namespace settings {

struct FanStep {
    int temp = 0;   // from this temperature up (the first step: 0)
    int value = 0;  // rpm for the fan list, watts for the cpu list (0: off / no limit)
    bool operator==(const FanStep &) const = default;
};

struct FanCurve {
    std::vector<FanStep> fan, cpu;
    int hysteresis = 4;
    bool release = true;
    bool operator==(const FanCurve &) const = default;

    std::vector<FanStep> &list(bool cpuList) { return cpuList ? cpu : fan; }
    const std::vector<FanStep> &list(bool cpuList) const { return cpuList ? cpu : fan; }
};

inline constexpr int kFanMaxSteps = 8;
inline constexpr int kFanTempMin = 30, kFanTempMax = 79;  // a step's start; the daemon's TEMP_LIMIT is 80
inline constexpr int kFanRpmMax = 8000, kFanRpmStep = 250;
inline constexpr int kFanWattsMin = 4;

// The daemon's JSON → a curve (values rounded, as the QML's normalized()).
// False when there is no usable curve.
bool parseFanCurve(const std::string &json, FanCurve &out);
// For DO fan curve <json>.
std::string fanCurveJson(const FanCurve &c);

// Editing (each keeps the daemon's rules; false when nothing changed).
// `maxWatts` is the firmware's sustained limit (Pl1Default), the cpu ceiling.
bool fanStepTemp(FanCurve &c, bool cpuList, int i, int delta);
bool fanStepValue(FanCurve &c, bool cpuList, int i, int delta, int maxWatts);
bool fanAddStep(FanCurve &c, bool cpuList, int maxWatts);
bool fanRemoveStep(FanCurve &c, bool cpuList, int i);

// "Below 60 °C", "60–70 °C", "From 70 °C", "Always".
std::string fanRangeText(const std::vector<FanStep> &steps, int i);
// "2500 rpm" / "Off", "12 W" / "No limit".
std::string fanValueText(bool cpuList, int value);

}  // namespace settings
