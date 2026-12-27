// Which programs go behind the go-between (parts/keep_apps.hpp).
#include "keep_apps.hpp"

#include <cstdio>
#include <unistd.h>

using namespace stillwater::iface;

int main() {
    int fails = 0;
    auto check = [&](const char *what, bool ok) { std::printf("%s %s\n", ok ? "ok  " : "FAIL", what), fails += !ok; };
    check("Chrome", keepsOver("", "google-chrome.desktop", "/usr/bin/google-chrome-stable %U"));
    check("a web app of Chrome's", keepsOver("", "chrome-abc-Default.desktop", "/opt/google/chrome/google-chrome --profile-directory=Default --app-id=abc"));
    check("VS Code, with a variable set", keepsOver("", "code.desktop", "env X=/a/b \"/usr/share/code/code\" --new-window"));
    check("any other, with no file", keepsOver("", "org.gnome.Nautilus.desktop", "nautilus --new-window"));
    check("an AppImage", keepsOver("", "LM-Studio.desktop", "/home/a/Applications/LM-Studio.AppImage --no-sandbox"));
    check("one taken out isn't", !keepsOver("# mine\n-code\n", "code.desktop", "code") && keepsOver("-code\n", "x.desktop", "x"));
    check("none", !keepsOver("-*\n", "org.gnome.Nautilus.desktop", "nautilus"));
    check("none but one", keepsOver("-*\norg.gnome.Nautilus\n", "org.gnome.Nautilus.desktop", "nautilus"));
    check("never a Flatpak", !keepsOver("*\norg.x\n", "org.x.desktop", "/usr/bin/flatpak run org.x"));
    check("nor a snap", !keepsOver("*\n", "discord_discord.desktop", "env BAMF=/var/lib/x.desktop /snap/bin/discord") && !keepsOver("", "s.desktop", "/usr/bin/snap run s"));
    check("nor what serves the screen, unless it is named", !keepsOver("", "sunshine.desktop", "/usr/bin/sunshine") && keepsOver("sunshine\n", "sunshine.desktop", "sunshine"));
    check("nobody behind an ordinary process", programBehind(unsigned(::getpid())) == 0);
    std::printf("%d failed\n", fails);
    return fails != 0;
}
