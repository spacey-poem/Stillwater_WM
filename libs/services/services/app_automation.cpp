#include "services/app_automation.hpp"

#include "services/browser_tabs.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sys/stat.h>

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
    // Prototype default: browsers (Chrome/Chromium/Brave, excluding PWAs) use
    // constrained AT-SPI2 (plus D-Bus menus when available) so dynamic UI-chrome
    // actions like "Bookmark this tab" are exposed in This App.
    if (BrowserTabs::isBrowser(appId)) return AppAutomationMode::AtspiScoped;
    return AppAutomationMode::DbusMenu;
}

void AppAutomationConfig::setOverride(std::string_view appId, AppAutomationMode mode) {
    const std::string norm = normalizeAppId(appId);
    if (!norm.empty()) entries_[norm] = mode;
}

void AppAutomationConfig::clearOverrides() {
    entries_.clear();
}

}  // namespace stillwater::svc
