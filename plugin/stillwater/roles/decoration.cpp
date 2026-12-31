// Server-side decorations (the original's window_decoration.cpp): a window
// asking xdg-decoration for SERVER_SIDE gets our own apps' titlebar over it,
// and nothing else: its other three edges are its own. Its tile is shrunk by
// the bar (52 px) at the top. Two nodes: the bar, a Skia canvas
// (shell_ui/base/window_frame.cpp: the theme's titlebar colour and opacity, the
// app's icon, the title, minimize / maximize / close) with the only glass there
// is, and under it a clear slab the size of both, which casts the one shadow.
// The window is square where the bar carries on (item_frame), its bar's lower
// edge is no edge (node_fused_edges). A window with glass of its own keeps it.
// Without Skia a window gets no server-side frame (it draws its own).
// The bar catches the pointer (no client under it): a click on a button acts, a
// double click maximizes or restores, a press elsewhere starts the tile drag.
// Maximized the bar stays, its corners square; in full screen it goes.
// Shell app windows (app id myshell*) draw their own and never get it.
// In flight (minimize, restore, the tile drag) the window's reveal box is the
// two together, with one glass and shadow, and the bar is more of its content: it
// rides the window (node_attach), cut by the same box (decorationRide); on landing
// it goes back to its workspace where it is (decorationLand).
// A window that floats has a grip round it, with a bar of ours or not (roles/floating.cpp).
// Not yet: resizing a dialog, moving one by its bar.

#include "interface.hpp"
#include "shell_ui/base/window_frame_metrics.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "ui/skia_gpu.hpp"
#include "shell_ui/base/carry_icon.hpp"
#include "shell_ui/base/window_frame.hpp"
#endif

#include <cmath>

namespace stillwater::iface {

namespace {
constexpr int kBarPx = ui::frame::kBar;
constexpr uint32_t kDoubleClickMs = 400;
constexpr uint32_t kOpenMs = 1000;  // longer than the open motion takes in any motion style
constexpr float kOpenFrom = 0.85f;  // the core's SPAWN_START_SCALE
constexpr uint32_t kBtnLeft = 0x110;
}  // namespace

// r scaled by k about (cx, cy).
ms_rect scaled(const ms_rect &r, float cx, float cy, float k) {
    const float x = cx + (r.x - cx) * k, y = cy + (r.y - cy) * k;
    return {static_cast<int32_t>(std::lround(x)), static_cast<int32_t>(std::lround(y)), static_cast<int32_t>(std::lround(r.w * k)),
            static_cast<int32_t>(std::lround(r.h * k))};
}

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
    return w.ssd() && !w.fullscreen() && !pips_.count(w.id);
#endif
}

// The content box inside a decorated tile.
ms_rect Interface::decorationContent(const ms_rect &outer) const {
    return {outer.x, outer.y + kBarPx, std::max(1, outer.w), std::max(1, outer.h - kBarPx)};
}

ms_rect Interface::decorationOuter(const ms_rect &content) const {
    return {content.x, content.y - kBarPx, content.w, content.h + kBarPx};
}

// Its frame's nodes, handed over (its close fades them with the picture); none if it has none.
Decoration Interface::takeDecoration(uint64_t id) {
    auto it = decorations_.find(id);
    if (it == decorations_.end()) return {};
    const Decoration d = it->second;
    decorations_.erase(it);  // the canvas stays with `frames_` until closingDone() destroys it
    return d;
}

void Interface::decorationDestroy(const Decoration &d) {
    if (d.slab) host.nodeDestroy(d.slab);
#ifdef MYSHELL_HAVE_SKIA
    if (d.bar && frames_) frames_->destroy(d.bar);
#endif
}

