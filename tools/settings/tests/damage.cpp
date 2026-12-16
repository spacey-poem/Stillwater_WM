#include "ui/kit/frame_damage.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkImageFilters.h"

#include <cassert>
#include <cstdlib>
#include <iostream>
#include <vector>

using namespace stillwater::ui::kit;

void check(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "Assertion failed: " << msg << '\n';
        std::exit(1);
    }
}

void testEglRectFlip() {
    const int surfaceH = 800;

    // Normal rect: [10, 20] to [110, 70] (w=100, h=50)
    SkIRect r1 = SkIRect::MakeXYWH(10, 20, 100, 50);
    int out1[4];
    FrameDamage::flipToEgl(r1, surfaceH, out1);
    check(out1[0] == 10, "flip x");
    check(out1[1] == 800 - 70, "flip y (800 - 70 = 730)");
    check(out1[2] == 100, "flip w");
    check(out1[3] == 50, "flip h");

    // Top-left corner: [0, 0, 32, 32]
    SkIRect rTop = SkIRect::MakeXYWH(0, 0, 32, 32);
    int outTop[4];
    FrameDamage::flipToEgl(rTop, surfaceH, outTop);
    check(outTop[0] == 0, "flip top corner x");
    check(outTop[1] == 800 - 32, "flip top corner y = 768");
    check(outTop[2] == 32 && outTop[3] == 32, "flip top corner size");

    // Bottom-left corner: [0, 768, 32, 32]
    SkIRect rBot = SkIRect::MakeXYWH(0, 768, 32, 32);
    int outBot[4];
    FrameDamage::flipToEgl(rBot, surfaceH, outBot);
    check(outBot[0] == 0, "flip bot corner x");
    check(outBot[1] == 800 - 800, "flip bot corner y = 0");
    check(outBot[2] == 32 && outBot[3] == 32, "flip bot corner size");

    std::cout << "testEglRectFlip: passed\n";
}

void testTileDiffAndBufferAge() {
    FrameDamage damage;
    const float W = 640.f, H = 480.f, S = 1.0f;
    const SkIRect fullWindow = SkIRect::MakeWH(640, 480);

    // Frame 1: initial frame -> whole window must be damaged
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        const SkRegion &repaint = damage.end(0);
        check(!repaint.isEmpty(), "Frame 1 repaint not empty");
        check(repaint.getBounds() == fullWindow, "Frame 1 damages whole window");
    }

    // Frame 2: identical drawing -> no damage!
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        const SkRegion &repaint = damage.end(1);
        check(repaint.isEmpty(), "Frame 2 repaint is empty when nothing changes");
        check(damage.frameDamageRegion().isEmpty(), "Frame 2 frame damage is empty");

        // paint() should report false and empty damageRects
        auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(640, 480));
        std::vector<int> rects;
        bool painted = damage.paint(surf.get(), rects);
        check(!painted, "paint() returns false for empty repaint");
        check(rects.empty(), "damageRects empty");
    }

    // Frame 3: small hover box drawn at (100, 100, 20, 20)
    // Touches tile col 100/32 = 3, row 100/32 = 3 (pixels [96..128])
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        SkPaint hp;
        hp.setColor(SK_ColorRED);
        c->drawRect(SkRect::MakeXYWH(100.f, 100.f, 20.f, 20.f), hp);

        const SkRegion &repaint = damage.end(1); // age 1: current frame damage only
        check(!repaint.isEmpty(), "Frame 3 has damage");
        check(repaint.getBounds() != fullWindow, "Frame 3 does NOT damage whole window");

        // The damaged tile should be [96, 96, 128, 128]
        SkIRect expectedTile = SkIRect::MakeXYWH(96, 96, 32, 32);
        check(repaint.getBounds() == expectedTile, "Frame 3 damages exactly tile [96, 96, 128, 128]");

        auto surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(640, 480));
        std::vector<int> rects;
        bool painted = damage.paint(surf.get(), rects);
        check(painted, "paint() returns true for non-empty repaint");
        check(rects.size() == 4, "One EGL damage rect produced");
        check(rects[0] == 96 && rects[2] == 32 && rects[3] == 32, "Rect dimensions match");
        check(rects[1] == 480 - 128, "Flipped bottom-left y match");
    }

    // Frame 4: move hover box from (100, 100) to (200, 200)
    // Both old tile [96, 96] and new tile [192, 192] should be damaged
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        SkPaint hp;
        hp.setColor(SK_ColorRED);
        c->drawRect(SkRect::MakeXYWH(200.f, 200.f, 20.f, 20.f), hp);

        const SkRegion &repaint = damage.end(1);
        check(repaint.contains(100, 100), "Old hover tile is damaged");
        check(repaint.contains(200, 200), "New hover tile is damaged");
        check(!repaint.contains(10, 10), "Far away tile [10, 10] is not damaged");
        check(!repaint.contains(300, 300), "Far away tile [300, 300] is not damaged");
    }

    // Test buffer age:
    // With age == 2, repaint must union frame 4 damage with frame 3 damage
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        SkPaint hp;
        hp.setColor(SK_ColorGREEN);
        c->drawRect(SkRect::MakeXYWH(300.f, 300.f, 20.f, 20.f), hp);

        const SkRegion &repaint = damage.end(2); // age 2: this frame + previous frame
        check(repaint.contains(300, 300), "Current frame tile (300, 300) included");
        check(repaint.contains(200, 200), "Previous frame tile (200, 200) included");
    }

    // Test age 0: full window
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        const SkRegion &repaint = damage.end(0);
        check(repaint.getBounds() == fullWindow, "Age 0 repaints full window");
    }

    // Test resize: full window
    {
        damage.begin(800.f, 600.f, 1.0f);
        const SkRegion &repaint = damage.end(1);
        check(repaint.getBounds() == SkIRect::MakeWH(800, 600), "Resize damages full window");
    }

    std::cout << "testTileDiffAndBufferAge: passed\n";
}

