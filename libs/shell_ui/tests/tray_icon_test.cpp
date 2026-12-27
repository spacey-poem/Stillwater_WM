// Which tray icons get a plate (shell_ui/bar/tray_icon.cpp): white ones on light, black ones on dark, by what they lie on
// and not by the theme alone; and that the plate shows the icon.
#include "shell_ui/bar/tray_icon.hpp"

#include "include/core/SkBitmap.h"

#include <cmath>
#include <cstdio>
#include <functional>

using namespace stillwater;
using ui::Rgba;

namespace {
int failed = 0;
void ok(const char *what, bool yes) {
    std::printf("%s %s\n", yes ? "PASS" : "FAIL", what);
    failed += !yes;
}

svc::SniPixmap picture(int w, int h, const std::function<uint32_t(int, int)> &argb) {
    svc::SniPixmap p;
    p.width = w, p.height = h;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t v = argb(x, y);
            for (int s : {24, 16, 8, 0}) p.argb.push_back(uint8_t(v >> s));
        }
    return p;
}
// A disc of `c`, with a dot of `dot` in it (0: none).
svc::SniPixmap disc(uint32_t c, uint32_t dot = 0, float dotR = 4, int n = 24) {
    return picture(n, n, [=](int x, int y) {
        const float d = std::hypot(x - (n - 1) / 2.f, y - (n - 1) / 2.f);
        return dot && d <= dotR ? dot : d <= n / 2.f - 2 ? c : 0u;
    });
}

ui::Theme theme(bool dark) {
    ui::Theme t;
    t.dark = dark;
    auto m = std::make_shared<ui::ThemeMaps>();
    m->schemes[0]["primary"] = {0x3b / 255.f, 0x6a / 255.f, 0x08 / 255.f, 1};
    m->schemes[1]["primary"] = {0xa1 / 255.f, 0xd5 / 255.f, 0x7c / 255.f, 1};
    m->scheme = m->schemes[dark];
    m->scheme["colorOnSurface"] = dark ? Rgba{0.88f, 0.89f, 0.87f, 1} : Rgba{0.10f, 0.11f, 0.09f, 1};
    t.maps = m;
    return t;
}

sk_sp<SkImage> image(const svc::SniPixmap &p) { return ui::trayIconImage("", "", &p, 36); }
bool plated(const svc::SniPixmap &p, const ui::Theme &t, bool darkGround) {
    const auto i = image(p);
    return ui::trayIconFitted(i, t, darkGround, 44) != i;
}
SkColor at(const sk_sp<SkImage> &i, float fx, float fy) {
    SkBitmap bm;
    bm.allocPixels(SkImageInfo::MakeN32Premul(i->width(), i->height()));
    i->readPixels(nullptr, bm.pixmap(), 0, 0);
    return bm.getColor(int(fx * i->width()), int(fy * i->height()));
}
bool near(SkColor c, int r, int g, int b) {
    return std::abs(int(SkColorGetR(c)) - r) < 6 && std::abs(int(SkColorGetG(c)) - g) < 6 && std::abs(int(SkColorGetB(c)) - b) < 6 && SkColorGetA(c) > 250;
}
}  // namespace

int main() {
    const ui::Theme light = theme(false), dark = theme(true);
    const auto white = disc(0xffffffff), black = disc(0xff101010), teal = disc(0xff26a69a, 0xffffffff);
    ok("white on light: a plate", plated(white, light, false));
    ok("white on dark: none", !plated(white, dark, true));
    ok("black on dark: a plate", plated(black, dark, true));
    ok("black on light: none", !plated(black, light, false));
    ok("a coloured one: none on light", !plated(teal, light, false));
    ok("nor on dark", !plated(teal, dark, true));
    ok("GNOME's grey on light: a plate", plated(disc(0xffbebebe), light, false));
    ok("GNOME's dark grey on dark: a plate", plated(disc(0xff2e3436), dark, true));
    ok("a mid grey: none on either", !plated(disc(0xff808080), light, false) && !plated(disc(0xff808080), dark, true));
    ok("half see-through white on light: by its colour", plated(disc(0x80ffffff), light, false));
    ok("white with a small red badge on light: a plate", plated(disc(0xffffffff, 0xffd02020, 3), light, false));
    ok("white with a lot of dark in it on light: none", !plated(disc(0xffffffff, 0xff202020, 7), light, false));
    ok("an empty one: none", !plated(disc(0), light, false) && !plated(disc(0), dark, true));

    // Light ink in the light theme: a bar's strip on the wallpaper.
    ok("light ink: a dark ground", ui::darkBehind({1, 1, 1, 1}) && !ui::darkBehind({0.1f, 0.11f, 0.09f, 1}));
    ok("there white has none, in the light theme", !plated(white, light, true));
    ok("and black has one", plated(black, light, true));

    const auto w = ui::trayIconFitted(image(white), light, false, 44);
    ok("the plate is the theme's primary", near(at(w, 0.5f, 0.06f), 0x3b, 0x6a, 0x08));
    ok("the icon on it as it was", near(at(w, 0.5f, 0.5f), 255, 255, 255));
    ok("its corners are round", SkColorGetA(at(w, 0.01f, 0.01f)) == 0);
    ok("on a dark ground the dark scheme's", near(at(ui::trayIconFitted(image(black), light, true, 44), 0.5f, 0.06f), 0xa1, 0xd5, 0x7c));
    ok("made once", ui::trayIconFitted(image(white), light, false, 44) == w);

    // A wide one with a margin keeps its shape.
    const auto wide = picture(64, 64, [](int x, int y) { return x >= 8 && x < 56 && y >= 26 && y < 38 ? 0xffffffffu : 0u; });
    const auto f = ui::trayIconFitted(image(wide), light, false, 100);
    ok("a wide one isn't stretched", near(at(f, 0.2f, 0.5f), 255, 255, 255) && near(at(f, 0.5f, 0.35f), 0x3b, 0x6a, 0x08) && near(at(f, 0.5f, 0.65f), 0x3b, 0x6a, 0x08));

    // The same memory with other pixels in it is another icon.
    auto p = disc(0xffffffff);
    const auto one = image(p);
    p = disc(0xff101010);
    ok("new pixels at an old address: a new picture", image(p) != one && near(at(image(p), 0.5f, 0.5f), 16, 16, 16));
    return failed ? 1 : 0;
}