// A reload: the frames' canvases go (the new version makes them again).
void Interface::decorationsUnload() {
    for (auto &[id, d] : decorations_)
        if (d.slab) host.nodeDestroy(d.slab);
    for (const auto &[id, n] : grips_) host.nodeDestroy(n);
    grips_.clear();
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
    d.bar = frames_->create();
    d.slab = host.nodeCreate(MS_NODE_RECT);
#endif
    return decorations_.emplace(w.id, d).first;
}

#ifdef MYSHELL_HAVE_SKIA
// What the bar of a window `width` wide shows.
ui::FrameSpec Interface::decorationSpec(const Window &w, int width) const {
    ui::FrameSpec spec;
    spec.width = std::max(1, width);
    spec.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    if (const OutputInfo *o = MS_SPACE_IS_OUTPUT(winSpace(w)) ? world.extraOutput(MS_SPACE_OUTPUT_ID(winSpace(w))) : nullptr; o && o->scale > 0) spec.scale = o->scale;
    spec.appId = w.appId;
    spec.title = w.title;
    spec.focused = w.focused();
    spec.glass = look_.blurWindows;
    spec.maximized = w.maximized();
    return spec;
}
#endif

// The window's titlebar on a canvas that carries its picture (`node`, the two of them `h` px high).
void Interface::decorationCarry(const Window &w, ms_handle node, float h) {
#ifdef MYSHELL_HAVE_SKIA
    if (!decorated(w) || !carry_) return;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!frames_) frames_ = new ui::WindowFrame(host, *gpu_);
    const ms_rect outer = decorationOuter(windowBox(w));
    carry_->titlebar(node, h * kBarPx / float(std::max(1, outer.h)), float(outer.w),
                     [this, spec = decorationSpec(w, outer.w)] { return frames_ ? frames_->picture(spec) : nullptr; });
#else
    (void)w, (void)node, (void)h;
#endif
}

// The bar's drawing for a window `width` wide.
void Interface::decorationDraw(const Window &w, ms_handle bar, int width) {
#ifdef MYSHELL_HAVE_SKIA
    if (frames_ && bar) frames_->configure(bar, decorationSpec(w, width));
#else
    (void)w, (void)bar, (void)width;
#endif
}

// The theme changed: every bar in its colours.
void Interface::decorationsThemed() {
    for (auto &[id, d] : decorations_)
        if (auto w = world.windows.find(id); w != world.windows.end()) decorationDraw(w->second, d.bar, windowBox(w->second).w);
}

// A window in flight, its content shown inside `content` (its own px, sprung on `curve` as its
// reveal is): the bar over it, cut by the same box. False: it has no bar.
bool Interface::decorationRide(const Window &w, const ms_rect &content, float radius, uint32_t curve) {
    if (!decorated(w) || !w.mapped() || !host.canNodeAttach()) return false;
    auto it = decorations_.find(w.id);
    if (it == decorations_.end()) it = makeDecoration(w);
    const ms_handle bar = it->second.bar;
    if (!bar) return false;
    const int width = windowBox(w).w;
    decorationDraw(w, bar, width);
    if (it->second.slab) host.nodeSet(it->second.slab, Node().opacity(0.f).instant());
    host.nodeAttach(bar, w.surface);
    host.itemFrame(w.surface, kBarPx, -1, -1, -1, -1);
    // Height: an offset from the window's (attached). Over it: the window has the glass.
    host.nodeSet(bar, Node().rect(0, -kBarPx, width, kBarPx).z(0.001f).opacity(1.f).radius(0.f).material(MS_MATERIAL_NONE).rim(false)
                          .shadow(false).catchPointer(false).instant());
    host.nodeRevealSize(bar, float(width), float(kBarPx));
    ms_reveal r{};
    r.box = {content.x, content.y + kBarPx, content.w, content.h};
    r.radius = radius;
    r.curve = curve;
    host.itemReveal(bar, &r);
    return true;
}

// Landed: the frame back in the window's workspace, where it is, at rest.
void Interface::decorationLand(const Window &w) {
    if (auto it = decorations_.find(w.id); it != decorations_.end() && it->second.bar) host.nodeAttach(it->second.bar, 0);
    applyDecoration(w, MS_CURVE_INSTANT);
}

