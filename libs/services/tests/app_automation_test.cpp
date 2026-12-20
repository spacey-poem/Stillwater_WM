// Unit tests for per-app automation mode resolution and TelemetryService.conf parsing.

#include "services/app_automation.hpp"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <unistd.h>

using namespace stillwater::svc;

int main() {
    // 1. Default mode resolution (Auto -> AtspiScoped for browsers, DbusMenu otherwise).
    {
        AppAutomationConfig cfg;
        assert(cfg.modeFor("google-chrome") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("google-chrome.desktop") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("chromium") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("brave-browser") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("org.gnome.Nautilus") == AppAutomationMode::DbusMenu);
        assert(cfg.modeFor("kitty") == AppAutomationMode::DbusMenu);
        // Installed Chrome PWAs are not treated as the browser itself.
        assert(cfg.modeFor("chrome-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-Default") == AppAutomationMode::DbusMenu);
    }

    // 2. Programmatic overrides & normalization.
    {
        AppAutomationConfig cfg;
        cfg.setOverride("Google-Chrome.desktop", AppAutomationMode::Off);
        assert(cfg.modeFor("google-chrome") == AppAutomationMode::Off);
        cfg.setOverride("kitty", AppAutomationMode::DbusMenuPreload);
        assert(cfg.modeFor("kitty") == AppAutomationMode::DbusMenuPreload);
        cfg.clearOverrides();
        assert(cfg.modeFor("google-chrome") == AppAutomationMode::AtspiScoped);
    }

    // 3. INI parsing from [AppAutomation] section + mtime refresh.
    {
        const std::string path = "/tmp/sw_app_automation_test_" + std::to_string(getpid()) + ".conf";
        {
            std::ofstream out(path);
            out << "[TopBar]\nappMenuCorner=true\n\n"
                << "[AppAutomation]\n"
                << "google-chrome=off\n"
                << "nautilus=dbusmenu-preload\n"
                << "firefox=dbusmenu\n"
                << "libreoffice-writer=atspi\n"
                << "ignored-invalid=unknown_mode\n";
        }
        AppAutomationConfig cfg(path);
        cfg.refreshIfNeeded();
        assert(cfg.modeFor("google-chrome") == AppAutomationMode::Off);
        assert(cfg.modeFor("google-chrome.desktop") == AppAutomationMode::Off);
        assert(cfg.modeFor("org.gnome.Nautilus") == AppAutomationMode::DbusMenuPreload);
        assert(cfg.modeFor("org.gnome.Nautilus.desktop") == AppAutomationMode::DbusMenuPreload);
        assert(cfg.modeFor("nautilus") == AppAutomationMode::DbusMenuPreload);
        assert(cfg.modeFor("firefox") == AppAutomationMode::DbusMenu);
        assert(cfg.modeFor("libreoffice-writer") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("ignored-invalid") == AppAutomationMode::DbusMenu);
        std::remove(path.c_str());
    }

    return 0;
}