void testBackdropFilter() {
    FrameDamage damage;
    const float W = 640.f, H = 480.f, S = 1.0f;

    // Frame 1: baseline with background content and a backdrop filter layer (glass card) at (200, 200, 200, 100)
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint bp;
        bp.setColor(SK_ColorWHITE);
        c->drawRect(SkRect::MakeWH(W, H), bp);

        // Backdrop filter card
        SkRect cardBounds = SkRect::MakeXYWH(200.f, 200.f, 200.f, 100.f);
        auto blur = SkImageFilters::Blur(10.f, 10.f, SkTileMode::kClamp, nullptr);
        SkCanvas::SaveLayerRec layer;
        layer.fBounds = &cardBounds;
        layer.fBackdrop = blur.get();
        c->saveLayer(layer);
        SkPaint tint;
        tint.setColor(0x80ff0000);
        c->drawRect(cardBounds, tint);
        c->restore();

        damage.end(0);
    }

    // Frame 2: change content behind the glass card at (220, 220)
    {
        SkCanvas *c = damage.begin(W, H, S);
        SkPaint bp;
        bp.setColor(SK_ColorWHITE);
        c->drawRect(SkRect::MakeWH(W, H), bp);

        // Small change underneath the card
        SkPaint dot;
        dot.setColor(SK_ColorBLACK);
        c->drawRect(SkRect::MakeXYWH(220.f, 220.f, 10.f, 10.f), dot);

        SkRect cardBounds = SkRect::MakeXYWH(200.f, 200.f, 200.f, 100.f);
        auto blur = SkImageFilters::Blur(10.f, 10.f, SkTileMode::kClamp, nullptr);
        SkCanvas::SaveLayerRec layer;
        layer.fBounds = &cardBounds;
        layer.fBackdrop = blur.get();
        c->saveLayer(layer);
        SkPaint tint;
        tint.setColor(0x80ff0000);
        c->drawRect(cardBounds, tint);
        c->restore();

        const SkRegion &repaint = damage.end(1);
        // The entire glass card [200, 200, 400, 300] must be damaged!
        check(repaint.contains(205, 205), "Card top-left covered");
        check(repaint.contains(390, 290), "Card bottom-right covered");
        check(repaint.contains(300, 250), "Card center covered");
    }

    std::cout << "testBackdropFilter: passed\n";
}

// A frame that changed nothing isn't swapped, so it must not count as a buffer: after
// change A, an unchanged frame, then change B on a back buffer of age 2 (it last showed the frame
// before A), the repaint covers both A and B.
void testUnchangedFrameKeepsHistory() {
    FrameDamage damage;
    const float W = 640.f, H = 480.f;
    auto frame = [&](float boxX, int age) -> const SkRegion & {
        SkCanvas *c = damage.begin(W, H, 1.f);
        SkPaint p;
        p.setColor(SK_ColorBLUE);
        c->drawRect(SkRect::MakeWH(W, H), p);
        if (boxX >= 0) {
            SkPaint hp;
            hp.setColor(SK_ColorRED);
            c->drawRect(SkRect::MakeXYWH(boxX, 100.f, 20.f, 20.f), hp);
        }
        return damage.end(age);
    };
    frame(-1, 0);                                   // first frame: all of it
    check(frame(100, 1).contains(105, 105), "A");   // change A (tile at 96)
    check(frame(100, 2).isEmpty(), "an unchanged frame repaints nothing, even on an older buffer");
    const SkRegion &r = frame(300, 2);              // change B (tile at 288), the buffer from before A
    check(r.contains(305, 105), "B repainted");
    check(r.contains(105, 105), "A repainted too: the age-2 buffer never had it");
    std::cout << "testUnchangedFrameKeepsHistory: passed\n";
}

int main() {
    testEglRectFlip();
    testTileDiffAndBufferAge();
    testBackdropFilter();
    testUnchangedFrameKeepsHistory();
    std::cout << "All FrameDamage unit tests passed!\n";
    return 0;
}
