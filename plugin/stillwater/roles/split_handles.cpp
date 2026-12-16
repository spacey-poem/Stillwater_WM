// The split resize handles (the original's Server::splitHandleAt /
// dragSplitHandle / updateSplitHandles and Seat's SplitResize mode): the
// dividers between the active workspace's tiles are dragged by hand.
//  - Which dividers, and how a drag moves them, is the tree's
//    (Dwindle::handles(), dragHandle()): the root's and the one inside each
//    half, so up to 4 windows; a 2x2's root line splits in two past the snap
//    distance, and where its lines meet at one point the cross moves both ways.
//  - Each handle is two nodes on the workspace: a clear one over the gap
//    that catches the pointer (no client, nor the desktop, gets it there),
//    above the tiled windows and under floating ones, and the pill drawn in
//    the gap under the windows. Subtle at rest, the accent while hovered or
//    dragged; the pointer turns into the resize cursor over one.
//  - A left press on one takes the pointer (a grab): the tiles follow the
//    pointer at once (no curve, clients configured as it goes) until the
//    release. Nothing of the press or release reaches a client.
//  - Shown only at rest: not in the overview or while the camera moves, not
//    during a tile drag or a window's flight, not over a fullscreen or
//    maximized window, not while locked. Any window in or out of the
//    workspace resets its splits (the tree does it).

#include "interface.hpp"

#include <cmath>

