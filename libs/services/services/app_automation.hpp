#pragma once
// Per-app automation mode configuration for the command palette's "This App"
// group. Keyed by window app-id in TelemetryService.conf ([AppAutomation]):
//   <appId>=auto | dbusmenu | dbusmenu-preload | off
//
// Checked in O(1) on focus change and palette open (with mtime-cached INI
// reloads) so the palette stays well under its 16 ms latency ceiling.

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace stillwater::svc {

enum class AppAutomationMode {
    Auto,             // Default: DbusMenuPreload for browsers, DbusMenu for other apps
    DbusMenu,         // Standard D-Bus menu (primed when palette opens)
    DbusMenuPreload,  // Eagerly prime dynamic submenus in background on focus/menu updates
    AtspiScoped,      // Constrained AT-SPI2 UI-chrome reader (skips web/document DOMs)
    Off,              // Do not read or expose D-Bus/AT-SPI menus for this app
};

const char *appAutomationModeName(AppAutomationMode m);
bool parseAppAutomationMode(std::string_view s, AppAutomationMode &out);

class AppAutomationConfig {
public:
    AppAutomationConfig() = default;
    explicit AppAutomationConfig(std::string iniPath) : iniPath_(std::move(iniPath)) {}

    void setIniPath(std::string iniPath);
    const std::string &iniPath() const { return iniPath_; }

    // Reloads from disk only if the INI file's mtime changed.
    void refreshIfNeeded();

    // Effective mode for `appId` (resolves Auto -> DbusMenuPreload for browsers,
    // DbusMenu otherwise).
    AppAutomationMode modeFor(std::string_view appId) const;

    // Raw configured mode (Auto if not explicitly set).
    AppAutomationMode rawModeFor(std::string_view appId) const;

    // For tests or programmatic overrides.
    void setOverride(std::string_view appId, AppAutomationMode mode);
    void clearOverrides();

    static std::string normalizeAppId(std::string_view appId);

private:
    std::string iniPath_;
    int64_t stamp_ = -1;
    std::map<std::string, AppAutomationMode> entries_;  // normalized appId -> mode
};

}  // namespace stillwater::svc
