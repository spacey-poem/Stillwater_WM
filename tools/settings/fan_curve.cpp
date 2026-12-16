#include "fan_curve.hpp"

#include "util/json.hpp"

#include <algorithm>
#include <cmath>

namespace settings {

namespace {

bool parseSteps(const stillwater::json::Value *v, const char *key, std::vector<FanStep> &out) {
    if (!v || !v->isArray() || v->a.empty()) return false;
    out.clear();
    for (const auto &s : v->a) {
        if (!s.isObject()) return false;
        out.push_back({int(std::lround(s.num("temp"))), int(std::lround(s.num(key)))});
    }
    out.front().temp = 0;
    return true;
}

void writeSteps(std::string &j, const char *name, const char *key, const std::vector<FanStep> &steps) {
    j += '"'; j += name; j += "\":[";
    for (size_t i = 0; i < steps.size(); ++i) {
        if (i) j += ',';
        j += "{\"temp\":" + std::to_string(steps[i].temp) + ",\"" + key + "\":" + std::to_string(steps[i].value) + "}";
    }
    j += ']';
}

}  // namespace

bool parseFanCurve(const std::string &json, FanCurve &out) {
    const auto root = stillwater::json::parse(json);
    if (!root.isObject()) return false;
    FanCurve c;
    if (!parseSteps(root.get("fan"), "rpm", c.fan) || !parseSteps(root.get("cpu"), "watts", c.cpu)) return false;
    c.hysteresis = std::clamp(int(std::lround(root.num("hysteresis", 4))), 1, 10);
    const auto *rel = root.get("release");
    c.release = rel && rel->kind == stillwater::json::Value::Bool ? rel->b : true;
    out = std::move(c);
    return true;
}

std::string fanCurveJson(const FanCurve &c) {
    std::string j = "{";
    writeSteps(j, "fan", "rpm", c.fan);
    j += ',';
    writeSteps(j, "cpu", "watts", c.cpu);
    j += ",\"hysteresis\":" + std::to_string(c.hysteresis) + ",\"release\":" + (c.release ? "true" : "false") + "}";
    return j;
}

bool fanStepTemp(FanCurve &c, bool cpuList, int i, int delta) {
    auto &s = c.list(cpuList);
    if (i <= 0 || i >= int(s.size())) return false;  // the first step always starts at 0
    const int lo = std::max(kFanTempMin, s[i - 1].temp + 1);
    const int hi = i + 1 < int(s.size()) ? s[i + 1].temp - 1 : kFanTempMax;
    const int t = std::clamp(s[i].temp + delta, lo, hi);
    if (t == s[i].temp) return false;
    s[i].temp = t;
    return true;
}

bool fanStepValue(FanCurve &c, bool cpuList, int i, int delta, int maxWatts) {
    auto &s = c.list(cpuList);
    if (i < 0 || i >= int(s.size()) || !delta) return false;
    int v = s[i].value;
    if (!cpuList) {
        v = std::clamp(v + delta * kFanRpmStep, 0, kFanRpmMax);
    } else {
        // 0 is "no limit", above the ceiling: up from the ceiling turns it off, down from off lands on it.
        const int top = std::max(kFanWattsMin, maxWatts);
        if (v == 0) v = delta < 0 ? top : 0;
        else if (v + delta > top) v = 0;
        else v = std::max(kFanWattsMin, v + delta);
    }
    if (v == s[i].value) return false;
    s[i].value = v;
    return true;
}

bool fanAddStep(FanCurve &c, bool cpuList, int maxWatts) {
    auto &s = c.list(cpuList);
    if (s.empty() || int(s.size()) >= kFanMaxSteps) return false;
    const FanStep last = s.back();
    const int t = std::min(kFanTempMax, std::max(last.temp + 4, s.size() > 1 ? last.temp + 4 : 60));
    if (t <= last.temp) return false;
    FanStep n{t, 0};
    if (!cpuList) n.value = std::min(kFanRpmMax, last.value + 1500);
    else n.value = last.value > 0 ? std::max(kFanWattsMin, last.value - 2) : std::max(kFanWattsMin, maxWatts - 4);
    s.push_back(n);
    return true;
}

bool fanRemoveStep(FanCurve &c, bool cpuList, int i) {
    auto &s = c.list(cpuList);
    if (s.size() <= 1 || i < 0 || i >= int(s.size())) return false;
    s.erase(s.begin() + i);
    s.front().temp = 0;
    return true;
}

std::string fanRangeText(const std::vector<FanStep> &s, int i) {
    if (i < 0 || i >= int(s.size())) return {};
    const bool hasNext = i + 1 < int(s.size());
    const std::string next = hasNext ? std::to_string(s[i + 1].temp) : std::string();
    if (i == 0) return hasNext ? "Below " + next + " °C" : "Always";
    return hasNext ? std::to_string(s[i].temp) + "–" + next + " °C" : "From " + std::to_string(s[i].temp) + " °C";
}

std::string fanValueText(bool cpuList, int v) {
    if (cpuList) return v > 0 ? std::to_string(v) + " W" : "No limit";
    return v > 0 ? std::to_string(v) + " rpm" : "Off";
}

}  // namespace settings