// Gone for now (a card or the tray takes over from the window).
void Interface::decorationDrop(uint64_t id) {
    gripDrop(id);
    auto it = decorations_.find(id);
    if (it == decorations_.end()) return;
    decorationDestroy(it->second);
    decorations_.erase(it);
}

// A maximized floating window is in no tile: placed here, its bar at the screen's top.
void Interface::decorationMaximized(const Window &w) {
    const bool on = decorated(w) && w.mapped() && w.maximized() && w.floating();
    if (!on) {
        if (!floatMaximized_.erase(w.id)) return;
        layoutBoxes_.erase(w.id);
        host.item(w.surface, Item().reset(MS_ITEM_RECT | MS_ITEM_CONFIGURE));
        return;
    }
    if (inMotion(w.id) || w.minimized()) return;
    const OutputInfo *o = w.output ? world.extraOutput(w.output) : nullptr;
    const ms_rect box = decorationContent(o ? ms_rect{0, 0, o->rect.w, o->rect.h} : coverBox(w));
    auto was = layoutBoxes_.find(w.id);
    if (!floatMaximized_.insert(w.id).second && was != layoutBoxes_.end() && was->second.x == box.x && was->second.y == box.y &&
        was->second.w == box.w && was->second.h == box.h)
        return;
    layoutBoxes_[w.id] = box;
    host.item(w.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h));
}

