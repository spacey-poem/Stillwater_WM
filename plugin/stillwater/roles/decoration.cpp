// Server-side decorations (the original's window_decoration.cpp): a window
// asking xdg-decoration for SERVER_SIDE gets the shell's look instead of a
// bare window. The frame sits outside the content: a tiled window's tile is
// shrunk by the bar (38 px) at the top and the edge (6 px) elsewhere, and
// one rounded glass slab (a RECT node: the desktop picture tiled, live blur
// floating) under the whole window carries the shadow and rim. The slab is
// one Skia canvas (ui/window_frame.cpp) that also draws, on the bar: the
// app's icon at the left, the title, and an island in the decoration
// palette's colour (set_decoration_palette) with minimize / maximize / close.
// Without Skia a window gets no server-side frame (it draws its own).
// The bar catches the pointer (no client under it): a press on a button
// acts, a double click maximizes, a press elsewhere starts the tile drag.
// Hidden while maximized or fullscreen (the content fills the area).
// Shell app windows (app id myshell*) draw their own and never get it.
// In flight (minimize, restore, the tile drag) the frame stays: its canvas
// rides the window (node_attach: in its own px, as its reveal box), the
// canvas being the reveal's box and the content box inside it
// (decorationRide); on landing it goes back to its workspace where it is
// (decorationLand).
// Not yet: button hover, edge resizing, moving a floating window by its bar.

#include "interface.hpp"
#include "ui/window_frame_metrics.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "ui/skia_gpu.hpp"
#include "ui/window_frame.hpp"
#endif

#include <cmath>

namespace stillwater::iface {

namespace {
constexpr int kBarPx = ui::frame::kBar, kEdgePx = ui::frame::kEdge;
constexpr int kButtonPx = ui::frame::kButton, kIslandPad = ui::frame::kIslandPad;
constexpr uint32_t kDoubleClickMs = 400;
constexpr uint32_t kOpenMs = 1000;  // longer than the open motion takes in any motion style
constexpr float kOpenFrom = 0.85f;  // the core's SPAWN_START_SCALE
constexpr uint32_t kBtnLeft = 0x110;

bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

// r scaled by k about (cx, cy).
}  // namespace

ms_rect scaled(const ms_rect &r, float cx, float cy, float k) {
    const float x = cx + (r.x - cx) * k, y = cy + (r.y - cy) * k;
    return {static_cast<int32_t>(std::lround(x)), static_cast<int32_t>(std::lround(y)), static_cast<int32_t>(std::lround(r.w * k)),
            static_cast<int32_t>(std::lround(r.h * k))};
}

namespace {
}  // namespace

bool Interface::onDecoration(uint64_t id, bool serverSide) {
#ifndef MYSHELL_HAVE_SKIA
    return false;
#else
    if (!serverSide) return false;
    auto it = world.windows.find(id);
    // The shell's own apps draw their own chrome.
    return it == world.windows.end() || it->second.appId.rfind("myshell", 0) != 0;
#endif
}

bool Interface::decorated(const Window &w) const {
#ifndef MYSHELL_HAVE_SKIA
    return false;
#else
    return w.ssd() && !w.maximized() && !w.fullscreen() && !pips_.count(w.id);
#endif
}

// The content box inside a decorated tile.
ms_rect Interface::decorationContent(const ms_rect &outer) const {
    return {outer.x + kEdgePx, outer.y + kBarPx, std::max(1, outer.w - 2 * kEdgePx), std::max(1, outer.h - kBarPx - kEdgePx)};
}

ms_rect Interface::decorationOuter(const ms_rect &content) const {
    return {content.x - kEdgePx, content.y - kBarPx, content.w + 2 * kEdgePx, content.h + kBarPx + kEdgePx};
}

// The three buttons' boxes on the bar of `outer`, left to right.
void Interface::decorationButtons(const ms_rect &outer, ms_rect out[3]) const {
    const int islandW = 3 * kButtonPx + 2 * kIslandPad;
    const int x0 = outer.x + outer.w - kEdgePx - islandW + kIslandPad;
    const int y = outer.y + (kBarPx - kButtonPx) / 2;
    for (int i = 0; i < 3; ++i) out[i] = {x0 + i * kButtonPx, y, kButtonPx, kButtonPx};
}

// The content's corners inside the frame (the slab's, less its edge).
float Interface::decorationContentRadius() const { return std::max(0.f, windowRadius() - kEdgePx); }

// Its frame's canvas, handed over (its close fades it with the picture); 0
// if it has none.
ms_handle Interface::takeDecoration(uint64_t id) {
    auto it = decorations_.find(id);
    if (it == decorations_.end()) return 0;
    const ms_handle node = it->second.node;
    decorations_.erase(it);  // the canvas stays with `frames_` until closingDone() destroys it
    return node;
}

// A closing window's canvas is done.
void Interface::decorationDestroyNode(ms_handle node) {
    if (!node) return;
#ifdef MYSHELL_HAVE_SKIA
    if (frames_) {
        frames_->destroy(node);
        return;
    }
#endif
    host.nodeDestroy(node);
}

// A reload: the frames' canvases go (the new version makes them again).
void Interface::decorationsUnload() {
    decorations_.clear();
#ifdef MYSHELL_HAVE_SKIA
    delete frames_;  // destroys its nodes
    frames_ = nullptr;
#endif
}

std::map<uint64_t, Decoration>::iterator Interface::makeDecoration(const Window &w) {
    Decoration d;
#ifdef MYSHELL_HAVE_SKIA
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!frames_) frames_ = new ui::WindowFrame(host, *gpu_);
    d.node = frames_->create();
#endif
    return decorations_.emplace(w.id, d).first;
}

