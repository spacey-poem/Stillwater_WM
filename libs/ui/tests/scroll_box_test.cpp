#include "ui/kit/scroll_box.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include <cassert>
#include <cmath>
#include <cstdio>

using namespace stillwater::ui;
using namespace stillwater::ui::kit;

static bool approx(double a, double b, double eps = 1e-4) {
    return std::abs(a - b) <= eps;
}

int main() {
    // 1. scrollDelta normalization at 1.0x and 1.5x
    assert(approx(scrollDelta(15.0, 120, 0), 48.0));
    assert(approx(scrollDelta(22.5, 180, 0), 72.0));
    assert(approx(scrollDelta(-22.5, -180, 0), -72.0));
    // Touchpad (source = 1) uses raw dy
    assert(approx(scrollDelta(6.5, 0, 1), 6.5));
    // Wheel fallback when v120 == 0 uses raw dy
    assert(approx(scrollDelta(22.5, 0, 0), 22.5));

    // 2. ScrollBox FBO tile caching & wheel stepping
    GpuEnv env;
    env.log = [](int, const std::string &) {};
    Gpu gpu(env);
    Theme theme;
    sk_sp<SkSurface> surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(400, 300));
    assert(surf != nullptr);

    ScrollBox box;
    int drawCalls = 0;
    auto drawContent = [&](Ui &tu) {
        ++drawCalls;
        fill(tu, {0, 0, 400, 900}, 0, tu.pal().primary);
    };

    Ui ui;
    // Frame 1: initial draw -> rasterizes visible tile(s)
    ui.begin(surf->getCanvas(), gpu, theme, 1000, 12.f, 400.f, 300.f);
    box.draw(ui, "test", {0, 0, 400, 300}, 900.f, 12345ULL, drawContent);
    ui.end();
    assert(drawCalls == 1);
    assert(approx(box.maxScroll(), 600.f));

    // Frame 2: same hash -> served from FBO cache (drawContent NOT called)
    ui.begin(surf->getCanvas(), gpu, theme, 1016, 12.f, 400.f, 300.f);
    box.draw(ui, "test", {0, 0, 400, 300}, 900.f, 12345ULL, drawContent);
    ui.end();
    assert(drawCalls == 1);

    // Wheel 1 notch at 1.5x (v120 = 180 -> 72 px target, well under 300 px viewport)
    box.wheel(22.5, 180, 0);
    assert(approx(box.target(), 72.f));
    assert(box.animating());

    // Frame 3: scrolling within cached tile -> still no re-rasterization
    ui.begin(surf->getCanvas(), gpu, theme, 1032, 12.f, 400.f, 300.f);
    box.draw(ui, "test", {0, 0, 400, 300}, 900.f, 12345ULL, drawContent);
    ui.end();
    assert(drawCalls == 1);
    assert(box.scroll() > 0.f && box.scroll() <= 72.f);

    // Frame 4: hash changed -> re-rasterizes
    ui.begin(surf->getCanvas(), gpu, theme, 1048, 12.f, 400.f, 300.f);
    box.draw(ui, "test", {0, 0, 400, 300}, 900.f, 99999ULL, drawContent);
    ui.end();
    assert(drawCalls == 2);

    std::printf("scroll_box_test: all assertions passed\n");
    return 0;
}
