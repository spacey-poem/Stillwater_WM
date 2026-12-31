#include "look.hpp"

#include "view.hpp"

#include "ui/bar_theme.hpp"
#include "ui/kit/palette.hpp"
#include "util/lock_theme.hpp"
#include "util/qsettings_ini.hpp"

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fontconfig/fontconfig.h>
#include <map>

namespace lock {

std::string quoted(const std::string &s) {
    std::string o = "\"";
    char b[8];
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += static_cast<char>(c);
        else if (c < 0x20) snprintf(b, sizeof b, "\\u%04x", c), o += b;
        else o += static_cast<char>(c);
    }
    return o + '"';
}

std::string hexOf(Rgb c) {
    char b[8];
    snprintf(b, sizeof b, "#%02x%02x%02x", static_cast<unsigned>(c.r + 0.5f) & 255, static_cast<unsigned>(c.g + 0.5f) & 255, static_cast<unsigned>(c.b + 0.5f) & 255);
    return b;
}

float cornerRadius() {
    const auto v = stillwater::qs::rawValue(stillwater::qs::shellConfPath(), "Frame", "radiusPx");
    return v ? std::clamp(static_cast<float>(atof(v->c_str())), 0.0f, 32.0f) : 18.0f;
}

std::string lookJson(bool plain) {
    namespace ui = stillwater::ui;
    ui::Theme t;
    if (!ui::loadTheme(t, false)) t.dark = true;
    const ui::kit::Palette k = ui::kit::Palette::from(t);
    // The names a theme file calls them by.
    const std::pair<const char *, ui::Rgba> roles[] = {
        {"background", k.background}, {"on-background", k.colorOnBackground}, {"surface", k.surface}, {"surface-dim", k.surfaceDim},
        {"surface-bright", k.surfaceBright}, {"surface-lowest", k.surfaceContainerLowest}, {"surface-low", k.surfaceContainerLow},
        {"surface-container", k.surfaceContainer}, {"surface-high", k.surfaceContainerHigh}, {"surface-highest", k.surfaceContainerHighest},
        {"on-surface", k.colorOnSurface}, {"on-surface-variant", k.colorOnSurfaceVariant}, {"inverse-surface", k.inverseSurface},
        {"inverse-on-surface", k.inverseOnSurface}, {"primary", k.primary}, {"on-primary", k.colorOnPrimary}, {"primary-container", k.primaryContainer},
        {"on-primary-container", k.colorOnPrimaryContainer}, {"secondary", k.secondary}, {"on-secondary", k.colorOnSecondary},
        {"secondary-container", k.secondaryContainer}, {"on-secondary-container", k.colorOnSecondaryContainer}, {"tertiary", k.tertiary},
        {"on-tertiary", k.colorOnTertiary}, {"tertiary-container", k.tertiaryContainer}, {"on-tertiary-container", k.colorOnTertiaryContainer},
        {"error", k.errorColor}, {"on-error", k.colorOnError}, {"error-container", k.errorContainer}, {"on-error-container", k.colorOnErrorContainer},
        {"outline", k.outline}, {"outline-variant", k.outlineVariant}, {"glow-1", k.brandVividStart}, {"glow-2", k.brandVividMid}, {"glow-3", k.brandVividEnd}};
    std::string out = std::string("{\"dark\":") + (k.dark ? "true" : "false") + ",\"radius\":" + std::to_string(cornerRadius()) + ",\"colors\":{";
    for (const auto &[name, c] : roles) {
        if (out.back() != '{') out += ',';
        out += quoted(name) + ':' + quoted(hexOf({c.r * 255.0f, c.g * 255.0f, c.b * 255.0f}));
    }
    return out + "},\"theme\":" + quoted(plain ? "" : stillwater::locktheme::chosenText()) + '}';
}

void sendFonts(View &view) {
    std::map<std::string, int> files;
    std::string uses = "FONTS [";
    const auto add = [&](FcPattern *p, int weight) {
        FcChar8 *path = nullptr;
        int index = 0;
        if (!p || FcPatternGetString(p, FC_FILE, 0, &path) != FcResultMatch) return;
        FcPatternGetInteger(p, FC_INDEX, 0, &index);
        const std::string file = reinterpret_cast<const char *>(path);
        auto it = files.find(file);
        if (it == files.end()) {
            const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd < 0) return;
            it = files.emplace(file, static_cast<int>(files.size())).first;
            view.send("FONT " + std::to_string(it->second), fd);
        }
        if (uses.back() != '[') uses += ',';
        uses += "{\"id\":" + std::to_string(it->second) + ",\"index\":" + std::to_string(index & 0xffff) + ",\"weight\":" + std::to_string(weight) + '}';
    };
    const auto ask = [&](int fc) {
        FcPattern *p = FcNameParse(reinterpret_cast<const FcChar8 *>(palette().font.c_str()));
        if (fc >= 0) FcPatternAddInteger(p, FC_WEIGHT, fc);
        FcConfigSubstitute(nullptr, p, FcMatchPattern);
        FcDefaultSubstitute(p);
        return p;
    };
    for (const auto &[css, fc] : {std::pair{200, FC_WEIGHT_EXTRALIGHT}, {300, FC_WEIGHT_LIGHT}, {400, FC_WEIGHT_REGULAR}, {500, FC_WEIGHT_MEDIUM},
                                  {600, FC_WEIGHT_DEMIBOLD}, {700, FC_WEIGHT_BOLD}, {900, FC_WEIGHT_BLACK}}) {
        FcPattern *p = ask(fc);
        FcResult r;
        FcPattern *m = FcFontMatch(nullptr, p, &r);
        add(m, css);
        if (m) FcPatternDestroy(m);
        FcPatternDestroy(p);
    }
    FcPattern *p = ask(-1);
    FcResult r;
    if (FcFontSet *all = FcFontSort(nullptr, p, FcTrue, nullptr, &r)) {
        for (int i = 1; i < all->nfont && i < 24; ++i) add(all->fonts[i], 0);
        FcFontSetDestroy(all);
    }
    FcPatternDestroy(p);
    view.send(uses + ']');
}

}  // namespace lock