void Interface::applyDecoration(const Window &w, uint32_t curve) {
    gripSync(w, curve);
    if (w.ssd()) decorationMaximized(w);
    auto it = decorations_.find(w.id);
    // In motion the bar rides the window (decorationRide), which has the look of both.
    const bool riding = decorated(w) && w.mapped() && inMotion(w.id) && host.canNodeAttach();
    if (riding || !decorated(w) || !w.mapped() || w.minimized() || inMotion(w.id)) {
        const bool had = it != decorations_.end();
        if (!riding && had) {
            decorationDestroy(it->second);
            decorations_.erase(it);
        }
        // Back to the window's own look.
        if (w.ssd() || had) {
            host.item(w.surface, Item().reset(MS_ITEM_SHADOW));
            host.itemFrame(w.surface, riding ? kBarPx : 0, -1, -1, -1, -1);
            if (!riding) applyWindowLook(w);
        }
        return;
    }
    if (it == decorations_.end()) it = makeDecoration(w);
    const ms_handle bar = it->second.bar, slab = it->second.slab;
    if (!bar || !slab) return;
    // A divider dragged: the frame keeps up with its window (no curve).
    if (curve == MS_CURVE_DEFAULT && split_.dragging && w.workspace == split_.ws) curve = MS_CURVE_INSTANT;
    const bool square = w.maximized();  // the screen's edge: no corners, ring or shadow
    const float r = square ? 0.f : windowRadius();
    const float z = windowZ(w);
    // The shadow is the slab's, cast by the two as one.
    host.item(w.surface, Item().shadow(false).radius(host.canItemFrame() ? r : 0.f));
    host.itemFrame(w.surface, kBarPx, 0.f, 0.f, r, r);
    // In the hand it goes with the pointer as its window does (freeApply).
    const bool held = freeGrab_.win == w.id;
    if (held) curve = MS_CURVE_INSTANT;
    // On its way to or from a workspace of its own, on the screen (soloFly): with its window.
    const bool flies = soloFlights_.count(w.id) > 0;
    if (flies && curve != MS_CURVE_INSTANT) curve = MS_CURVE_WORKSPACE;
    const ms_rect outer = held ? (freeFollows(w.id) ? freeGrab_.from : freeRects_[w.id]) : decorationOuter(flies ? windowBox(w) : w.rect), top{outer.x, outer.y, outer.w, kBarPx};
    decorationDraw(w, bar, top.w);
    // Opening: from where the window's own open starts (85 % about its
    // centre, clear) on the same curve, so the two move as one. Until that
    // has run, later calls keep the curve (a switch mid-way would part them).
    const uint64_t now = host.timeMs();
    if (curve == MS_CURVE_WINDOW_OPEN) {
        it->second.openUntil = now + kOpenMs;
        const float cx = w.rect.x + w.rect.w / 2.f, cy = w.rect.y + w.rect.h / 2.f;
        const ms_rect f = scaled(outer, cx, cy, kOpenFrom), ft = scaled(top, cx, cy, kOpenFrom);
        host.nodeSet(slab, Node().rect(f.x, f.y, f.w, f.h).opacity(0.f).space(winSpace(w)).instant());
        host.nodeSet(bar, Node().rect(ft.x, ft.y, ft.w, ft.h).opacity(0.f).space(winSpace(w)).instant());
    } else if (curve == MS_CURVE_DEFAULT && now >= it->second.openUntil) {
        curve = MS_CURVE_WINDOW_RESIZE;
    }
    const bool glass = look_.blurWindows;
    if (freeFollows(w.id))
        for (const ms_handle n : {slab, bar}) host.nodeFollow(n, freeGrab_.press.first, freeGrab_.press.second);
    host.nodeSet(slab, Node().rect(outer.x, outer.y, outer.w, outer.h).opacity(1.f).space(winSpace(w)).curve(curve).radius(r).z(z - 0.002f)
                           .color(0.f, 0.f, 0.f, 0.f).material(MS_MATERIAL_NONE).rim(false).shadow(!square).catchPointer(false));
    host.nodeSet(bar, Node().rect(top.x, top.y, top.w, top.h).opacity(1.f).space(winSpace(w)).curve(curve).radius(r).z(z - 0.001f)
                          .material(glass ? glassFor(w) : uint32_t{MS_MATERIAL_NONE}).rim(glass && !square).shadow(false).catchPointer(true));
    // Round at the top only; the window carries on from its lower edge.
    host.nodeRevealSize(bar, float(top.w), float(top.h));
    ms_freveal rv{};
    rv.box = {0.f, 0.f, float(top.w), float(top.h)};
    rv.radius = r;
    rv.curve = MS_CURVE_INSTANT;
    ms_foutline o{};
    o.corners[0] = o.corners[1] = r;
    host.itemRevealF(bar, &rv, &o);
    const ms_fused_span under{MS_SIDE_BOTTOM, 0.f, float(top.w), 0.f};
    host.nodeFusedEdges(bar, &under, 1);
}

// The window whose bar the pointer is on, and where on it (the bar's px); null: on none. By the
// core's own hit test, so not through what lies over it.
const Window *Interface::decorationAt(float &x, float &y) const {
    if (decorations_.empty()) return nullptr;
    const ms_handle node = host.pointerNode();
    if (!node) return nullptr;
    for (auto &[id, d] : decorations_) {
        if (d.bar != node) continue;
        auto it = world.windows.find(id);
        if (it == world.windows.end()) return nullptr;
        const Window &w = it->second;
        double px = pointerX_, py = pointerY_;
        // An extra output's window: in that output's px (roles/extra_outputs.cpp).
        if (const uint32_t sp = winSpace(w); MS_SPACE_IS_OUTPUT(sp)) {
            const OutputInfo *o = world.extraOutput(MS_SPACE_OUTPUT_ID(sp));
            if (!o) return nullptr;
            px -= o->rect.x, py -= o->rect.y;
        } else if (w.workspace != world.workspaces.active || cameraZoom_ < 0.999f) {
            return nullptr;  // (screen coords are the active workspace's at rest)
        }
        const ms_rect outer = decorationOuter(w.rect);
        x = float(px - outer.x), y = float(py - outer.y);
        return &w;
    }
    return nullptr;
}

