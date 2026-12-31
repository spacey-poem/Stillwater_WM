#include "ui/kit/controls.hpp"
#include "ui/kit/key_nav.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkSurface.h"
#include <xkbcommon/xkbcommon-keysyms.h>

#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace stillwater::ui;
using namespace stillwater::ui::kit;

namespace {

void check(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "Assertion failed: " << msg << '\n';
        std::exit(1);
    }
}

Theme makeTheme() {
    Theme t;
    auto maps = std::make_shared<ThemeMaps>();
    Motion m;
    m.curve = {0, 0, 1, 1, 1, 1};
    m.firmCurve = {0, 0, 1, 1, 1, 1};
    m.duration = 200;
    m.firmDuration = 200;
    maps->motion["standard"] = m;
    maps->motion["quick"] = m;
    maps->motion["fade"] = m;
    t.maps = maps;
    return t;
}

float originPixelX(const Box &b, const SliderRange &r, float val) {
    const float availW = b.w - 2 * 6.f;
    const float pos = (val - r.from) / (r.to - r.from);
    return b.x + 6.f + 10.f + pos * (availW - 20.f);
}

void testDisabledByDefault() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(320, 100));
    const Box b{20, 30, 220, 26};
    SliderRange r{0, 100, 1, 30};

    check(!ui.sliderOrigins(), "sliderOrigins defaults to false");
    check(ui.origin("s") == nullptr, "origin() returns nullptr when disabled");

    auto frame = [&](uint64_t now) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        ui.begin(c, gpu, theme, now, 12, 320, 100);
        seekBar(ui, "s", b, {.range = r, .scaleShown = false});
        ui.end();
    };

    frame(0);
    ui.pointerMove(originPixelX(b, r, 80), b.cy());
    Event p = ui.press(Ui::kLeftButton);
    check(p.is("s"), "track press targets s");
    r.value = sliderValue(p, r);
    frame(16);
    ui.release(Ui::kLeftButton);
    frame(32);

    // Clicking where 30 was should hit the slider normally (not an alias).
    ui.pointerMove(originPixelX(b, r, 30), b.cy());
    check(ui.over() == "s", "no /origin alias when feature disabled");
}

