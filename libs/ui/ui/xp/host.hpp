#pragma once
// What the bar and the control sheet tell the experimental Stage (docs/xp-ui.md) when it owns
// the one canvas: they keep their layout, hover and drawing, and hand over everything that
// touched a node of their own (damage, catch rects, the sheet's reveal).
#include "stillwater/plugin.hpp"

#include <vector>

namespace stillwater::ui::xp {

class BarSink {
public:
    virtual ~BarSink() = default;
    // Canvas texture px; nullptr: all of the bar.
    virtual void barDamage(const ms_rect *r) = 0;
    // Where the bar takes the pointer (logical px); `on` false: none of it.
    virtual void barCatch(const std::vector<ms_rect> &rects, bool on) = 0;
};

class SheetHost {
public:
    virtual ~SheetHost() = default;
    virtual void sheetOpen(const struct SheetSpec &spec) = 0;
    virtual void sheetClose() = 0;
    virtual void sheetHeight(float h) = 0;
    virtual void sheetDamage() = 0;  // the sheet's content changed
    virtual void sheetGone() = 0;    // the popout dropped its sheet at once
};

// The sheet, as the Stage grows it: where it hangs, how tall it ends, where it grows from.
struct SheetSpec {
    ms_rect panel{};        // logical px on the screen (h: the tallest it gets)
    ms_rect origin{};       // the button it grows out of (w 0: none)
    float boxH = 0;         // the height it ends at
    float radius = 18;
};

}  // namespace stillwater::ui::xp
