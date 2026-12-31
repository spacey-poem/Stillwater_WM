// The bar as a part of its own (docs/split-plan.md section 19): it owns the bar's view and knows whether that
// has drawn. It is made, dropped and made again without the rest of the UI (Interface::skiaBarMake / skiaBarRemake
// in glue/bar_part_glue.cpp); who only asks the bar something uses it as the pointer it once was.
#ifndef STILLWATER_PARTS_BAR_PART_HPP
#define STILLWATER_PARTS_BAR_PART_HPP

#include "stillwater/plugin.h"

namespace stillwater::ui {
class BarView;
}

namespace stillwater::iface {

class BarPart {
public:
    BarPart() = default;
    BarPart(const BarPart &) = delete;
    BarPart &operator=(const BarPart &) = delete;
    ~BarPart() { drop(); }

    ui::BarView *view() const { return view_; }
    operator ui::BarView *() const { return view_; }
    ui::BarView *operator->() const { return view_; }

    void put(ui::BarView *view);     // takes it over; the one before goes
    void drop(bool keepNodes = false);  // keepNodes: they are handed on to the next version

    // Its canvas's paint: false if `node` isn't the bar's. `proof`: a paint is one that is seen (in the core, which asks for
    // it by the node). In a process of its own it isn't: a canvas the core doesn't have is painted as well.
    bool paint(ms_handle node, const ms_canvas_target &t, bool proof);
    // A frame of the core's shows this canvas (Plugin::onCanvasShown).
    void shown(ms_handle node);

    // The health check, asked every second while waiting(): a bar that hasn't been seen for kUnseen since it was made draws into nothing.
    // Only the first time counts: later paints may rightly stay away (nothing changes, a screen that is off).
    // mayDraw: nothing keeps it from being seen now.
    bool dead(bool mayDraw, uint64_t nowMs);
    bool waiting() const { return view_ && !drawn_ && told_ && tries_ < kTries; }
    // One more try at making it again: false after kTries that drew nothing, until one draws.
    bool again();

    bool drawn() const { return drawn_; }
    int tries() const { return tries_; }
    unsigned remade() const { return remade_; }

private:
    void seen();
    static constexpr uint64_t kUnseen = 6000;
    static constexpr int kTries = 3;
    ui::BarView *view_ = nullptr;
    bool drawn_ = false;
    bool told_ = false;  // that a canvas was seen is said here (a process older than this version doesn't)
    int tries_ = 0;
    uint64_t since_ = 0;  // unseen since, 0: not counting
    unsigned remade_ = 0;
};

}  // namespace stillwater::iface

#endif