void testSeekBarAndLevelSliderOriginFlow() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    ui.setSliderOrigins(true);
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(320, 100));
    const Box b{20, 30, 220, 26};
    SliderRange r{0, 100, 1, 0};

    auto frame = [&](uint64_t now, bool drawSeek = true, bool drawLevel = false) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        ui.begin(c, gpu, theme, now, 12, 320, 100);
        if (drawSeek) seekBar(ui, "seek", b, {.range = r, .scaleShown = false});
        if (drawLevel) levelSlider(ui, "lvl", {20, 30, 220, 34}, {.range = r});
        ui.end();
    };

    // Frame 1 with placeholder 0, then async load arrives with 35 before user touches it.
    frame(0);
    r.value = 35;
    frame(16);
    check(ui.origin("seek") && !ui.origin("seek")->locked, "origin unlocked before interaction");
    check(std::fabs(ui.origin("seek")->value - 35.f) < 1e-4f, "origin tracks async load before lock");

    // User presses at 80; caller mutates r.value on Press before next paint!
    ui.pointerMove(originPixelX(b, r, 80), b.cy());
    Event p = ui.press(Ui::kLeftButton);
    check(p.kind == Event::Press && p.is("seek"), "press hits seek");
    r.value = sliderValue(p, r);
    check(std::fabs(r.value - 80.f) < 0.5f, "pressed value is ~80");
    frame(32);  // now ui.pressed("seek") is true, r.value is already 80
    check(ui.origin("seek")->locked, "origin locks on first press");
    check(std::fabs(ui.origin("seek")->value - 35.f) < 1e-4f, "origin preserves pre-press value 35");

    Event rel = ui.release(Ui::kLeftButton);
    check(rel.kind == Event::Release && rel.is("seek"), "release hits seek");
    frame(48);

    // Simulate scrolling off-screen / switching pages for several frames.
    frame(64, false, false);
    frame(80, false, false);
    check(ui.origin("seek") && ui.origin("seek")->locked, "origin survives end() eviction");
    check(std::fabs(ui.origin("seek")->value - 35.f) < 1e-4f, "origin value preserved across hidden frames");

    // Reappear: origin indicator should be hovered & clickable at 35.
    frame(96, true, false);
    const float ox = originPixelX(b, r, 35);
    ui.pointerMove(ox, b.cy());
    check(ui.over() == "seek/origin", "origin marker takes pointer over track");

    // Drag slightly off after pressing origin marker: drag() must stay suppressed,
    // Press and Release both emit for "seek" with value 35.
    Event op = ui.press(Ui::kLeftButton);
    check(op.kind == Event::Press && op.is("seek"), "alias press targets parent slider");
    check(std::fabs(sliderValue(op, r) - 35.f) < 1e-3f, "alias press maps back to origin 35");
    ui.pointerMove(ox + 25, b.cy());
    check(!ui.drag(), "alias suppresses drag");
    Event orel = ui.release(Ui::kLeftButton);
    check(orel.kind == Event::Release && orel.is("seek"), "alias release targets parent slider");
    check(std::fabs(sliderValue(orel, r) - 35.f) < 1e-3f, "alias release maps back to origin 35");

    r.value = sliderValue(orel, r);
    frame(112, true, false);
    ui.pointerMove(ox, b.cy());
    check(ui.over() == "seek", "origin marker hides once value returns to origin");

    // Also verify clearOrigins() and reset().
    ui.clearOrigins();
    check(!ui.origin("seek")->set && !ui.origin("seek")->locked, "clearOrigins resets origin state");

    // LevelSlider works identically.
    r.value = 60;
    frame(128, false, true);
    const Box lb{20, 30, 220, 34};
    ui.pointerMove(originPixelX(lb, r, 20), lb.cy());
    Event lp = ui.press(Ui::kLeftButton);
    r.value = sliderValue(lp, r);
    frame(144, false, true);
    ui.release(Ui::kLeftButton);
    frame(160, false, true);
    check(ui.origin("lvl")->locked && std::fabs(ui.origin("lvl")->value - 60.f) < 1e-4f, "levelSlider locks pre-press origin");
    ui.pointerMove(originPixelX(lb, r, 60), lb.cy());
    check(ui.over() == "lvl/origin", "levelSlider exposes clickable origin marker");

    ui.reset();
    check(!ui.origin("lvl")->set, "reset clears origins");
}

void testThinSliderOptsOut() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    ui.setSliderOrigins(true);
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(320, 100));
    const Box b{20, 30, 220, 16};
    float v = 0.25f;

    auto frame = [&](uint64_t now) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        ui.begin(c, gpu, theme, now, 12, 320, 100);
        thinSlider(ui, "thin", b, {.value = v});
        ui.end();
    };

    frame(0);
    ui.pointerMove(b.x + b.w * 0.8f, b.cy());
    ui.press(Ui::kLeftButton);
    v = 0.8f;
    frame(16);
    ui.release(Ui::kLeftButton);
    frame(32);

    ui.pointerMove(b.x + b.w * 0.25f, b.cy());
    check(ui.over() == "thin", "thinSlider must not register /origin marker");
}

void testAliasReleaseAfterMarkerHidesAndTickPriority() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    ui.setSliderOrigins(true);
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(320, 120));
    const Box b{20, 30, 220, 24};  // tight gradient-slider height
    SliderRange r{0, 100, 5, 50};  // directly on the 50% tick mark

    auto frame = [&](uint64_t now) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        ui.begin(c, gpu, theme, now, 12, 320, 120);
        seekBar(ui, "appear/slider/contrast", b, {.range = r, .scaleStep = 50, .scaleShown = true, .scaleAlways = true});
        ui.end();
    };

    frame(0);
    // Move away from 50 to 90.
    ui.pointerMove(originPixelX(b, r, 90), b.cy());
    Event p = ui.press(Ui::kLeftButton);
    r.value = sliderValue(p, r);
    ui.release(Ui::kLeftButton);
    frame(16);
    check(std::fabs(ui.origin("appear/slider/contrast")->value - 50.f) < 1e-4f, "origin locked at 50");

    // Origin marker wins over /tick/50 and has generous hit box (+12 px sideways & above dot).
    const float ox = originPixelX(b, r, 50);
    ui.pointerMove(ox + 12.f, b.cy() - 8.f);
    check(ui.over() == "appear/slider/contrast/origin", "generous hit box hits /origin on dot");
    ui.pointerMove(ox, b.cy() + 6.f);
    check(ui.over() == "appear/slider/contrast/origin", "/origin wins priority over overlapping /tick/50");

    // Real single click: frame renders BETWEEN Press and Release so /origin vanishes before Release.
    Event op = ui.press(Ui::kLeftButton);
    check(op.kind == Event::Press && op.is("appear/slider/contrast"), "origin press emits parent Press");
    r.value = sliderValue(op, r);
    check(std::fabs(r.value - 50.f) < 1e-3f, "draft reverted to 50 on Press");
    frame(32);  // marker is now hidden and removed from live_
    Event orel = ui.release(Ui::kLeftButton);
    check(orel.kind == Event::Release && orel.is("appear/slider/contrast"),
          "origin release still commits parent Release after marker hid");
    check(std::fabs(sliderValue(orel, r) - 50.f) < 1e-3f, "origin release carries exact origin value 50");
}

