#include "ui/kit/window_chrome.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::kit {

using winbuttons::Button;

namespace {
std::vector<Button> sideOf(const Theme &t, bool left, bool closeOnly) {
    std::vector<Button> b = left ? t.windowButtons.left : t.windowButtons.right;
    if (closeOnly) std::erase_if(b, [](Button x) { return x != Button::Close; });
    return b;
}
}  // namespace

WindowButtonPlaces windowButtonPlaces(const Style &s) { return {std::min(28.f, s.buttons.pitch), s.buttons.pitch}; }

float windowButtonsEnd(const Theme &t, bool left, bool closeOnly) {
    const size_t n = sideOf(t, left, closeOnly).size();
    const WindowButtonPlaces at = windowButtonPlaces(t.style ? *t.style : Style::builtin());
    return n ? kWindowButtonEdge + at.w + float(n - 1) * at.step : 0.f;
}

namespace {
// The style's own marks: a cross, a dash, two arrows' heads out to the corners (or in, to give the place back).
void drawnMark(Ui &ui, Button b, float cx, float cy, float size, bool maximized, Rgba ink) {
    const float r = size * .22f;
    SkPaint p;
    p.setAntiAlias(true), p.setColor4f({ink.r, ink.g, ink.b, ink.a});
    SkPathBuilder path;
    if (b == Button::Maximize) {
        const float e = r * 1.05f, gap = size * .07f;
        for (const float s : {-1.f, 1.f}) {
            const float out = maximized ? gap : e, in = maximized ? e : gap;
            path.moveTo(cx + s * out, cy + s * out).lineTo(cx + s * out, cy + s * (maximized ? in + gap : -in + gap)).lineTo(cx + s * (maximized ? in + gap : -in + gap), cy + s * out).close();
        }
    } else {
        p.setStyle(SkPaint::kStroke_Style), p.setStrokeWidth(std::max(1.2f, size * .11f)), p.setStrokeCap(SkPaint::kRound_Cap);
        const float a = b == Button::Close ? r * .85f : r * 1.15f, d = b == Button::Close ? a : 0;
        path.moveTo(cx - a, cy - d).lineTo(cx + a, cy + d);
        if (b == Button::Close) path.moveTo(cx - a, cy + d).lineTo(cx + a, cy - d);
    }
    ui.canvas()->drawPath(path.detach(), p);
}
}  // namespace

void windowButton(Ui &ui, Button b, float cx, float cy, bool maximized, bool focused, float marks, float lit) {
    const Palette &P = ui.pal();
    const Style::WindowButtons &w = ui.style().buttons;
    const Box round{cx - w.size / 2, cy - w.size / 2, w.size, w.size};
    const float r = ui.style().corners.tools.of(ui.windowRadius(), w.size);
    const std::optional<Style::Look> &look = !focused && w.away && marks < .5f ? w.away : w.look[int(b)];
    Rgba ink = focused ? P.colorOnSurface : P.colorOnSurfaceVariant;
    if (look) {
        const Style::Colours c = Style::colours(*look, P);
        fill(ui, round, r, c.ground);
        if (lit > 0) fill(ui, round, r, fade(c.wash, (look->press >= 0 ? look->press : ui.style().states.press) * lit));
        if (c.line.a > 0 && look->width > 0) rect(ui, round, r, {0, 0, 0, 0}, look->width, c.line);
        ink = c.glyph;
    } else {
        fill(ui, round, r, fade(ink, (focused ? .09f : .05f) + .14f * lit));
    }
    if (marks <= .01f) return;
    ink = fade(ink, marks);
    if (w.drawnMarks) return drawnMark(ui, b, cx, cy, w.size, maximized, ink);
    const char *icon = b == Button::Minimize ? "remove" : b == Button::Maximize ? (maximized ? "filter_none" : "crop_square") : "close";
    glyph(ui, icon, cx, cy, (b == Button::Maximize && maximized ? 14.f : 16.f) * w.size / 28, ink);
}

void windowButtons(Ui &ui, float W, const WindowButtonsSpec &s) {
    const WindowButtonPlaces at = windowButtonPlaces(ui.style());
    const float gap = at.step - at.w;
    struct One { Button b; const std::string &id; float x; };
    std::vector<One> all;
    bool near = false;
    for (const bool left : {true, false}) {
        const auto side = sideOf(ui.theme(), left, s.closeOnly);
        float x = left ? kWindowButtonEdge : W - windowButtonsEnd(ui.theme(), false, s.closeOnly);
        for (size_t i = 0; i < side.size(); ++i, x += at.step) {
            const Button b = side[i];
            const std::string &id = b == Button::Minimize ? s.minimize : b == Button::Maximize ? s.maximize : s.close;
            // A press takes the bar's whole height, up to the next button and to the window's edge.
            const float x0 = left && i == 0 ? 0.f : x - gap / 2;
            const float x1 = !left && i + 1 == side.size() ? W : x + at.w + gap / 2;
            near |= ui.hit(id, {x0, 0, x1 - x0, kBarH}, 0);
            all.push_back({b, id, x});
        }
    }
    for (const auto &[b, id, x] : all) {
        const float lit = ui.ease(id + "#lit", ui.pressed(id) ? 1.f : ui.hovered(id) ? .5f : 0.f, "quick");
        const float marks = ui.ease(id + "#marks", !ui.style().buttons.marksOnHover || near ? 1.f : 0.f, "quick");
        windowButton(ui, b, x + at.w / 2, kBarH / 2, s.maximized, s.focused, marks, lit);
        const std::string &tip = b == Button::Minimize ? s.minimizeTip : b == Button::Close ? s.closeTip : s.maximized ? s.restoreTip : s.maximizeTip;
        ui.tip(id, tip, Ui::TipSide::Below);
        if (ui.access()) ui.describe(id, {x, (kBarH - at.w) / 2, at.w, at.w}, {.role = Role::Button, .name = tip});
    }
}

