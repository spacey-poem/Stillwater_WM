#include "services/app_automation.hpp"

#include "services/browser_tabs.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace stillwater::svc {

namespace {

std::string lowerTrim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    std::string out;
    out.reserve(b - a);
    for (size_t i = a; i < b; ++i) out += char(std::tolower(static_cast<unsigned char>(s[i])));
    return out;
}

int64_t stampOf(const std::string &path) {
    if (path.empty()) return 0;
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000ll + st.st_mtim.tv_nsec;
}

}  // namespace

const char *appAutomationModeName(AppAutomationMode m) {
    switch (m) {
    case AppAutomationMode::Auto: return "auto";
    case AppAutomationMode::DbusMenu: return "dbusmenu";
    case AppAutomationMode::DbusMenuPreload: return "dbusmenu-preload";
    case AppAutomationMode::AtspiScoped: return "atspi";
    case AppAutomationMode::Off: return "off";
    }
    return "auto";
}

bool parseAppAutomationMode(std::string_view s, AppAutomationMode &out) {
    const std::string v = lowerTrim(s);
    if (v == "auto" || v.empty()) { out = AppAutomationMode::Auto; return true; }
    if (v == "dbusmenu" || v == "menu") { out = AppAutomationMode::DbusMenu; return true; }
    if (v == "dbusmenu-preload" || v == "preload") { out = AppAutomationMode::DbusMenuPreload; return true; }
    if (v == "atspi" || v == "atspi-scoped" || v == "a11y") { out = AppAutomationMode::AtspiScoped; return true; }
    if (v == "off" || v == "disabled" || v == "none" || v == "false") { out = AppAutomationMode::Off; return true; }
    return false;
}

std::string AppAutomationConfig::normalizeAppId(std::string_view appId) {
    std::string id = lowerTrim(appId);
    constexpr std::string_view kDesktop = ".desktop";
    if (id.size() > kDesktop.size() &&
        id.compare(id.size() - kDesktop.size(), kDesktop.size(), kDesktop) == 0) {
        id.resize(id.size() - kDesktop.size());
    }
    return id;
}

void AppAutomationConfig::setIniPath(std::string iniPath) {
    if (iniPath_ == iniPath) return;
    iniPath_ = std::move(iniPath);
    stamp_ = -1;
}

void AppAutomationConfig::refreshIfNeeded() {
    if (iniPath_.empty()) return;
    const int64_t s = stampOf(iniPath_);
    if (s == stamp_) return;
    stamp_ = s;
    entries_.clear();
    if (s == 0) return;

    std::ifstream f(iniPath_);
    if (!f) return;
    std::string section;
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            const size_t close = line.find(']');
            section = close == std::string::npos ? std::string() : line.substr(1, close - 1);
            continue;
        }
        if (section != "AppAutomation") continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = normalizeAppId(line.substr(0, eq));
        std::string val = line.substr(eq + 1);
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') val = val.substr(1, val.size() - 2);
        AppAutomationMode mode = AppAutomationMode::Auto;
        if (!key.empty() && parseAppAutomationMode(val, mode)) entries_[key] = mode;
    }
}

AppAutomationMode AppAutomationConfig::rawModeFor(std::string_view appId) const {
    const std::string norm = normalizeAppId(appId);
    if (!norm.empty()) {
        if (auto it = entries_.find(norm); it != entries_.end()) return it->second;
        // Also allow matching the short tail after reverse-DNS prefix (e.g. "com.google.Chrome" -> "chrome").
        if (const size_t dot = norm.rfind('.'); dot != std::string::npos && dot + 1 < norm.size()) {
            if (auto it = entries_.find(norm.substr(dot + 1)); it != entries_.end()) return it->second;
        }
    }
    return AppAutomationMode::Auto;
}

AppAutomationMode AppAutomationConfig::modeFor(std::string_view appId) const {
    const AppAutomationMode raw = rawModeFor(appId);
    if (raw != AppAutomationMode::Auto) return raw;
    // Its menus where it has any, and its controls: read only as the palette opens.
    return AppAutomationMode::AtspiScoped;
}

bool AppAutomationConfig::mayWake(std::string_view appId) const {
    const AppAutomationMode raw = rawModeFor(appId);
    return raw == AppAutomationMode::AtspiScoped || (raw == AppAutomationMode::Auto && BrowserTabs::isBrowser(appId));
}

bool AppAutomationConfig::save(std::string_view appId, AppAutomationMode mode) {
    const std::string norm = normalizeAppId(appId);
    if (iniPath_.empty() || norm.empty() || norm[0] == '[' || norm[0] == ';' || norm[0] == '#' ||
        norm.find_first_of("=\r\n") != std::string::npos)
        return false;
    stamp_ = -1;
    refreshIfNeeded();
    // An entry for the short tail ("chrome") would answer for "com.google.chrome" too: then auto has to be said.
    bool say = mode != AppAutomationMode::Auto;
    if (const size_t dot = norm.rfind('.'); !say && dot != std::string::npos) say = entries_.count(norm.substr(dot + 1)) > 0;
    const std::string entry = norm + "=" + appAutomationModeName(mode);

    std::vector<std::string> out;
    size_t at = 0;  // where the entry goes: after the section's last line that isn't blank (0: no section yet)
    {
        std::ifstream in(iniPath_);
        if (!in && ::access(iniPath_.c_str(), F_OK) == 0) return false;  // there, but not readable: never write over it
        bool inside = false;
        for (std::string line; std::getline(in, line);) {
            const std::string t = lowerTrim(line);
            if (!t.empty() && t[0] == '[') {
                inside = line.substr(0, line.find(']') + 1) == "[AppAutomation]";
            } else if (inside && !t.empty() && t[0] != ';' && t[0] != '#') {
                const size_t eq = line.find('=');
                if (eq != std::string::npos && normalizeAppId(line.substr(0, eq)) == norm) continue;
            }
            out.push_back(line);
            if (inside && !t.empty()) at = out.size();
        }
        if (in.bad()) return false;
    }
    if (say) {
        if (!at) {
            if (!out.empty() && !out.back().empty()) out.emplace_back();
            out.push_back("[AppAutomation]");
            at = out.size();
        }
        out.insert(out.begin() + std::ptrdiff_t(at), entry);
    }

    std::error_code ec;
    const std::filesystem::path path(iniPath_);
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    const std::string tmp = iniPath_ + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        for (const std::string &l : out) f << l << '\n';
        f.close();
        if (!f) {
            std::filesystem::remove(tmp, ec);
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code gone;
        std::filesystem::remove(tmp, gone);
        return false;
    }
    stamp_ = -1;
    refreshIfNeeded();
    return true;
}

void AppAutomationConfig::setOverride(std::string_view appId, AppAutomationMode mode) {
    const std::string norm = normalizeAppId(appId);
    if (!norm.empty()) entries_[norm] = mode;
}

void AppAutomationConfig::clearOverrides() {
    entries_.clear();
}

}  // namespace stillwater::svc
