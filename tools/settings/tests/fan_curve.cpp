// The Cooling page's steps editor and the fan state as the daemon sends it.
#undef NDEBUG  // the asserts run the code under test; keep them in Release
#include "fan_curve.hpp"
#include "settingsd_client.hpp"

#include <cassert>
#include <cstdio>

int main() {
    using namespace settings;
    // Curve arrives as a JSON string property (myshell-fand json.dumps it).
    const std::string state = R"({"available":true,"live":true,"props":{"Mode":"custom","FanStep":1,"CpuStep":-1,
        "Thermald":"stopped","CpuLimitError":"","Temperature":61.4,
        "Curve":"{\"fan\": [{\"temp\": 0.0, \"rpm\": 0.0}, {\"temp\": 55.0, \"rpm\": 2500.0}], \"cpu\": [{\"temp\": 0.0, \"watts\": 0.0}], \"hysteresis\": 4.0, \"release\": true}"}})";
    FanState st;
    assert(parseFanState(state, st));
    assert(st.connected && st.available && st.mode == "custom" && st.fanStep == 1 && st.cpuStep == -1 && st.thermald == "stopped");

    FanCurve c;
    assert(parseFanCurve(st.curveJson, c));
    assert(c.fan.size() == 2 && c.fan[1].temp == 55 && c.fan[1].value == 2500 && c.cpu.size() == 1 && c.release);

    // The round trip the daemon accepts.
    FanCurve back;
    assert(parseFanCurve(fanCurveJson(c), back) && back == c);

    // Temperatures stay rising, inside 30–79, the first fixed at 0.
    assert(!fanStepTemp(c, false, 0, 5));
    assert(fanAddStep(c, false, 15) && c.fan.size() == 3 && c.fan[2].temp == 59 && c.fan[2].value == 4000);
    assert(fanStepTemp(c, false, 1, 10) && c.fan[1].temp == 58);  // stops under the next step
    assert(!fanStepTemp(c, false, 1, 1));
    assert(fanStepTemp(c, false, 2, 100) && c.fan[2].temp == 79);
    assert(fanStepTemp(c, false, 1, -100) && c.fan[1].temp == 30);

    // rpm by 250 within 0–8000; watts with 0 = no limit above the ceiling.
    assert(fanStepValue(c, false, 0, -1, 15) == false && c.fan[0].value == 0);
    assert(fanStepValue(c, false, 2, 100, 15) && c.fan[2].value == 8000);
    assert(fanStepValue(c, true, 0, -1, 15) && c.cpu[0].value == 15);
    assert(fanStepValue(c, true, 0, +1, 15) && c.cpu[0].value == 0);
    c.cpu[0].value = 4;
    assert(!fanStepValue(c, true, 0, -1, 15));

    // Removing the first step makes the next one start at 0; one step always stays.
    assert(fanRemoveStep(c, false, 0) && c.fan.front().temp == 0 && c.fan.size() == 2);
    assert(fanRemoveStep(c, false, 1) && !fanRemoveStep(c, false, 0));
    for (int i = 0; i < 10; ++i) fanAddStep(c, false, 15);
    assert(int(c.fan.size()) <= kFanMaxSteps);

    std::vector<FanStep> s{{0, 0}, {60, 2000}, {70, 4000}};
    assert(fanRangeText(s, 0) == "Below 60 °C" && fanRangeText(s, 1) == "60–70 °C" && fanRangeText(s, 2) == "From 70 °C");
    assert(fanRangeText({{0, 0}}, 0) == "Always");
    assert(fanValueText(true, 0) == "No limit" && fanValueText(false, 0) == "Off" && fanValueText(false, 2500) == "2500 rpm");
    std::puts("fan curve ok");
}
