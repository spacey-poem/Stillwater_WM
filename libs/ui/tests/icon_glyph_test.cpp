// An icon name the icon font lacks is drawn as the broken picture, never as its letters (Gpu::icon),
// and every glyph the file and folder icons name is there.
#include "ui/kit/icon.hpp"
#include "ui/skia_gpu.hpp"
#include "util/icon_theme_spec.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace stillwater;

namespace {
int failed = 0;
void ok(const std::string &what, bool yes) {
    std::printf("%s %s\n", yes ? "PASS" : "FAIL", what.c_str());
    failed += !yes;
}
}  // namespace

int main() {
    setenv("MYSHELL_ICON_FONT", SW_REPO_FONT_DIR "/MaterialSymbolsRounded.ttf", 1);
    ui::GpuEnv env{[](const char *) -> void * { return nullptr; }, [](int, const std::string &) {}};
    ui::Gpu gpu(env);
    const SkFont font(gpu.icons(0, 400), 20.f);
    ok("the icon font is there", font.getTypeface() != nullptr);

    const auto broken = gpu.icon("broken_image", font);
    ok("broken_image is a glyph", broken && gpu.hasIcon("broken_image", font));
    ok("home is itself", gpu.hasIcon("home", font) && gpu.icon("home", font) != broken);
    // The last ones end or start with a real icon's name, as the text drawn over a file's neighbours did.
    for (const char *n : {"no-such-icon", "media-optical", "emblem-symbolic-link", "home-x", "homehome"}) {
        ok(std::string(n) + " is the broken picture", gpu.icon(n, font) == broken && !gpu.hasIcon(n, font));
        ok(std::string(n) + " again, from the cache", gpu.icon(n, font) == broken);
    }

    // One character the icon font lacks may come from another font: one glyph, so nothing spills.
    const auto one = gpu.icon("\xe6\x97\xa5", font);
    ok("a single character is drawn as itself", one && one != broken);

    for (const auto &s : icons::fileIconStyles())
        if (!gpu.hasIcon(s.glyph, font)) ok(std::string(s.name) + "'s glyph " + s.glyph, false);
    for (const auto &f : icons::folderIconStyles())
        if (!gpu.hasIcon(f.glyph, font)) ok(std::string(f.name) + "'s glyph " + f.glyph, false);
    for (const auto &s : ui::kit::folderSymbols())
        if (!gpu.hasIcon(s.glyph, font)) ok(std::string("folder symbol ") + s.glyph, false);

    for (const char *n : {"emblem-symbolic-link", "application-x-mswinurl", "application-x-ms-shortcut"}) {
        const auto *s = icons::findFileIconStyle(n);
        ok(std::string(n) + " has the link card", s && std::string(s->glyph) == "link");
    }
    return failed ? 1 : 0;
}
