#include "ui/kit/controls.hpp"
#include "ui/skia_gpu.hpp"
#include "util/i18n.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkSurface.h"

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

uint8_t alphaAt(const sk_sp<SkSurface> &surf, int x, int y) {
    uint32_t px = 0;
    SkImageInfo ii = SkImageInfo::Make(1, 1, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    surf->readPixels(ii, &px, 4, x, y);
    return uint8_t((px >> 24) & 0xFF);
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
    t.maps = maps;
    return t;
}

void testHoverRipple() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(240, 80));
    const Box b{20, 20, 200, 40};
    const Rgba col{1, 1, 1, 1};

    auto renderFrame = [&](uint64_t now) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        ui.begin(c, gpu, theme, now, 12, 240, 80);
        stateLayer(ui, "btn", b, 8, col, {.zoomHover = true});
        ui.end();
    };

    // Frame 1: register hit box (unhovered)
    renderFrame(0);
    check(alphaAt(surf, 30, 40) == 0, "initially unlit");

    // Pointer enters near left edge (30, 40)
    ui.pointerMove(30, 40);
    renderFrame(10);   // enters, starts at t=10
    renderFrame(60);   // 50ms into 200ms (25% radius)
    check(alphaAt(surf, 30, 40) > 0, "near enter pointer is lit");
    check(alphaAt(surf, 210, 40) == 0, "far right edge not yet lit");

    // Pointer moves while still < 100% -> ripple follows pointer
    ui.pointerMove(180, 40);
    renderFrame(110);  // 100ms into 200ms (50% radius, now centered at 180,40)
    check(alphaAt(surf, 180, 40) > 0, "new pointer position is lit");

    // Settle to 100%
    renderFrame(220);
    check(alphaAt(surf, 30, 40) > 0 && alphaAt(surf, 210, 40) > 0, "100% fills whole box");

    // Pointer leaves at right edge (225, 40) -> clamped to (220, 40)
    ui.pointerMove(225, 40);
    renderFrame(230);  // leave starts
    renderFrame(330);  // 100ms into 200ms leave: hole from (220,40) has radius ~50% of ~201px = ~100px
    check(alphaAt(surf, 210, 40) == 0, "hole clears near exit point");
    check(alphaAt(surf, 30, 40) > 0, "far end still visible while fading with hole");

    // Finish leave
    renderFrame(500);
    check(alphaAt(surf, 30, 40) == 0 && alphaAt(surf, 210, 40) == 0, "fully faded after leave");
    std::cout << "testHoverRipple: passed\n";
}

