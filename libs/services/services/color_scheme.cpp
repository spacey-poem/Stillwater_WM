#include "services/color_scheme.hpp"

#include <cstdio>
#include <cstdlib>

namespace stillwater::svc {

std::string ColorScheme::gsettingsCommand(const char *key, const char *value) {
    return std::string("gsettings set org.gnome.desktop.interface ") + key + " '" + value + "'";
}

// One shell line, so the three writes stay in order and a quick back and forth
// ends where it was last asked (the tag is the same: the core keeps one child per
// tag across reloads). gtk-theme matters because GTK3 apps key off the name, not
// the portal's color-scheme; kdeglobals because KDE apps ignore both.
void ColorScheme::apply(bool dark) {
    if (!env_.run) return;
    const std::string cmd = gsettingsCommand("color-scheme", schemeValue(dark)) + "; " + gsettingsCommand("gtk-theme", gtkTheme(dark)) +
                            "; command -v plasma-apply-colorscheme >/dev/null && plasma-apply-colorscheme " + kdeScheme(dark);
    env_.run(cmd, "color-scheme");
}

std::string ColorScheme::accentName(const std::string &hex) {
    if (hex.size() != 7 || hex[0] != '#') return "";
    char *end = nullptr;
    const long v = std::strtol(hex.c_str() + 1, &end, 16);
    if (*end) return "";
    // libadwaita's accent palette, which is what the portal's names mean.
    static const struct { const char *name; int r, g, b; } kAccents[] = {
        {"blue", 0x35, 0x84, 0xe4},   {"teal", 0x21, 0x90, 0xa4},   {"green", 0x3a, 0x94, 0x4a},
        {"yellow", 0xc8, 0x88, 0x00}, {"orange", 0xed, 0x5b, 0x00}, {"red", 0xe6, 0x2d, 0x42},
        {"pink", 0xd5, 0x61, 0x99},   {"purple", 0x91, 0x41, 0xac}, {"slate", 0x6f, 0x83, 0x96},
    };
    const int r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
    const char *best = "blue";
    long bestD = -1;
    for (const auto &a : kAccents) {
        // Redmean: closer to how the eye weighs RGB than a plain distance.
        const long rm = (r + a.r) / 2, dr = r - a.r, dg = g - a.g, db = b - a.b;
        const long d = (2 + rm / 256.0) * dr * dr + 4 * dg * dg + (2 + (255 - rm) / 256.0) * db * db;
        if (bestD < 0 || d < bestD) bestD = d, best = a.name;
    }
    return best;
}

void ColorScheme::setAccent(const std::string &hex) {
    const std::string name = accentName(hex);
    if (name.empty() || name == accent_ || !env_.run) return;
    accent_ = name;
    // Its own tag: a colour change must not cancel a light/dark write still running. Quiet when
    // the key is missing (GNOME before 47).
    env_.run(gsettingsCommand("accent-color", name.c_str()) + " 2>/dev/null", "accent-color");
}

void ColorScheme::set(bool dark) {
    if (state_ == (dark ? 1 : 0)) return;
    state_ = dark ? 1 : 0;
    apply(dark);
    if (env_.changed) env_.changed(dark);
}

void ColorScheme::syncFromSystem() {
    if (state_ != -1) return;
    // Once, before anything is remembered; `timeout` so a stuck dconf can't hold the start.
    FILE *p = popen("timeout 2 gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null", "r");
    char buf[64] = {};
    if (p) {
        if (!fgets(buf, sizeof buf, p)) buf[0] = 0;
        pclose(p);
    }
    state_ = std::string(buf).find("prefer-dark") != std::string::npos ? 1 : 0;
}

}  // namespace stillwater::svc