// Sizes the canvas for the window's content box and hands it what to draw.
void Interface::decorationDraw(const Window &w, ms_handle node) {
#ifdef MYSHELL_HAVE_SKIA
    if (!frames_ || !node) return;
    ui::FrameSpec spec;
    spec.contentW = std::max(1, w.rect.w);
    spec.contentH = std::max(1, w.rect.h);
    spec.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    spec.appId = w.appId;
    spec.title = w.title;
    spec.island = {decoIsland_[0], decoIsland_[1], decoIsland_[2], decoIsland_[3]};
    spec.maximized = w.maximized();
    frames_->configure(node, spec);
#else
    (void)w, (void)node;
#endif
}

// A window in flight: its frame drawn round `box` (the reveal's box, in the
// window's own px), springing on `curve` as the reveal does. The full box
// (0, 0, w, h: the window as it is) gets the frame at rest round it; any
// other box is the frame's outer edge (a tray tile, the drag's card): the
// slab is the box, the bar's pieces scaled into it with the content box
// (`inner`, `innerRadius`: the window's own reveal box). False if the
// window has no frame (or the core can't attach nodes): `box` as it is.
bool Interface::decorationRide(const Window &w, const ms_rect &box, float radius, uint32_t curve, ms_rect &inner, float &innerRadius) {
    if (!decorated(w) || !w.mapped() || !host.canNodeAttach()) return false;
    const ms_rect b = windowBox(w);
    const ms_rect full{0, 0, b.w, b.h};
    auto it = decorations_.find(w.id);
    if (it == decorations_.end()) it = makeDecoration(w);
    const ms_rect outer = decorationOuter(full);  // at rest, in the window's own px
    const bool rest = box.x == 0 && box.y == 0 && box.w == b.w && box.h == b.h;
    const float kx = rest ? 1.f : box.w / float(std::max(1, outer.w)), ky = rest ? 1.f : box.h / float(std::max(1, outer.h));
    const float k = std::min(kx, ky);
    const float ox = rest ? 0.f : box.x - outer.x * kx, oy = rest ? 0.f : box.y - outer.y * ky;
    inner = rest ? full
                 : ms_rect{static_cast<int32_t>(std::lround(ox + full.x * kx)), static_cast<int32_t>(std::lround(oy + full.y * ky)),
                           static_cast<int32_t>(std::lround(full.w * kx)), static_cast<int32_t>(std::lround(full.h * ky))};
    innerRadius = rest ? decorationContentRadius() : std::max(0.f, radius - kEdgePx * k);
    const float slabR = rest ? windowRadius() : radius;
    const ms_handle n = it->second.node;
    if (!n) return false;
    decorationDraw(w, n);
    // Height: an offset from the window's (attached).
    host.nodeAttach(n, w.surface);
    host.nodeSet(n, Node().z(-0.001f).instant());
    const ms_rect r = rest ? outer : box;
    host.nodeSet(n, Node().rect(r.x, r.y, r.w, r.h).opacity(1.f).curve(curve, true).radius(slabR).color(0.95f, 0.94f, 0.97f, 0.55f)
                         .material(glassFor(w)).rim(true).shadow(true).catchPointer(false));
    return true;
}

// Landed: the frame back in the window's workspace, where it is, at rest.
void Interface::decorationLand(const Window &w) {
    if (auto it = decorations_.find(w.id); it != decorations_.end())
        if (const ms_handle n = it->second.node) {
            host.nodeAttach(n, 0);
            host.itemFxOpacity(n, -1.f, MS_CURVE_INSTANT);
        }
    applyDecoration(w, MS_CURVE_INSTANT);
}

// Gone for now (a card or the tray takes over from the window).
void Interface::decorationDrop(uint64_t id) {
    auto it = decorations_.find(id);
    if (it == decorations_.end()) return;
    decorationDestroyNode(it->second.node);
    decorations_.erase(it);
}

