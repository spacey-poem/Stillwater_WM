// The energy service's state and "DO energy history" answer as the daemon sends them.
#undef NDEBUG  // the asserts run the code under test; keep them in Release
#include "settingsd_client.hpp"

#include <cassert>
#include <cstdio>

int main() {
    using namespace settings;
    const std::string state = R"({"available":true,"status":"ok","trackingEnabled":true,"trackingActive":true,"powerSaver":false,
        "onBattery":true,"screenOn":true,"batteryWatts":7.25,"appsWatts":2.5,"unattributedCpuWatts":0.4,"screenWatts":1.2,
        "devicesWatts":3.1,"remainingHours":5.5,"projectedHours":7,"averageWatts":6.9,"sessionHours":1.25,
        "apps":[{"key":"firefox","name":"Firefox","iconName":"firefox","watts":1.9,"cpuWatts":1.5,"gpuWatts":0.4,"processCount":12}],
        "sessionApps":[{"key":"_screen","name":"Screen","iconName":"","energyWh":1.4,"share":0.31}],
        "model":{"mode":"manual","screenModelled":true,"samples":42,"rmsError":0.31,"learnedRegulator":1.27,
          "regulatorSd":0.04,"manualRegulator":1.3,"manualScreenPerPercent":0.012,"manualPanel":0.8,"manualBaseline":2.1,
          "configPath":"/x/energy.json"}})";
    EnergyState e;
    assert(parseEnergyState(state, e));
    assert(e.connected && e.available && e.trackingActive && e.onBattery && e.screenModelled);
    assert(e.model.mode == "manual" && e.model.samples == 42 && e.model.learnedRegulator == 1.27);
    assert(e.model.manualScreenPerPercent == 0.012 && e.model.manualBaseline == 2.1 && e.model.configPath == "/x/energy.json");
    assert(e.batteryWatts == 7.25 && e.devicesWatts == 3.1 && e.remainingHours == 5.5);
    assert(e.apps.size() == 1 && e.apps[0].processCount == 12 && e.apps[0].gpuWatts == 0.4);
    assert(e.sessionApps.size() == 1 && e.sessionApps[0].key == "_screen" && e.sessionApps[0].share == 0.31);

    std::vector<EnergyBin> bins;
    assert(parseEnergyHistory(R"([{"t":1700000000000,"minutes":0,"battery":0,"apps":0,"unattributed":0,"screen":0,"devices":0},
        {"t":1700000900000,"minutes":15,"battery":6.5,"apps":2,"unattributed":0.5,"screen":1,"devices":3}])", bins));
    assert(bins.size() == 2 && bins[0].minutes == 0 && bins[1].minutes == 15 && bins[1].devices == 3);
    assert(!parseEnergyHistory("{}", bins) && bins.size() == 2);  // a bad answer keeps the last
    std::puts("energy ok");
}