// The grip the pointer is on: its window's edges there, both near a corner. 0: on none.
uint32_t Interface::gripEdges(uint64_t *id) const {
    const ms_handle node = grips_.empty() ? 0 : host.pointerNode();
    if (!node || drag_.phase != Drag::Idle || cameraZoom_ < 0.999f) return 0;
    for (auto &[win, grip] : grips_) {
        const auto w = world.windows.find(win);
        if (grip != node || w == world.windows.end()) continue;
        if (id) *id = win;
        const ms_rect o = frameRect(w->second);
        const double near = 14;
        const bool left = pointerX_ < o.x, right = pointerX_ >= o.x + o.w, top = pointerY_ < o.y, bottom = pointerY_ >= o.y + o.h;
        uint32_t e = (top ? 1u : 0u) | (bottom ? 2u : 0u) | (left ? 4u : 0u) | (right ? 8u : 0u);
        if (left || right) e |= pointerY_ < o.y + near ? 1u : pointerY_ >= o.y + o.h - near ? 2u : 0u;
        if (top || bottom) e |= pointerX_ < o.x + near ? 4u : pointerX_ >= o.x + o.w - near ? 8u : 0u;
        return e;
    }
    return 0;
}

void Interface::decorationPointer() {
    if (!grips_.empty() || !gripCursor_.empty()) {
        static const char *const names[] = {"", "n-resize", "s-resize", "", "w-resize", "nw-resize", "sw-resize", "", "e-resize", "ne-resize", "se-resize"};
        const uint32_t e = freeGrab_.win ? freeGrab_.edges : gripEdges();
        const std::string name = e < std::size(names) ? names[e] : "";
        if (name != gripCursor_) host.cursorNamed(gripCursor_ = name);
    }
#ifdef MYSHELL_HAVE_SKIA
    if (!frames_) return;
    float x = 0, y = 0;
    const Window *w = drag_.phase == Drag::Idle ? decorationAt(x, y) : nullptr;
    frames_->pointer(w ? decorations_[w->id].bar : 0, x, y);
#endif
}

// A press on a bar, and its release.
bool Interface::decorationButton(uint32_t button, bool pressed) {
    if (button == kBtnLeft && pressed && drag_.phase == Drag::Idle) {
        decorationPointer();
        if (uint64_t id = 0; const uint32_t edges = gripEdges(&id)) {
            if (freeGrab(id, edges)) host.pointerGrabBegin();
            host.activate(id);
            return true;
        }
    }
#ifdef MYSHELL_HAVE_SKIA
    if (button != kBtnLeft || !frames_) return false;
    if (!pressed) {
        const uint64_t id = std::exchange(barPressed_, 0);
        auto d = decorations_.find(id);
        auto it = world.windows.find(id);
        if (!id || d == decorations_.end() || it == world.windows.end()) return false;
        const std::string on = frames_->release(d->second.bar);
        if (on == "minimize") host.setMinimized(id, true);
        else if (on == "maximize") host.setMaximized(id, !it->second.maximized());
        else if (on == "close") closeWindow(id);
        return true;
    }
    if (drag_.phase != Drag::Idle) return false;
    decorationPointer();
    float x = 0, y = 0;
    const Window *w = decorationAt(x, y);
    if (!w) return false;
    const uint64_t id = w->id;
    if (frames_->press(decorations_[id].bar)) {
        barPressed_ = id;
    } else {
        const uint64_t now = host.timeMs();
        if (lastBarClick_.first == id && now - lastBarClick_.second < kDoubleClickMs) {
            host.setMaximized(id, !w->maximized());
            lastBarClick_ = {0, 0};
        } else {
            lastBarClick_ = {id, now};
            // The tile drag, as from the app's own titlebar.
            if (onMoveRequest(id)) host.pointerGrabBegin();
        }
    }
    host.activate(id);
    return true;
#else
    (void)button, (void)pressed;
    return false;
#endif
}

}  // namespace stillwater::iface