namespace stillwater::iface {

namespace {
constexpr uint32_t kBtnLeft = 0x110;

bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

bool sameRect(const ms_rect &a, const ms_rect &b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

bool sameHandle(const SplitHandle &a, const SplitHandle &b) {
    return a.kind == b.kind && a.index == b.index && a.movesX == b.movesX && sameRect(a.hit, b.hit) && sameRect(a.pill, b.pill);
}

const char *cursorFor(const SplitHandle &h) {
    if (h.kind == SplitHandle::Kind::Center) return "all-scroll";
    return h.movesX ? "col-resize" : "row-resize";
}
}  // namespace

bool Interface::splitHandlesAvailable() const {
    const uint32_t ws = world.workspaces.active;
    if (ws < 1 || ws >= world.workspaces.count) return false;
    if (viewZoomedOut() || cameraMoving_) return false;
    if (drag_.phase != Drag::Idle || host.sessionLocked()) return false;
    auto t = tiles_.find(ws);
    if (t == tiles_.end() || t->second.count() < 2) return false;
    for (uint64_t id : t->second.windows()) {
        auto it = world.windows.find(id);
        if (it == world.windows.end()) return false;  // a reload's replay still arriving
        const Window &w = it->second;
        // Not where the tiles are (yet): the gaps aren't where the handles would be.
        if (w.workspace != ws || w.fullscreen() || w.maximized() || inMotion(id)) return false;
    }
    return true;
}

void Interface::splitCursor(const char *name) {
    if (std::string_view(split_.cursor) == name) return;
    split_.cursor = name;
    host.cursorNamed(name);
}

// The handles' nodes as the tree stands now (nothing sent when nothing changed).
void Interface::splitHandlesSync() {
    std::vector<SplitHandle> want;
    // Mid-drag they stay, whatever else happens (the grab holds them).
    const uint32_t on = split_.dragging ? split_.ws : world.workspaces.active;
    if (split_.dragging || splitHandlesAvailable()) want = tileHandles(on);
    const uint32_t ws = want.empty() ? 0 : on;
    // Lit: the dragged one (following its kind: a segment turning into a
    // child line), else the hovered one.
    int lit = -1;
    if (split_.dragging || split_.hover) {
        const SplitHandle::Kind k = split_.dragging ? split_.grabbed.kind : split_.hoverKind;
        const int idx = split_.dragging ? split_.grabbed.index : split_.hoverIndex;
        for (size_t i = 0; i < want.size() && lit < 0; ++i)
            if (want[i].same(k, idx)) lit = static_cast<int>(i);
    }
    if (lit < 0) split_.hover = false;  // the hovered one has gone
    bool same = ws == split_.ws && lit == split_.shown && want.size() == split_.list.size();
    for (size_t i = 0; same && i < want.size(); ++i) same = sameHandle(want[i], split_.list[i]);
    if (same) return;

    while (split_.hits.size() < want.size()) {
        split_.hits.push_back(host.nodeCreate(MS_NODE_RECT));
        split_.pills.push_back(host.nodeCreate(MS_NODE_RECT));
    }
    while (split_.hits.size() > want.size()) {
        host.nodeDestroy(split_.hits.back());
        host.nodeDestroy(split_.pills.back());
        split_.hits.pop_back();
        split_.pills.pop_back();
    }
    const float zWin = look_.heightsSet ? heights_.window : 1.f;
    for (size_t i = 0; i < want.size(); ++i) {
        const SplitHandle &h = want[i];
        // Lit with its partners: the whole root line, or the one segment.
        const bool bright = lit >= 0 && h.same(want[lit].kind, want[lit].index);
        // Above the tiled windows (their surfaces stop at their geometry,
        // but the desktop under the gap catches too), under floating ones.
        host.nodeSet(split_.hits[i], Node().rect(h.hit.x, h.hit.y, h.hit.w, h.hit.h).space(ws).z(zWin + 0.02f).color(0, 0, 0, 0).opacity(1.f)
                                         .shadow(false).rim(false).catchPointer(true).instant());
        Node pill;
        pill.rect(h.pill.x, h.pill.y, h.pill.w, h.pill.h).space(ws).z(zWin - 0.002f).radius(std::min(h.pill.w, h.pill.h) / 2.f).opacity(1.f)
            .shadow(false).rim(false).instant();
        // The original's colours: white at 35 % at rest, the overview's accent at 90 %.
        if (bright) pill.color(0.55f, 0.72f, 1.f, 0.9f);
        else pill.color(1.f, 1.f, 1.f, 0.35f);
        host.nodeSet(split_.pills[i], pill);
    }
    split_.ws = ws;
    split_.list = std::move(want);
    split_.shown = lit;
    if (lit < 0) splitCursor("");
}

// The pointer moved: a drag follows it; otherwise which handle (if any) it's on.
bool Interface::splitPointer() {
    if (split_.dragging) {
        split_.grabbed.kind = tileDragHandle(split_.ws, split_.grabbed, pointerX_, pointerY_);
        // At once: the tiles track the pointer; a curve would lag behind it
        // and fight the next motion.
        layoutInstant_ = true;
        layoutWorkspace(split_.ws);
        layoutInstant_ = false;
        splitHandlesSync();
        if (split_.shown >= 0) splitCursor(cursorFor(split_.list[split_.shown]));
        return true;
    }
    split_.hover = false;
    if (split_.ws && split_.ws == world.workspaces.active) {
        // Ours only where our node gets the pointer: a floating window, a
        // popout or a layer over the gap keeps it.
        const ms_handle node = host.pointerNode();
        for (size_t i = 0; i < split_.list.size(); ++i)
            if (node == split_.hits[i] && inside(split_.list[i].hit, pointerX_, pointerY_)) {
                split_.hover = true;
                split_.hoverKind = split_.list[i].kind;
                split_.hoverIndex = split_.list[i].index;
                break;
            }
    }
    splitHandlesSync();
    splitCursor(split_.hover && split_.shown >= 0 ? cursorFor(split_.list[split_.shown]) : "");
    return false;
}

// A left press on a handle takes the pointer until the release.
bool Interface::splitButton(uint32_t button, bool pressed) {
    if (split_.dragging) return true;  // nothing reaches a client mid-drag
    if (button != kBtnLeft || !pressed) return false;
    splitPointer();  // where the pointer is now
    if (!split_.hover || split_.shown < 0) return false;
    if (!host.pointerGrabBegin()) return false;
    split_.dragging = true;
    split_.grabbed = split_.list[split_.shown];
    return true;
}

// All buttons up (or the grab taken away): the splits stay where they are.
bool Interface::splitGrabEnd() {
    if (!split_.dragging) return false;
    split_.dragging = false;
    // Still on it: it stays lit (by its rect: pointer_node() can't be asked
    // from grab_end, the core holds the pointer); the next motion asks properly.
    const SplitHandle g = split_.grabbed;
    split_.hover = false;
    layoutWorkspace(split_.ws);
    for (const SplitHandle &h : split_.list)
        if (h.same(g.kind, g.index) && inside(h.hit, pointerX_, pointerY_)) {
            split_.hover = true;
            split_.hoverKind = h.kind;
            split_.hoverIndex = h.index;
        }
    splitHandlesSync();
    splitCursor(split_.hover && split_.shown >= 0 ? cursorFor(split_.list[split_.shown]) : "");
    return true;
}

// A reload: the nodes go (the new version makes its own), the cursor is the client's again.
void Interface::splitUnload() {
    for (ms_handle n : split_.hits) host.nodeDestroy(n);
    for (ms_handle n : split_.pills) host.nodeDestroy(n);
    split_ = SplitHandles{};
    host.cursorNamed("");
}

}  // namespace stillwater::iface