// A minimize's box losing its glass and rim: the slab's too.
void Interface::decorationFxFade(uint64_t id) {
    if (auto it = decorations_.find(id); it != decorations_.end()) host.itemFxOpacity(it->second.node, 0.f);
}

void Interface::applyDecoration(const Window &w, uint32_t curve) {
    auto it = decorations_.find(w.id);
    // In motion the frame rides the window (decorationRide moves it); the
    // window keeps its look at rest under it.
    if (decorated(w) && w.mapped() && inMotion(w.id) && host.canNodeAttach()) {
        host.item(w.surface, Item().shadow(false).rim(false).radius(decorationContentRadius()));
        return;
    }
    if (!decorated(w) || !w.mapped() || w.minimized() || inMotion(w.id)) {
        if (it != decorations_.end()) {
            decorationDestroyNode(it->second.node);
            decorations_.erase(it);
        }
        // Back to the window's own look (a maximized one keeps no rim).
        if (w.ssd()) {
            host.item(w.surface, Item().reset(MS_ITEM_SHADOW));
            applyWindowLook(w);
        }
        return;
    }
    if (it == decorations_.end()) it = makeDecoration(w);
    // A divider dragged: the frame keeps up with its window (no curve).
    if (curve == MS_CURVE_DEFAULT && split_.dragging && w.workspace == split_.ws) curve = MS_CURVE_INSTANT;
    const float r = look_.windowRadius >= 0 ? look_.windowRadius : 12.f;
    const float z = (look_.heightsSet ? heights_.window : 1.f) + (w.floating() ? 0.1f : 0.f);
    const ms_handle n = it->second.node;
    if (!n) return;
    // The window's own shadow and rim go to the slab under it.
    host.item(w.surface, Item().shadow(false).rim(false).radius(decorationContentRadius()));
    decorationDraw(w, n);
    const ms_rect outer = decorationOuter(w.rect);
    // Opening: from where the window's own open starts (85 % about its
    // centre, clear) on the same curve, so the two move as one. Until that
    // has run, later calls keep the curve (a switch mid-way would part them).
    const uint64_t now = host.timeMs();
    if (curve == MS_CURVE_WINDOW_OPEN) {
        it->second.openUntil = now + kOpenMs;
        const float cx = w.rect.x + w.rect.w / 2.f, cy = w.rect.y + w.rect.h / 2.f;
        const ms_rect f = scaled(outer, cx, cy, kOpenFrom);
        host.nodeSet(n, Node().rect(f.x, f.y, f.w, f.h).opacity(0.f).space(winSpace(w)).instant());
    } else if (curve == MS_CURVE_DEFAULT && now >= it->second.openUntil) {
        curve = MS_CURVE_WINDOW_RESIZE;
    }
    host.nodeSet(n, Node().rect(outer.x, outer.y, outer.w, outer.h).opacity(1.f).space(winSpace(w)).curve(curve).radius(r).z(z - 0.001f)
                         .color(0.95f, 0.94f, 0.97f, 0.55f).material(glassFor(w)).rim(true).shadow(true).catchPointer(true));
}

// A press on a bar (screen coords are the active workspace's at rest).
bool Interface::decorationButton(uint32_t button, bool pressed) {
    if (button != kBtnLeft || !pressed || drag_.phase != Drag::Idle) return false;
    for (auto &[id, d] : decorations_) {
        auto wit = world.windows.find(id);
        if (wit == world.windows.end()) continue;
        const Window &w = wit->second;
        // An extra output's window: in that output's px (roles/extra_outputs.cpp).
        double x = pointerX_, y = pointerY_;
        if (const uint32_t sp = winSpace(w); MS_SPACE_IS_OUTPUT(sp)) {
            const OutputInfo *o = world.extraOutput(MS_SPACE_OUTPUT_ID(sp));
            if (!o) continue;
            x -= o->rect.x, y -= o->rect.y;
        } else if (w.workspace != world.workspaces.active) {
            continue;
        }
        const ms_rect outer = decorationOuter(w.rect);
        const ms_rect bar{outer.x, outer.y, outer.w, kBarPx};
        if (!inside(bar, x, y)) continue;
        ms_rect b[3];
        decorationButtons(outer, b);
        if (inside(b[0], x, y)) host.setMinimized(id, true);
        else if (inside(b[1], x, y)) host.setMaximized(id, !w.maximized());
        else if (inside(b[2], x, y)) closeWindow(id);
        else {
            const uint64_t now = host.timeMs();
            if (lastBarClick_.first == id && now - lastBarClick_.second < kDoubleClickMs) {
                host.setMaximized(id, !w.maximized());
                lastBarClick_ = {0, 0};
            } else {
                lastBarClick_ = {id, now};
                // The tile drag, as from the app's own titlebar.
                if (onMoveRequest(id)) host.pointerGrabBegin();
            }
        }
        host.activate(id);
        return true;
    }
    return false;
}

}  // namespace stillwater::iface