void testKeyboardNavigationAndBackspaceReset() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    ui.setSliderOrigins(true);
    ui.setAccess(true, Ui::kForKeyboard);
    ui.setFocusable(true);
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(320, 120));
    const Box b{20, 30, 220, 26};
    SliderRange r{0, 100, 5, 40};
    bool dirty = false;

    KeyNav nav(ui, dirty,
               {
                   .rules = [&] {
                       FocusMap::Rules rules;
                       rules.order = {"content"};
                       return rules;
                   },
                   .home = "content",
                   .button = [&](SkPoint, uint32_t btn, bool down) {
                       const Event e = down ? ui.press(btn) : ui.release(btn);
                       if (e && e.is("kb/slider")) r.value = sliderValue(e, r);
                   },
                   .key = [&](uint32_t sym, uint32_t mods, const std::string &utf8) { nav.key(sym, mods, utf8); },
                   .typing = [&] { return false; },
                   .stopTyping = [&] {},
                   .selectAll = [&] {},
                   .inTerminal = [&] { return false; },
                   .terminal = [&](bool) {},
                   .reveal = [&](const FocusMap &, int) {},
               });

    auto frame = [&](uint64_t now) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        nav.sync();
        ui.begin(c, gpu, theme, now, 12, 320, 120);
        {
            Ui::Group g(ui, "content", Role::Panel, "Content");
            seekBar(ui, "kb/slider", b, {.range = r, .scaleShown = false});
        }
        ui.end();
        dirty = false;
        nav.painted();
    };

    frame(0);
    // Focus the slider via Tab.
    check(nav.key(XKB_KEY_Tab, 0, ""), "Tab focuses slider");
    frame(16);

    // Arrow Right steps from 40 -> 45 synchronously (no frame between Press and Release).
    check(nav.key(XKB_KEY_Right, 0, ""), "Right arrow steps slider");
    check(std::fabs(r.value - 45.f) < 1e-3f, "Right arrow moved slider to 45");
    check(ui.origin("kb/slider")->locked && std::fabs(ui.origin("kb/slider")->value - 40.f) < 1e-4f,
          "synchronous KeyNav Press locks pre-press origin 40");
    frame(32);

    // Step again to 50, origin stays at 40.
    check(nav.key(XKB_KEY_Right, 0, ""), "second Right arrow steps slider");
    check(std::fabs(r.value - 50.f) < 1e-3f, "slider now at 50");
    check(std::fabs(ui.origin("kb/slider")->value - 40.f) < 1e-4f, "origin stays 40");
    frame(48);

    // BackSpace resets focused slider straight back to 40.
    check(nav.key(XKB_KEY_BackSpace, 0, ""), "BackSpace resets focused slider");
    check(std::fabs(r.value - 40.f) < 1e-3f, "BackSpace restored slider to origin 40");
}

}  // namespace

int main() {
    testDisabledByDefault();
    testSeekBarAndLevelSliderOriginFlow();
    testThinSliderOptsOut();
    testAliasReleaseAfterMarkerHidesAndTickPriority();
    testKeyboardNavigationAndBackspaceReset();
    std::cout << "slider_origin_test passed\n";
    return 0;
}
