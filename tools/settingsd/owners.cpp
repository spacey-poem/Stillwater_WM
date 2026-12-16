#include "owners.hpp"
#include "util.hpp"

#include <dirent.h>

#include <fstream>
#include <regex>

namespace settingsd {

std::string Owners::friendlyName(const std::string &base) {
    if (base == "telemetry-service") return "Shell";
    if (base == "myshell-compositor" || base == "myshell-core") return "Compositor";
    if (base == "scaphandre") return "Energy monitor";
    if (base == "myshell-settings") return "Settings";
    if (base == "myshell-settingsd") return "Settings service";
    if (base.empty()) return base;
    std::string o = base;
    o[0] = char(std::toupper(static_cast<unsigned char>(o[0])));
    return o;
}

void Owners::index() {
    indexed_ = true;
    std::vector<std::string> dirs;
    if (const std::string d = dataHome(); !d.empty()) dirs.push_back(d + "/applications");
    for (const std::string &d : splitOn(envOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share"), ':'))
        dirs.push_back(d + "/applications");
    for (const std::string &dir : dirs) {
        DIR *dp = ::opendir(dir.c_str());
        if (!dp) continue;
        while (dirent *e = ::readdir(dp)) {
            const std::string file = e->d_name;
            if (file.size() < 9 || file.compare(file.size() - 8, 8, ".desktop") != 0) continue;
            const std::string id = lower(file.substr(0, file.size() - 8));
            if (byId_.count(id)) continue;  // the first data dir wins
            std::ifstream f(dir + "/" + file);
            std::string line, wmClass;
            Desc desc;
            bool main = false;
            while (std::getline(f, line)) {
                if (!line.empty() && line[0] == '[') {
                    main = line == "[Desktop Entry]";
                    continue;
                }
                if (!main) continue;
                if (desc.name.empty() && line.rfind("Name=", 0) == 0) desc.name = trim(line.substr(5));
                else if (desc.icon.empty() && line.rfind("Icon=", 0) == 0) desc.icon = trim(line.substr(5));
                else if (wmClass.empty() && line.rfind("StartupWMClass=", 0) == 0) wmClass = lower(trim(line.substr(15)));
            }
            byId_[id] = desc;
            if (!wmClass.empty() && !byClass_.count(wmClass)) byClass_[wmClass] = desc;
        }
        ::closedir(dp);
    }
}

void Owners::describe(const std::string &appId, std::string &name, std::string &icon) {
    if (!indexed_) index();
    const std::string id = lower(appId);
    const Desc *d = nullptr;
    if (auto it = byId_.find(id); it != byId_.end()) d = &it->second;
    else if (auto c = byClass_.find(id); c != byClass_.end()) d = &c->second;
    else {
        // Reverse-DNS ids whose window says only the last part ("Nautilus").
        for (const auto &[k, v] : byId_) {
            const size_t dot = k.rfind('.');
            if (dot != std::string::npos && k.substr(dot + 1) == id) {
                d = &v;
                break;
            }
        }
    }
    name = d && !d->name.empty() ? d->name : appId;
    icon = d && !d->icon.empty() ? d->icon : appId;
}

Owner Owners::forPid(int pid, const std::string &exe, const WindowApps &windows, std::map<int, int> &ppidCache) {
    Owner o;
    auto parent = [&](int p) {
        auto it = ppidCache.find(p);
        if (it != ppidCache.end()) return it->second;
        const int pp = procPpid(p);
        ppidCache[p] = pp;
        return pp;
    };
    int p = pid;
    for (int depth = 0; p > 1 && depth < 32; ++depth) {
        auto it = windows.find(p);
        if (it != windows.end()) {
            if (it->second.size() == 1) {
                o.appId = it->second.front();
                o.key = "app:" + o.appId;
                describe(o.appId, o.name, o.iconName);
            } else {
                const std::string base = baseName(procExe(p));
                o.key = "proc:" + base;
                o.name = friendlyName(base);
                o.iconName = base;
            }
            return o;
        }
        p = parent(p);
    }
    if (exe.empty()) {
        o.key = "_kernel";
        o.name = "Kernel & short-lived";
        return o;
    }
    std::string base = baseName(exe);
    static const std::regex interpreter("^(python|perl|ruby|node|bun|bash|sh|dash)[0-9.]*$");
    if (std::regex_match(base, interpreter)) {
        const std::string script = procScriptName(pid);
        if (!script.empty()) base = script;
    }
    o.key = "proc:" + base;
    o.name = friendlyName(base);
    o.iconName = base;
    return o;
}

}  // namespace settingsd
