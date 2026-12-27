// Unit tests for per-app automation mode resolution and TelemetryService.conf parsing.

#include "services/app_automation.hpp"

#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <unistd.h>

using namespace stillwater::svc;

int main() {
    // 1. Default mode resolution (Auto -> AtspiScoped; only browsers are woken).
    {
        AppAutomationConfig cfg;
        assert(cfg.modeFor("google-chrome") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("google-chrome.desktop") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("chromium") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("brave-browser") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("org.gnome.Nautilus") == AppAutomationMode::AtspiScoped);
        assert(cfg.modeFor("kitty") == AppAutomationMode::AtspiScoped);
        assert(cfg.mayWake("google-chrome"));
        assert(!cfg.mayWake("code"));
        // Installed Chrome PWAs are not treated as the browser itself.
        assert(!cfg.mayWake("chrome-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-Default"));
        cfg.setOverride("code", AppAutomationMode::AtspiScoped);
        assert(cfg.mayWake("code"));
        cfg.setOverride("google-chrome", AppAutomationMode::DbusMenu);
        assert(!cfg.mayWake("google-chrome"));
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
        assert(cfg.modeFor("ignored-invalid") == AppAutomationMode::AtspiScoped);
        std::remove(path.c_str());
    }

    // 4. Saving: one line per app whatever its spelling, everything else kept, auto takes the line out.
    {
        const std::string path = "/tmp/sw_app_automation_save_" + std::to_string(getpid()) + ".conf";
        const auto write = [&](const std::string &t) { std::ofstream(path, std::ios::trunc) << t; };
        const auto read = [&] {
            std::ifstream f(path);
            return std::string(std::istreambuf_iterator<char>(f), {});
        };
        write("[TopBar]\nappMenuCorner=true\n\n[AppAutomation]\n; mine\nCode.desktop=off\nfirefox=dbusmenu\n\n[Osd]\ncode=1\n");
        AppAutomationConfig cfg(path);
        assert(cfg.save("code", AppAutomationMode::AtspiScoped));
        assert(read() == "[TopBar]\nappMenuCorner=true\n\n[AppAutomation]\n; mine\nfirefox=dbusmenu\ncode=atspi\n\n[Osd]\ncode=1\n");
        assert(cfg.mayWake("Code"));
        assert(cfg.save("code", AppAutomationMode::Auto));
        assert(read() == "[TopBar]\nappMenuCorner=true\n\n[AppAutomation]\n; mine\nfirefox=dbusmenu\n\n[Osd]\ncode=1\n");
        assert(!cfg.mayWake("code"));
        // The short tail answers for the long id, so auto is said there.
        assert(cfg.save("org.mozilla.firefox", AppAutomationMode::Auto));
        assert(cfg.rawModeFor("org.mozilla.firefox") == AppAutomationMode::Auto);
        assert(cfg.rawModeFor("firefox") == AppAutomationMode::DbusMenu);
        // No section yet, no file yet, and ids that can't be a key.
        write("[Osd]\na=1\n");
        assert(cfg.save("kitty", AppAutomationMode::Off));
        assert(read() == "[Osd]\na=1\n\n[AppAutomation]\nkitty=off\n");
        std::remove(path.c_str());
        assert(cfg.save("kitty", AppAutomationMode::Off));
        assert(read() == "[AppAutomation]\nkitty=off\n");
        for (const char *bad : {"", "a=b", "[x", "#x", "a\nb"}) assert(!cfg.save(bad, AppAutomationMode::Off));
        assert(read() == "[AppAutomation]\nkitty=off\n");
        std::remove(path.c_str());
    }

    return 0;
}