Rgba barMaterial(Ui &ui, bool focused, float opacity) { return fade(ui.style().barGround(ui.pal(), focused), opacity); }
Rgba barSeam(Ui &ui, float strength) {
    const auto &line = ui.style().titleBar.line;
    return line ? line->of(ui.pal()) : fade(ui.pal().outlineVariant, strength);
}

Rgba toolGround(const Palette &p) { return fade(p.colorOnSurface, .07f); }
Rgba quietSelection(const Palette &p) { return fade(p.colorOnSurface, .11f); }

void toolButton(Ui &ui, const std::string &id, float x, IconButtonSpec s) {
    s.size = kTool, s.radius = ui.style().corners.tools.of(ui.windowRadius(), kTool);
    if (s.iconSize <= 0) s.iconSize = 20;
    const Box b{x, kToolY, kTool, kTool};
    const Lift lift(ui, id, b, s.enabled);
    fill(ui, b, s.radius, s.checkable && s.checked ? fade(ui.pal().colorOnSurface, .15f) : toolGround(ui.pal()));
    iconButton(ui, id, x, kToolY, s);
}

ToolGroup::ToolGroup(Ui &ui, float x, int n) : ui_(ui), x_(x + kPad) {
    fill(ui, {x, kToolY, width(n), kTool}, ui.style().corners.tools.of(ui.windowRadius(), kTool), toolGround(ui.pal()));
}

Box ToolGroup::add(const std::string &id, IconButtonSpec s) {
    s.size = kH, s.w = kW, s.h = kH;
    const Style::Corner &corner = ui_.style().corners.tools;
    s.radius = corner.kind == Style::Corner::Full ? kH / 2 : std::max(0.f, corner.of(ui_.windowRadius(), kTool) - kPad);
    if (s.iconSize <= 0) s.iconSize = 20;
    const Box b{x_, kToolY + kPad, kW, kH};
    iconButton(ui_, id, b.x, b.y, s);
    x_ += kW + kGap;
    return b;
}

BarSlots barSlots(const Theme &t, float W, float contentLeft, float docked, bool toggle, bool closeOnly) {
    const float lead = windowButtonsEnd(t, true, closeOnly), trail = windowButtonsEnd(t, false, closeOnly);
    docked = std::clamp(docked, 0.f, 1.f);
    BarSlots s;
    const float folded = lead > 0 ? lead + 8 : 16;
    s.toggleX = folded + (contentLeft - 44 - folded) * docked;
    s.titleIcon = lead <= 0;
    s.titleX = lead > 0 ? lead + 12 : 44;
    s.titleW = std::max(0.f, (toggle ? s.toggleX - 6 : contentLeft - 10) - s.titleX);
    s.mainX = std::max(contentLeft + 10, toggle ? s.toggleX + kTool + 8 : lead > 0 ? lead + 12 : 12);
    s.mainRight = W - (trail > 0 ? trail + 12 : 8);
    return s;
}

void barGround(Ui &ui, const BarGround &g) {
    const float d = g.split ? std::clamp(g.docked, 0.f, 1.f) : 0.f;
    if (d <= 0.001f) {
        fill(ui, {0, 0, g.W, kBarH}, 0, g.bar);
        fill(ui, {0, kBarH - 1, g.W, 1}, 0, g.seam);
        return;
    }
    // A pane opening turns the bar over it into its own header.
    const float x = g.contentLeft;
    fill(ui, {0, 0, x, kBarH}, 0, mix(g.bar, g.side, d));
    fill(ui, {x, 0, std::max(0.f, g.W - x), kBarH}, 0, g.bar);
    fill(ui, {x, kBarH - 1, std::max(0.f, g.W - x), 1}, 0, g.seam);
    if (d < 0.999f) fill(ui, {0, kBarH - 1, x, 1}, 0, fade(g.seam, 1 - d));
    fill(ui, {x - 1, 0, 1, kBarH}, 0, fade(g.seam, d));
}

}  // namespace stillwater::ui::kit
