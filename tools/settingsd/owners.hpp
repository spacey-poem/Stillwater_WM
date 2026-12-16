// What a process is charged to, for the per-app energy and data figures
// (the shell's EnergyMonitor::ownerFor): the nearest ancestor that owns a
// window is the app (a browser's network service counts under the browser);
// a process tree with several app_ids (PWAs in one browser) counts as the
// browser's executable; anything windowless is its executable (a script:
// the script's name), and a pid without an exe is the kernel.
//
// Not thread-safe: each thread keeps its own.
#pragma once

#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace settingsd {

struct Owner {
    std::string key, name, appId, iconName;
};

using WindowApps = std::map<int, std::vector<std::string>>;

class Owners {
public:
    Owner forPid(int pid, const std::string &exe, const WindowApps &windows, std::map<int, int> &ppidCache);
    // Name and icon from the app's .desktop file (cached).
    void describe(const std::string &appId, std::string &name, std::string &icon);

    static std::string friendlyName(const std::string &exeBase);

private:
    struct Desc {
        std::string name, icon;
    };
    void index();
    std::unordered_map<std::string, Desc> byId_;     // lower-case desktop id (no .desktop)
    std::unordered_map<std::string, Desc> byClass_;  // lower-case StartupWMClass
    bool indexed_ = false;
};

}  // namespace settingsd
