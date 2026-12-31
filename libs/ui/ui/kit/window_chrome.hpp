// A window's titlebar, the same on every window of ours: Files, Settings, plugin apps' frames (tools/app-host/frame.cpp) and
// the bar over other programs' windows (shell_ui/base/window_frame.cpp).
//
//   window buttons  round, at the left or the right end or some at each, as Theme::windowButtons says (util/window_buttons.hpp).
//                   Nothing else may assume where they are: ask windowButtonsEnd() or barSlots().
//   tools           on the bar's glass, in capsules: one round one (toolButton) or several together (ToolGroup).
//   the ground      `split`: the side pane goes up to the window's top, its own header in its own material, a seam all the way
//                   down; else ("shelf") the bar runs over it. Folded to a rail the pane has no header of its own: the bar runs over both,
//                   so buttons at the left end stay where they are, however narrow the rail.
#pragma once

#include "ui/kit/controls.hpp"

#include <string>

namespace stillwater::ui::kit {

constexpr float kBarH = 52;
constexpr float kWindowButtonEdge = 12;
// The style's: how wide one's place is, and from one place's start to the next one's.
struct WindowButtonPlaces { float w = 28, step = 36; };
WindowButtonPlaces windowButtonPlaces(const Style &s);
constexpr float kTool = 36, kToolY = (kBarH - kTool) / 2;

// ── Window buttons ──
struct WindowButtonsSpec {
    std::string minimize = "minimize", maximize = "maximize", close = "close";  // their ids
    bool maximized = false, focused = true;
    bool closeOnly = false;  // a popout's window
    // Tooltips and what a screen reader says.
    std::string minimizeTip = "Minimize", maximizeTip = "Maximize", restoreTip = "Restore", closeTip = "Close";
};
// One of them in its place's middle. `marks`: how much its mark shows, 0..1; `lit`: under the pointer .5, pressed 1.
void windowButton(Ui &ui, winbuttons::Button b, float cx, float cy, bool maximized, bool focused, float marks, float lit);
void windowButtons(Ui &ui, float W, const WindowButtonsSpec &s);
// How far they reach in from that end of the bar; 0: none there.
float windowButtonsEnd(const Theme &t, bool left, bool closeOnly = false);

// ── Tools on a bar ──
Rgba toolGround(const Palette &p);
// One on a round ground (the ground is left out where the spec has a fill of its own: checked).
void toolButton(Ui &ui, const std::string &id, float x, IconButtonSpec s);
// Several in one capsule: ToolGroup g(ui, x, 3); g.add("nav/back", {...}); ...
class ToolGroup {
public:
    static constexpr float kW = 34, kH = 30, kPad = 3, kGap = 2;
    static float width(int n) { return n > 0 ? 2 * kPad + float(n) * kW + float(n - 1) * kGap : 0.f; }
    ToolGroup(Ui &ui, float x, int n);
    // Where the button went.
    Box add(const std::string &id, IconButtonSpec s);

private:
    Ui &ui_;
    float x_;
};

// A row chosen in a side pane: a neutral wash; its icon has the accent (ListRowSpec::quiet).
Rgba quietSelection(const Palette &p);

// ── A bar over a side pane and the content ──
struct BarSlots {
    float toggleX = 0;             // the pane's fold button (kTool wide)
    float titleX = 0, titleW = 0;  // the app's name, between the buttons and the fold button
    bool titleIcon = true;         // room for the app's icon before it (no buttons there)
    float mainX = 0, mainRight = 0;  // the content's part of the bar
};
// `contentLeft`: where the content begins now; `docked`: 1 the pane is open .. 0 a rail.
BarSlots barSlots(const Theme &t, float W, float contentLeft, float docked, bool toggle = true, bool closeOnly = false);

struct BarGround {
    float W = 0, contentLeft = 0, docked = 0;
    bool split = true;
    Rgba bar, side;  // the bar's material (barMaterial) and the side pane's
    Rgba seam;
};
void barGround(Ui &ui, const BarGround &g);
// A titlebar's ground and the line under it, by the style, else the theme.
Rgba barMaterial(Ui &ui, bool focused, float opacity);
Rgba barSeam(Ui &ui, float strength);

}  // namespace stillwater::ui::kit