void testCenterFillSelection() {
    Gpu gpu(GpuEnv{});
    Ui ui;
    const Theme theme = makeTheme();
    auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(240, 80));
    const Box b{20, 20, 200, 40};
    const Rgba col{0.2f, 0.6f, 1.0f, 1.0f};
    bool selected = false;

    auto renderFrame = [&](uint64_t now) {
        SkCanvas *c = surf->getCanvas();
        c->clear(SK_ColorTRANSPARENT);
        ui.begin(c, gpu, theme, now, 12, 240, 80);
        ui.hit("item", b, 8, kClick);
        centerFill(ui, "item#sel", b, selected, col, 8);
        ui.end();
    };

    // Frame 1: unselected
    renderFrame(0);
    check(alphaAt(surf, 30, 40) == 0, "unselected initially");

    // Click near left edge (30, 40) to select
    ui.pointerMove(30, 40);
    ui.press(Ui::kLeftButton);
    auto ev = ui.release(Ui::kLeftButton);
    check(ev.kind == Event::Click, "click registered");
    selected = true;
    renderFrame(10);   // transition starts at clicked point (30, 40)
    renderFrame(60);   // 25% into fill
    check(alphaAt(surf, 30, 40) > 200, "clicked point is filled");
    check(alphaAt(surf, 210, 40) == 0, "far end not yet filled");

    // Settle
    renderFrame(250);
    check(alphaAt(surf, 210, 40) > 200, "fully filled");

    // Click near right edge (210, 40) to deselect -> expanding hole from (210, 40)
    ui.pointerMove(210, 40);
    ui.press(Ui::kLeftButton);
    ev = ui.release(Ui::kLeftButton);
    check(ev.kind == Event::Click, "second click registered");
    selected = false;
    renderFrame(260);  // deselection starts
    renderFrame(310);  // 25% into deselection
    check(alphaAt(surf, 210, 40) == 0, "clicked deselection point cleared by expanding hole");
    check(alphaAt(surf, 30, 40) > 200, "far end still filled during expanding hole");

    // Settle
    renderFrame(500);
    check(alphaAt(surf, 30, 40) == 0, "fully cleared");

    // Non-click selection -> starts from center (120, 40)
    ui.pointerLeave();
    selected = true;
    renderFrame(510);
    renderFrame(560);  // 25% of maxDist (~102px) = ~25px from center (120, 40)
    check(alphaAt(surf, 120, 40) > 200, "center filled on non-click selection");
    check(alphaAt(surf, 30, 40) == 0, "left edge not yet filled on center selection");

    // Settle, then non-click deselection -> hole from center (120, 40)
    renderFrame(750);
    selected = false;
    renderFrame(760);
    renderFrame(810);
    check(alphaAt(surf, 120, 40) == 0, "center cleared first on non-click deselection");
    check(alphaAt(surf, 30, 40) > 200, "left edge still filled during center deselection");

    std::cout << "testCenterFillSelection: passed\n";
}

void testRtlMirroring() {
    auto ii = SkImageInfo::Make(280, 64, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    sk_sp<SkSurface> surf = SkSurfaces::Raster(ii);
    SkCanvas *c = surf->getCanvas();
    GpuEnv env{[](const char *) -> void * { return nullptr; }, [](int, const std::string &) {}};
    Gpu gpu(env);
    Theme theme = makeTheme();
    Ui ui;
    Box rowBox{10, 10, 260, 40};

    stillwater::i18n::globalCatalog().clear();
    check(!isRtl(), "default catalog is LTR");
    check(resolveAlign(Align::Start) == Align::Left, "LTR Align::Start resolves Left");
    check(resolveAlign(Align::End) == Align::Right, "LTR Align::End resolves Right");

    ListRowSpec rowSpec;
    rowSpec.icon = "language";
    rowSpec.trailingWidth = 44.f;
    rowSpec.text = "Display Language";

    c->clear(SK_ColorTRANSPARENT);
    ui.begin(c, gpu, theme, 0, 12, 280, 64);
    Box ltrSlot = listRow(ui, "row_ltr", rowBox, rowSpec);
    ui.end();
    check(ltrSlot.x > rowBox.cx(), "LTR trailing slot sits on right half of row");

    stillwater::i18n::globalCatalog().loadJson(R"({"locale":"ar_SA","direction":"rtl","messages":{"k":"v"}})");
    check(isRtl(), "Arabic catalog sets activeRtl()");
    check(resolveAlign(Align::Start) == Align::Right, "RTL Align::Start resolves Right");
    check(resolveAlign(Align::End) == Align::Left, "RTL Align::End resolves Left");

    rowSpec.text = "لغة العرض";
    c->clear(SK_ColorTRANSPARENT);
    ui.begin(c, gpu, theme, 16, 12, 280, 64);
    Box rtlSlot = listRow(ui, "row_rtl", rowBox, rowSpec);
    ui.end();
    check(rtlSlot.x < rowBox.cx(), "RTL trailing slot mirrors to left half of row");
    check(std::abs((rowBox.right() - rtlSlot.right()) - (ltrSlot.x - rowBox.x)) < 0.01f,
          "RTL trailing slot is exact horizontal mirror of LTR slot");

    stillwater::i18n::globalCatalog().clear();
    std::cout << "testRtlMirroring: passed\n";
}

}  // namespace

int main() {
    testHoverRipple();
    testCenterFillSelection();
    testRtlMirroring();
    return 0;
}
