// Rearranging the tiling by dragging a tiled window (its titlebar, or
// Mod+drag), the original's TileDrag: the plugin takes the window's move
// request and carries the pointer (the core's plugin grab).
//  - Picked up (after 6 px), the window turns into its symbolic under the
//    pointer — a card with the app's icon — as the original's HeroBox runs
//    it (TileDrag::createCard, runTo(false)): one box springs from the
//    window to the card centred on the pointer on the hero curve, the
//    window's picture staying where it is (riding the pointer) and zooming
//    1 -> 0.92 about its centre, shown only inside the box and fading out
//    over the last third; the icon grows with the box and comes in over
//    the last 30 %. Carried at 1.4. With Skia one canvas draws it all
//    (ui/carry_icon, Hero); without, the older core-node path below.
//  - Outlines show what a drop would do: the tiles the drop would leave
//    (Lanes::dropAt, roles/lanes.hpp; the drop commits that very result).
//    Over a tile's middle the two trade tiles; over its edge, the window
//    goes beside it (a column of its own) or into that column; along the
//    screen's edge, a column or row along all of it; what no smallest size
//    allows, back to its own tile. The same on another workspace, in the
//    overview (the workspaces zoomed out) and on an extra monitor; a full
//    one takes nothing. Over the dock tray's open slot
//    (SET_MINIMIZE_DROP) the drop minimizes it there and then. Each
//    outline springs from tile to tile as the target moves, grows out of
//    its window's tile (the carried one's out of the card) and fades out
//    when it's no longer wanted.
//  - Dropped, the card flies into the tile (its new one after a swap or a
//    move) until it is inside it, then grows into the window as the launch
//    splash does (CardHero, roles/window_motion.cpp: the original's
//    TileDrag::beginLanding / beginExpand). Escape puts it back.
//  - Held at either end of the strip (top/bottom; left/right for the top
//    bar's row) for a moment, the camera zooms out over the workspaces;
//    zoomed out, near either end it glides that way, faster the nearer
//    the edge, and settles on the nearest workspace once the pointer
//    leaves the band.
//    Over another workspace (not the desktop, 0), outlines show it as the
//    drop would leave it, and the drop moves the window there (the camera
//    zooms back in on it). Between two workspaces (or past the last), the
//    strip parts there into a slot a whole workspace wide (strip_slot):
//    the new workspace's symbolic, its frame opening with the slot and the
//    window's tile filling it from the middle; the drop puts the window
//    alone on a new workspace in the slot (the original's Gap target; not
//    either side of its own workspace when it's alone there, which would
//    change nothing). A core without strip_slot gets the original's handle
//    across the gap instead.
//    Anywhere else zooms back in on its own. Never into workspace 0. The
//    wheel and the touchpad step and scroll the same way (roles/overview.cpp).
//  - Full UI mode (roles/floating.cpp): at 1:1 the end of the strip first brings the next workspace (a new tiled one past
//    the last dynamic one, or where the next takes no more; empty after the drag it goes again: dragStep), and only held
//    on zooms out. Held on the bar's empty part, outlines show the workspace the other way, tiled or floating, and the
//    drop makes it so (Convert). Over a workspace whose windows float the card unfolds into the window, at the size it
//    will have there (carryAim), and is the card again over anything else.
//  - Held over a window's icon in the bar (SET_DOCK_ICON) for a moment at
//    1:1, the view switches to that window's workspace (if it has room) and
//    the drop puts it there, outlined as above (the original's dock dwell).
//    Over the home icon (SET_HOME_ICON) it goes to the desktop; dropped
//    there the window is minimized (the desktop holds the minimized ones):
//    the card flies into the tray's slot.
//  - In the overview (roles/overview.cpp) a window pressed and moved is
//    picked up the same way, already zoomed out; dropped, the view stays
//    (where the window went, if it moved to another workspace).
// The card is in screen space (it follows the pointer through the zoom);
// outlines are in their workspace's space (they ride the camera).

#include "interface.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/bar/topbar.hpp"
#endif
#ifdef MYSHELL_HAVE_SKIA
#include "ui/bar_theme.hpp"
#include "shell_ui/base/carry_icon.hpp"
#include "ui/kit/palette.hpp"
#include "ui/skia_gpu.hpp"
#endif
#include "util/icons.hpp"

#include <algorithm>
#include <utility>
#include <chrono>
#include <cmath>
#include <sys/mman.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {
constexpr double kBeginPx = 6.0;  // travel before the window is picked up
constexpr int kCardPx = 128, kCardIconPx = 64;
constexpr uint32_t kLandMs = 500;
constexpr float kLandFrom = 0.85f;  // the window's zoom at the card (the core's SPAWN_START_SCALE)
constexpr float kLandIconZoom = 2.f;  // the card's icon at the window's end: this big, faded out

static int px(float v) { return static_cast<int>(std::lround(v)); }

// The window zoomed to kLandFrom about the card's centre (its item rect
// with configure kept at the tile's size: the client isn't resized, the
// core stretches its picture while the rect springs), the card being
// `card` (item-local to `box`, its tile): `zoomed` is where its item is
// drawn, `local` the card in that item's own px (the reveal is item-local,
// so the item's zoom is undone in it). The card's centre is the same point
// on screen either way: the window zooms about it.
void cardZoom(const ms_rect &box, const ms_rect &card, ms_rect &zoomed, ms_rect &local) {
    const float cx = box.x + card.x + card.w / 2.f, cy = box.y + card.y + card.h / 2.f;
    const float sx = cx + (box.x - cx) * kLandFrom, sy = cy + (box.y - cy) * kLandFrom;
    zoomed = {px(sx), px(sy), px(box.w * kLandFrom), px(box.h * kLandFrom)};
    local = {px((box.x + card.x - sx) / kLandFrom), px((box.y + card.y - sy) / kLandFrom), px(card.w / kLandFrom), px(card.h / kLandFrom)};
}
constexpr uint32_t kEscape = 0xff1b;
// Outlines float just above the windows they mark.
constexpr float kOutlineLift = 0.05f;
constexpr double kEdgeSlack = 12.0;  // past the tiles' area this far is still its edge
constexpr double kEdgePx = 3.0;   // the band at the top/bottom edge
constexpr uint32_t kDwellMs = 450; // held there this long: zoom out / step
constexpr uint32_t kStepMs = 300, kStepOutMs = 1100;  // full UI mode: the next workspace; held on, the whole strip
constexpr uint32_t kBarMs = 500;   // held on the bar: the workspace the other way
constexpr double kFoldPx = 28.0;   // this near the strip's end it is the card
constexpr uint32_t kIconDwellMs = 450;  // held over a bar icon: its workspace
// Zoomed out, the band at either end of the strip the camera glides in
// (the original's edge band: 12 % of the strip, at least 48 px), its top
// speed (screen px a second, at the screen's edge) and the glide's tick.
constexpr double kGlideBandMin = 48.0, kGlideBandShare = 0.12, kGlideSpeed = 1400.0;
constexpr uint32_t kGlideTickMs = 16;
// The gap between two workspaces zoomed out (screen px; measured, this is
// the least), how far into a workspace a pointer still opens its handle
// (the original's kGapReachPx), how far along the strip it's looked for,
// and the handle's thickness (screen px).
constexpr double kWsGapPx = 24.0, kGapReachPx = 14.0, kScanPx = 120.0, kHandlePx = 12.0;

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
}  // namespace

bool Interface::onMoveRequest(uint64_t id) {
    if (pipMoveRequest(id)) return true;
    auto it = world.windows.find(id);
    if (it != world.windows.end() && drag_.phase == Drag::Landing && drag_.win == id && drag_.hero.heroing) {
        again_ = {id, {pointerX_, pointerY_}};
        return true;
    }
    if (it == world.windows.end() || drag_.phase != Drag::Idle) return false;
    if (agentBars(id)) return webAgentVeilPressed(), true;  // the agent's stays where it is
    const Window &w = it->second;
    if (!ov_.open && isFree(w) && cameraZoom_ > 0.999f) return freeGrab(id, 0);  // moved as it is (roles/floating.cpp)
    // Off an extra monitor too (roles/extra_outputs.cpp): its "own workspace" is then the one on screen.
    const uint32_t from = outputOf(id);
    if (!tiles(w) || w.maximized() || w.fullscreen() || (!from && tiledWorkspaceOf(id) != w.workspace)) return false;
    drag_ = Drag{};
    drag_.phase = Drag::Armed;
    drag_.win = id;
    drag_.fromOutput = from;
    drag_.ws = drag_.view = from ? world.workspaces.active : w.workspace;
    drag_.press = {pointerX_, pointerY_};
    return true;
}

void Interface::dragPointer() {
    if (again_.win && drag_.phase == Drag::Landing) {
        if (std::hypot(pointerX_ - again_.press.first, pointerY_ - again_.press.second) < kBeginPx) return;
        // From as far as it has come.
        const float s = static_cast<float>(springAt(MS_CURVE_HERO, nowMs() - drag_.hero.start));
        const float from = (1.f - drag_.hero.had) * (1.f - s);
        dragFinish();  // (armed: again_)
        if (drag_.phase != Drag::Armed) return;
        dragBegin(std::clamp(from, 0.f, 1.f));
    }
    if (drag_.phase == Drag::Armed) {
        if (std::hypot(pointerX_ - drag_.press.first, pointerY_ - drag_.press.second) < kBeginPx) return;
        dragBegin();
    }
    if (drag_.phase != Drag::Dragging) return;
    placeCard(MS_CURVE_INSTANT);
    // Carried across onto another monitor: the card goes on with the pointer.
    for (ms_handle n : {drag_.icon, drag_.card, drag_.picture})
        if (n) host.nodeSpan(n, true);
    // At the edge: (re)start the dwell; away from it: forget it.
    // The strip's ends: top/bottom for the column, left/right for the row.
    const StripAxis ax = axis();
    const double along = ax.along(pointerX_, pointerY_);
    const int length = ax.length(world.output.rect);
    // Not where another monitor carries on past that end (nor on one).
    const bool offMain = pointerOutput() != nullptr;
    // Nor over a monitor's preview or symbol: a target, not the strip's end.
    const bool standIn = drag_.zoomed && outStandInAt(pointerX_, pointerY_) != 0;
    // At 1:1, held at the very edge: zoom out. Zoomed out, within the band:
    // the camera glides that way.
    const bool edge = !drag_.zoomed && stripEndAt() != 0;
    const double band = std::max(kGlideBandMin, length * kGlideBandShare);
    drag_.edgeDir = 0;
    if (drag_.zoomed && length > 0 && !offMain && !standIn) {
        if (along < band) drag_.edgeDir = -1, drag_.edgeDepth = (band - along) / band;
        else if (along > length - band) drag_.edgeDir = 1, drag_.edgeDepth = (along - (length - band)) / band;
    }
    if (drag_.edgeDir && !drag_.edgeTimer) drag_.edgeTimer = host.timerStart(kGlideTickMs, true);
    else if (!drag_.edgeDir && drag_.edgeTimer) {
        host.timerCancel(drag_.edgeTimer);
        drag_.edgeTimer = 0;
    }
    if (!edge) drag_.stepped = false;
    if (edge && !drag_.dwellTimer) drag_.dwellTimer = host.timerStart(!freeMode() ? kDwellMs : drag_.stepped ? kStepOutMs : kStepMs, false);
    else if (!edge && drag_.dwellTimer) {
        host.timerCancel(drag_.dwellTimer);
        drag_.dwellTimer = 0;
    }
    // On the bar's empty part, its own workspace in view: the other way after a moment.
    const uint32_t kept = fixedOf(drag_.ws);
    const bool bar = freeMode() && !edge && !drag_.zoomed && !drag_.fromOutput && drag_.view == drag_.ws && kept <= kFixedCount && barEmptyAt(pointerX_, pointerY_);
    if (bar && !drag_.barTimer && !drag_.convert) drag_.barTimer = host.timerStart(kBarMs, false);
    else if (!bar) {
        drag_.convert = false;
        if (drag_.barTimer) host.timerCancel(drag_.barTimer);
        drag_.barTimer = 0;
    }
    dragIcons();
    dragTarget();
}

int Interface::stripEndAt() const {
    if (pointerOutput()) return 0;
    const StripAxis ax = axis();
    const double along = ax.along(pointerX_, pointerY_);
    const int length = ax.length(world.output.rect);
    auto open = [&](double a) {
        double x = 0, y = 0;
        ax.point(a, ax.across(pointerX_, pointerY_), x, y);
        return !offMainAt(x, y);
    };
    if (along <= kEdgePx) return open(-2.0) ? -1 : 0;
    if (along >= length - 1 - kEdgePx) return open(length + 2.0) ? 1 : 0;
    return 0;
}

bool Interface::barAt(double x, double y) const {
    if (pointerOutput() || offMainAt(x, y)) return false;
    const ms_rect o = world.output.rect, u = world.output.usable;
    const double least = kEdgePx + 1;
    if (topBarLayout()) return y < std::max<double>(u.y, least);
    if (bottomBarLayout()) return y >= o.h - std::max<double>(o.h - (u.y + u.h), least);
    if (settings_.barEdge == "left") return x < std::max<double>(u.x, least);
    return x >= o.w - std::max<double>(o.w - (u.x + u.w), least);
}

bool Interface::barEmptyAt(double x, double y) const {
    if (!barAt(x, y) || inside(homeIcon_, x, y) || inside(minimizeDrop_, x, y)) return false;
    return std::none_of(winIcons_.begin(), winIcons_.end(), [&](const auto &i) { return inside(i.second, x, y); });
}

int Interface::iconWorkspaceAt(double x, double y) const {
#ifdef MYSHELL_HAVE_SKIA
    if (skiaBar_ && skiaBar_->away()) return -1;  // past its edge: where its icons would be is a window
#endif
    if (homeIcon_.w > 0 && inside(homeIcon_, x, y)) return 0;
    for (const auto &[id, r] : winIcons_) {
        auto it = world.windows.find(id);
        if (it == world.windows.end() || !inside(r, x, y)) continue;
        const Window &w = it->second;
        if (!w.mapped() || w.minimized() || pips_.count(id) || w.workspace == 0) continue;
        return static_cast<int>(w.workspace);
    }
    return -1;
}

// Over a window's icon in the bar (or the home icon): held there, the view
// switches to its workspace (the desktop's) for the drop. Not zoomed out
// (the strip is there for that), and not to a workspace that's full.
void Interface::dragIcons() {
    int hover = -1;
    if (!drag_.zoomed) {
        hover = iconWorkspaceAt(pointerX_, pointerY_);
        // Room for one more: its own workspace always has room for it.
        const uint32_t ws = hover > 0 ? static_cast<uint32_t>(hover) : 0;
        if (ws && ws != drag_.ws && !roomOn(ws, drag_.win)) hover = -1;
    }
    if (hover == drag_.iconHover) return;
    drag_.iconHover = hover;
    if (drag_.iconTimer) host.timerCancel(drag_.iconTimer);
    drag_.iconTimer = 0;
    if (hover >= 0 && static_cast<uint32_t>(hover) != drag_.view) drag_.iconTimer = host.timerStart(kIconDwellMs, false);
}

// Held at the edge at 1:1: zoom out (the glide takes over from there). In full UI mode the next workspace first.
void Interface::dragEdge() {
    drag_.dwellTimer = 0;
    if (drag_.phase != Drag::Dragging || drag_.zoomed) return;
    if (freeMode() && !std::exchange(drag_.stepped, true) && dragStep(stripEndAt())) {
        dragPointer();  // the wait for the whole strip
        return;
    }
    dragEnterZoom();
    dragPointer();  // the band, at once
}

// The workspace beside the one in view, that way, comes on screen for the drop. Past the last dynamic one, before the
// first, or where the next takes no more: a new one, tiled however new ones start. False: nothing that way.
bool Interface::dragStep(int dir) {
    const uint32_t v = drag_.view, fixed = firstFixed(), count = wsCount();
    if (!dir || v >= count || isSolo(v) || fixedOf(v) > kFixedCount) return false;
    const uint32_t n = dir > 0 ? v + 1 : v > 0 ? v - 1 : 0;
    const bool takes = n >= 1 && n < count && !isSolo(n) && fixedOf(n) <= kFixedCount && ((n == drag_.ws && !drag_.fromOutput) || roomOn(n, drag_.win));
    // A new one: not among the numbered ones, nor beside an empty one, or its own tiled one where it is alone (the same
    // again).
    const auto t = tiles_.find(v);
    const int there = t == tiles_.end() ? 0 : t->second.count();
    const bool fresh = !(v == 0 && dir < 0) && !(v >= fixed && (dir > 0 || n >= fixed)) &&
                       !(v > 0 && (!there || (there == 1 && v == drag_.ws && !drag_.fromOutput && !floatsOn(v))));
    uint32_t to = kNoWorkspace;
    if (takes && !(dir > 0 && v < fixed && n >= fixed && fresh)) {
        to = n;
    } else {
        if (!fresh) return false;
        uint32_t at = dir > 0 ? v + 1 : v;
        clearWsOutlines();  // (their workspaces' numbers move)
        if (!insertWorkspace(at)) return false;
        tiles_[at].setFloats(false);
        if (at <= drag_.ws) ++drag_.ws;
        to = at;
    }
    drag_.target = Drag::None;
    drag_.place.clear();
    drag_.view = to;
    host.camera(static_cast<float>(to), 1.f);
    host.activateWorkspace(to);
    dragTarget();
    return true;
}

// A tick of the edge glide: the camera follows freely that way (settling
// on the nearest workspace once it stops: scrollBy), once the zoom has
// all but arrived; never onto workspace 0 (scrollBy's floor). What's under
// the pointer moves with it: the target again.
void Interface::dragEdgeGlide() {
    if (drag_.phase != Drag::Dragging || !drag_.zoomed || !drag_.edgeDir) {
        if (drag_.edgeTimer) host.timerCancel(drag_.edgeTimer);
        drag_.edgeTimer = 0;
        return;
    }
    if (cameraZoom_ > kViewZoom + 0.03f) return;
    const double depth = std::clamp(drag_.edgeDepth, 0.0, 1.0);
    scrollBy(drag_.edgeDir * kGlideSpeed * depth * depth * kGlideTickMs / 1000.0);
    dragTarget();
}

// The carried window's own zoomed-out view (the overview's, if it's open).
void Interface::dragEnterZoom() {
    if (drag_.zoomed) return;
    drag_.zoomed = true;
    if (ov_.open) return;
    drag_.camera = static_cast<float>(drag_.view);
    host.camera(drag_.camera, kViewZoom);
}

// Back at 1:1 on ws. In the overview the view stays, going where the window
// went if the drop moved it to another workspace.
void Interface::dragZoomIn(uint32_t ws) {
    if (!drag_.zoomed) {
        // A bar icon moved the view: back to where the window is.
        if (drag_.view != ws && !ov_.open) {
            host.camera(static_cast<float>(ws), 1.f);
            host.activateWorkspace(ws);
        }
        drag_.view = ws;
        return;
    }
    drag_.zoomed = false;
    drag_.view = ws;
    if (ov_.open) {
        if (drag_.target == Drag::Gap || drag_.target == Drag::Workspace) {
            ov_.camera = static_cast<float>(ws);
            host.camera(ov_.camera, kViewZoom);
        }
        return;
    }
    host.camera(static_cast<float>(ws), 1.f);
    host.activateWorkspace(ws);
}

// The card (kCardPx on screen, centred on the pointer) in the px of a box
// of workspace ws: zoomed out it's bigger there by 1/zoom.
ms_rect Interface::cardIn(uint32_t ws, const ms_rect &box) const {
    if (MS_SPACE_IS_OUTPUT(ws)) {
        // An extra monitor's px (roles/extra_outputs.cpp), at 1:1.
        const OutputInfo *o = world.extraOutput(MS_SPACE_OUTPUT_ID(ws));
        double px = pointerX_ - (o ? o->rect.x : 0), py = pointerY_ - (o ? o->rect.y : 0);
        // Over its preview or symbol: the same place on the monitor.
        double sx = 0, sy = 0;
        if (o && outStandInAt(pointerX_, pointerY_, &sx, &sy) == o->id) px = sx, py = sy;
        const int x = static_cast<int>(std::lround(px)), y = static_cast<int>(std::lround(py));
        return {x - kCardPx / 2 - box.x, y - kCardPx / 2 - box.y, kCardPx, kCardPx};
    }
    double lx = 0, ly = 0;
    toSpace(ws, pointerX_, pointerY_, lx, ly);
    const float z = cameraZoom_ > 0.01f ? cameraZoom_ : 1.f;
    const int px = static_cast<int>(std::lround(kCardPx / z));
    return {static_cast<int>(std::lround(lx)) - px / 2 - box.x, static_cast<int>(std::lround(ly)) - px / 2 - box.y, px, px};
}

void Interface::clearWsOutlines() {
    for (auto &[id, n] : drag_.wsOutlines) host.nodeDestroy(n);
    for (ms_handle n : drag_.fadingOutlines) host.nodeDestroy(n);
    if (drag_.gapHandle) host.nodeDestroy(drag_.gapHandle);
    drag_.wsOutlines.clear();
    drag_.fadingOutlines.clear();
    drag_.gapHandle = 0;
    drag_.outlinesWs = 0;
}

// The outlines there go (fading; destroyed once they've settled).
void Interface::fadeWsOutlines() {
    for (auto &[id, n] : drag_.wsOutlines) {
        host.nodeSet(n, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
        drag_.fadingOutlines.push_back(n);
    }
    drag_.wsOutlines.clear();
}

// Outlines on workspace ws at `rects` (its space): each window's springs
// there from where it is; a new one grows out of its window's tile there
// (the carried window's out of the card), fading in; one no longer wanted
// fades out. Another workspace than the last: those all fade out.
void Interface::dragOutlines(uint32_t ws, const std::vector<std::pair<uint64_t, ms_rect>> &rects) {
    if (ws != drag_.outlinesWs) fadeWsOutlines();
    drag_.outlinesWs = ws;
    std::map<uint64_t, ms_handle> keep;
    std::map<uint64_t, ms_rect> now;
    if (MS_SPACE_IS_OUTPUT(ws)) {
        if (auto t = outTiles_.find(MS_SPACE_OUTPUT_ID(ws)); t != outTiles_.end())
            for (auto &[id, r] : outTileRects(MS_SPACE_OUTPUT_ID(ws), t->second)) now[id] = r;
    } else if (auto t = tiles_.find(ws); t != tiles_.end()) {
        for (auto &[id, r] : tileRects(t->second)) now[id] = r;
    }
    const float radius = windowRadius();
    const ui::Rgba tint = themePalette().primary;
    for (auto &[id, r] : rects) {
        const bool self = id == drag_.win;
        auto it = drag_.wsOutlines.find(id);
        ms_handle n = 0;
        if (it != drag_.wsOutlines.end()) {
            n = it->second;
            drag_.wsOutlines.erase(it);
        } else {
            n = host.nodeCreate(MS_NODE_OUTLINE);
            ms_rect from = r;
            if (auto c = now.find(id); c != now.end()) from = c->second;
            else if (self && drag_.phase == Drag::Dragging && (drag_.card || drag_.picking || drag_.carry)) from = cardIn(ws, {0, 0, 0, 0});
            host.nodeSet(n, Node().rect(from.x, from.y, from.w, from.h).radius(radius).z(heights_.window + kOutlineLift)
                                .color(tint.r, tint.g, tint.b, self ? 1.f : 0.6f).color2(0, 0, 0, 0.25f).ring(self ? 3.f : 2.f)
                                .shadow(false).space(ws).opacity(0.f).instant());
        }
        host.nodeSet(n, Node().rect(r.x, r.y, r.w, r.h).curve(MS_CURVE_WINDOW_RESIZE));
        host.nodeSet(n, Node().opacity(1.f).curve(MS_CURVE_WINDOW_FADE));
        keep[id] = n;
    }
    fadeWsOutlines();  // what's left over
    drag_.wsOutlines = std::move(keep);
}

// The strip parts at the gap before workspace `before` into a slot a whole
// workspace wide for the new one (0: shut). Moved to another gap, the old
// slot shuts from where it is while the new one opens (the core keeps a
// shutting slot beside the open one), each with its symbolic; back to the
// one still shutting, it opens again from where it is.
void Interface::dragSlot(uint32_t before) {
    if (before == drag_.slot) return;
    const uint32_t old = drag_.slot;
    const ms_handle oldFrame = drag_.slotFrame, oldFill = drag_.slotFill;
    drag_.slotFrame = drag_.slotFill = 0;
    if (before && before == drag_.slotShut) {
        drag_.slotFrame = drag_.slotShutFrame;
        drag_.slotFill = drag_.slotShutFill;
        drag_.slotShutFrame = drag_.slotShutFill = 0;
        drag_.slotShut = 0;
    }
    if (old) {
        // One shutting before it goes (the core's goes too).
        for (ms_handle n : {drag_.slotShutFrame, drag_.slotShutFill})
            if (n) host.nodeDestroy(n);
        drag_.slotShutFrame = oldFrame;
        drag_.slotShutFill = oldFill;
        drag_.slotShut = old;
        slotSymbolic(old, drag_.slotShutFrame, drag_.slotShutFill, false, MS_CURVE_OVERVIEW);
        if (!before) host.stripSlot(old, 0.f);
    }
    drag_.slot = before;
    if (before) {
        if (!drag_.slotFrame) slotSymbolic(before, drag_.slotFrame, drag_.slotFill, false, MS_CURVE_INSTANT);
        host.stripSlot(before, 1.f);
        slotSymbolic(before, drag_.slotFrame, drag_.slotFill, true, MS_CURVE_OVERVIEW);
    }
}

// The new workspace's symbolic in the slot: its frame (the workspaces'
// tint) and the carried window's tile there, alone, filled. Placed in the
// space of a workspace beside the gap, which the slot moves half its
// width; on the slot's own curve, so both stay inside it as it opens and
// shuts: the frame opens along the strip from the gap's middle, the tile
// fills out from the middle both ways. Shut: nothing left at the gap's
// middle (the nodes stay until the drag ends).
void Interface::slotSymbolic(uint32_t g, ms_handle &slotFrame, ms_handle &slotFill, bool open, uint32_t curve) {
    if (!g) return;
    const StripAxis ax = axis();
    const bool row = ax.row;
    const int L = ax.length(world.output.rect);
    // Beside the gap: the workspace after it, or the last one before it.
    const bool after = g < world.workspaces.count;
    const uint32_t anchor = after ? g : g - 1;
    // The gap (strip px at zoom 1 in that workspace's space), the gap's
    // middle there, and where the slot's workspace is relative to it.
    const double gapL = (strip_.gapRest + strip_.gapOut) / kViewZoom;
    const double mid = after ? -gapL / 2 : L + gapL / 2;
    const double shift = after ? -(L + gapL) : (L + gapL);
    auto place = [&](ms_rect r, bool both) {
        ms_rect o = r;
        (row ? o.x : o.y) += static_cast<int>(std::lround(shift));
        if (open) return o;
        // Shut: collapsed onto the gap's middle along the strip (and
        // across, for the tile).
        ms_rect c = r;
        if (row) c.x = static_cast<int>(std::lround(mid)), c.w = 0;
        else c.y = static_cast<int>(std::lround(mid)), c.h = 0;
        if (both) {
            if (row) c.y = r.y + r.h / 2, c.h = 0;
            else c.x = r.x + r.w / 2, c.w = 0;
        }
        return c;
    };
    const ms_rect t = tileArea();
    const ms_rect tile = t;  // alone: all of it
    const float radius = windowRadius();
    const ui::Rgba tint = themePalette().primary;
    if (!slotFrame) {
        slotFrame = host.nodeCreate(MS_NODE_RECT);
        host.nodeSet(slotFrame, Node().z(0.02f).radius(radius).color(tint.r, tint.g, tint.b, 0.22f).shadow(false));
    }
    if (!slotFill) {
        slotFill = host.nodeCreate(MS_NODE_RECT);
        host.nodeSet(slotFill, Node().z(heights_.window + kOutlineLift).radius(radius).color(tint.r, tint.g, tint.b, 0.40f).shadow(false));
    }
    const ms_rect f = place(t, false), w = place(tile, true);
    Node frame = Node().rect(f.x, f.y, f.w, f.h).space(anchor), fill = Node().rect(w.x, w.y, w.w, w.h).space(anchor);
    if (curve == MS_CURVE_INSTANT) {
        frame.instant();
        fill.instant();
    } else {
        frame.curve(curve);
        fill.curve(curve);
    }
    host.nodeSet(slotFrame, frame);
    host.nodeSet(slotFill, fill);
}

// The carried window's picture on the card at (x, y): 85 % of the window's box, its aspect,
// centred on the card.
ms_frect Interface::pictureBox(float x, float y) const {
    const float cx = x + kCardPx / 2.f, cy = y + kCardPx / 2.f;
    return {cx - drag_.pictureW / 2.f, cy - drag_.pictureH / 2.f, float(drag_.pictureW), float(drag_.pictureH)};
}

// Where the card's top-left is with the pointer on its centre: fractions
// kept, so the card follows the pointer between pixels at scale 1.
static float cardAt(double pointer) { return static_cast<float>(pointer) - kCardPx / 2.f; }

// The carried symbolic as a Skia canvas: the app's icon at the card's size on the output (0 without
// Skia or canvases: the caller makes the core's icon node).
ms_handle Interface::carryIcon(const std::string &appId) {
#ifdef MYSHELL_HAVE_SKIA
    if (!host.canCanvas()) return 0;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!carry_) carry_ = new ui::CarryIcon(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
    const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    return carry_->create(appId, px(static_cast<float>(kCardIconPx * scale)));
#else
    (void)appId;
    return 0;
#endif
}

#ifdef MYSHELL_HAVE_SKIA
namespace {
// A capture's memfd as an image (ABGR8888 in DRM terms: R first in memory, premultiplied). Closes the fd.
sk_sp<SkImage> captureImage(ms_capture &cap) {
    sk_sp<SkImage> img;
    if (cap.fd >= 0 && cap.width && cap.height && cap.stride >= cap.width * 4) {
        const size_t len = size_t(cap.stride) * cap.height;
        void *p = ::mmap(nullptr, len, PROT_READ, MAP_PRIVATE, cap.fd, 0);
        if (p != MAP_FAILED) {
            const SkImageInfo info = SkImageInfo::Make(int(cap.width), int(cap.height), kRGBA_8888_SkColorType, kPremul_SkAlphaType);
            img = SkImages::RasterFromPixmapCopy(SkPixmap(info, p, cap.stride));
            ::munmap(p, len);
        }
    }
    if (cap.fd >= 0) ::close(cap.fd);
    return img;
}
}  // namespace
#endif

// The window's picture in a SNAPSHOT node that is never shown (0: a core without node_texture). Fetched
// at once, not by the first paint: in a process of its own that is a question, and what was asked for before
// a question the core applies, and may draw, without what comes after: the window gone and its canvas not
// painted yet, a frame of bare glass.
ms_handle Interface::pictureOf(const Window &w) {
    if (!host.canNodeTexture()) return 0;
    const ms_handle snap = host.nodeCreate(MS_NODE_SNAPSHOT);
    host.nodeSnapshot(snap, w.surface);
    host.nodeSet(snap, Node().screen().rect(0, 0, 0, 0).opacity(0.f).shadow(false).rim(false).catchPointer(false).instant());
    ms_texture t{};
    host.nodeTexture(snap, t);
    return snap;
}

// A carry canvas over `sb` (screen): the window's capture closing onto a card of cardW x cardH
// about (gx, gy) under the fading-in symbolic, drawn over the Skia bar and islands but cast at the
// carried height (its shadow under the popouts, over the windows). 0 without Skia or canvases.
ms_handle Interface::carryCanvas(const Window &w, const ms_rect &sb, float gx, float gy, float cardW, float cardH, float cardRadius,
                                 float iconPx, const float fill[4]) {
#ifdef MYSHELL_HAVE_SKIA
    if (!host.canCanvas() || sb.w <= 0 || sb.h <= 0) return 0;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!carry_) carry_ = new ui::CarryIcon(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
    // The window's picture: on the GPU in a SNAPSHOT node that is never shown, sampled straight
    // from the core's texture; read back through memory only on a core without node_texture.
    ms_handle snap = pictureOf(w);
    sk_sp<SkImage> picture;
    if (!snap) {
        ms_capture cap{-1, 0, 0, 0, 0, 1.f};
        if (host.surfaceCapture(w.surface, cap)) picture = captureImage(cap);
    }
    float picOpacity = 1.f;
    const bool hasGlass = windowGlass(w, &picOpacity) != MS_MATERIAL_NONE;
    const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    // A dialog's card shows its window's app (roles/dialogs.cpp).
    const ms_handle node = carry_->createPickup(rideRoot(w).appId, snap, picture, sb.w, sb.h, scale, gx, gy, cardW, cardH, cardRadius, iconPx,
                                                windowRadius(), fill, hasGlass, picOpacity);
    if (!node) return 0;
    decorationCarry(w, node, float(sb.h));
    host.glassFrom(node, w.surface);
    host.nodeSet(node, Node().screen().rect(sb.x, sb.y, sb.w, sb.h).z(carriedZ()).order(heights_.zFor(2.f) + 0.01f).opacity(1.f).catchPointer(false).instant());
    return node;
#else
    (void)w, (void)sb, (void)gx, (void)gy, (void)cardW, (void)cardH, (void)cardRadius, (void)iconPx, (void)fill;
    return 0;
#endif
}

// Picked up with Skia: one canvas the window's size on screen carries the whole thing (the
// window's capture, the card's body, the symbolic), so it all moves with the pointer as one.
// False: no Skia, no canvases (the caller takes the core's path).
// `from`: how far it is the card already (picked up again as it landed), 0 the window.
bool Interface::carryPickup(const Window &w, const ms_rect &sb, float from) {
    uint32_t material;
    float fill[4];
    motionBody(w, material, fill, true);  // the theme's glass colour (myshell-glass) over the blur
    float opacity = 1.f;
    windowGlass(w, &opacity);
#ifdef MYSHELL_HAVE_SKIA
    if (!host.canCanvas() || sb.w <= 0 || sb.h <= 0) return false;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!carry_) carry_ = new ui::CarryIcon(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
    // The card turns up under the pointer, the window closing in on it from where it lies.
    const float gx = std::clamp(static_cast<float>(pointerX_ - sb.x), 0.f, float(sb.w));
    const float gy = std::clamp(static_cast<float>(pointerY_ - sb.y), 0.f, float(sb.h));
    ms_handle snap = pictureOf(w);
    sk_sp<SkImage> picture;
    if (!snap) {
        ms_capture cap{-1, 0, 0, 0, 0, 1.f};
        if (host.surfaceCapture(w.surface, cap)) picture = captureImage(cap);
    }
    const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    const ms_handle node = carry_->createHero(w.appId, snap, picture, sb.w, sb.h, scale, gx, gy, float(kCardPx), float(kCardPx), windowRadius(),
                                              float(kCardIconPx), windowRadius(), fill, opacity);
    float cx = 0, cy = 0;
    int nw = 0, nh = 0;
    if (!node || !carry_->heroOrigin(node, cx, cy, nw, nh)) {
        if (node) carry_->destroy(node);
        return false;
    }
    decorationCarry(w, node, float(sb.h));
    if (from > 0.f) carry_->setProgress(node, from);
    host.glassFrom(node, w.surface);
    host.nodeFollow(node, pointerX_, pointerY_);
    host.nodeSet(node, Node().screen().rectF(float(pointerX_ - cx), float(pointerY_ - cy), float(nw), float(nh)).z(carriedZ()).order(heights_.zFor(2.f) + 0.01f)
                           .opacity(1.f).catchPointer(false).instant());
    drag_.pickG = {cx, cy};
    drag_.grip = {gx / sb.w, gy / sb.h};
    drag_.icon = node;
    drag_.carry = true;
    drag_.pickFrom = {0, 0, nw, nh};
    drag_.pickW = float(sb.w);
    drag_.pickT = drag_.pickFromT = from;
    drag_.pickStart = nowMs();
    drag_.pickTimer = host.timerStart(kGlideTickMs, true);
    return true;
#else
    (void)w, (void)sb, (void)from, (void)fill, (void)opacity;
    return false;
#endif
}

// The canvas rides the pointer: the card's centre on it, the window's picture (while it shows)
// where it lay relative to the card, as the original's card tree carried both.
void Interface::carryPlace() {
    if (!drag_.carry || !drag_.icon) return;
    const ms_rect &f = drag_.pickFrom;
    const float k = carryZoom();
#ifdef MYSHELL_HAVE_SKIA
    if (carry_) carry_->setZoom(drag_.icon, k);
#endif
    host.nodeFollow(drag_.icon, pointerX_, pointerY_);
    host.nodeSet(drag_.icon, Node().rectF(float(pointerX_ - drag_.pickG.first * k), float(pointerY_ - drag_.pickG.second * k), f.w * k, f.h * k).instant());
}

// The canvas over its own size: the card is always the card, the window as large as it will be where it is.
float Interface::carryZoom() const { return drag_.zoom + (1.f - drag_.zoom) * drag_.pickT; }

// Into the window (its size times `zoom` on screen) or the card, from what it is now.
void Interface::carryAim(bool window, float zoom) {
    if (!drag_.carry) return;
    const float to = window ? 0.f : 1.f;
    if (!window) zoom = drag_.zoomTo;
    if (to == drag_.pickTo && std::abs(zoom - drag_.zoomTo) < 0.002f) return;
    if (drag_.pickT > 0.98f) drag_.zoom = zoom;
    drag_.zoomFrom = drag_.zoom, drag_.zoomTo = zoom;
    drag_.pickFromT = drag_.pickT, drag_.pickTo = to;
    drag_.pickStart = nowMs();
    if (!drag_.pickTimer) drag_.pickTimer = host.timerStart(kGlideTickMs, true);
}

void Interface::carryTick() {
    // The hero spring (HeroMotion): settled within a hair of the card.
    const double s = springAt(MS_CURVE_HERO, nowMs() - drag_.pickStart);
    const bool there = s >= 0.995;
    drag_.pickT = there ? drag_.pickTo : std::clamp(drag_.pickFromT + (drag_.pickTo - drag_.pickFromT) * static_cast<float>(s), 0.f, 1.f);
    drag_.zoom = there ? drag_.zoomTo : drag_.zoomFrom + (drag_.zoomTo - drag_.zoomFrom) * static_cast<float>(s);
#ifdef MYSHELL_HAVE_SKIA
    if (carry_) carry_->setProgress(drag_.icon, drag_.pickT);
#endif
    carryPlace();
    if (there && drag_.pickTimer) {
        host.timerCancel(drag_.pickTimer);
        drag_.pickTimer = 0;
    }
}

// The drop: the canvas becomes the plain symbolic on the card's square, for the landing.
void Interface::carryToIcon() {
    if (!drag_.carry) return;
    if (drag_.pickTimer) host.timerCancel(drag_.pickTimer);
    drag_.pickTimer = 0;
    drag_.carry = false;
#ifdef MYSHELL_HAVE_SKIA
    const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    if (carry_) carry_->toIcon(drag_.icon, px(static_cast<float>(kCardIconPx * kLandIconZoom * scale)));
#endif
}

void Interface::dragIconDestroy(ms_handle node) {
    if (!node) return;
#ifdef MYSHELL_HAVE_SKIA
    if (carry_ && carry_->owns(node)) {
        carry_->destroy(node);
        return;
    }
#endif
    host.nodeDestroy(node);
}

// The carried symbolic's canvas (onCanvasPaint); false for any other node.
bool Interface::carryPaint(ms_handle node, const ms_canvas_target &t) {
#ifdef MYSHELL_HAVE_SKIA
    if (!carry_ || !carry_->owns(node)) return false;
    carry_->paint(node, t);
    return true;
#else
    (void)node;
    (void)t;
    return false;
#endif
}

// A reload: the carried symbolic's canvases go (a drag in flight is not carried over).
void Interface::carryUnload() {
    growthUnload();
#ifdef MYSHELL_HAVE_SKIA
    delete carry_;
    carry_ = nullptr;
#endif
}

// Picked up: the window turns into its card under the pointer, by the
// reverse of the splash's reveal — its own box (glass, shadow, rim) closes
// in on the card, the content covered in place by the closing edge and the
// window zooming down to 85 % about the card's centre, while the app's icon
// shrinks onto the card fading in; carried at 1.4 over the windows. When
// the box has landed on the card the card node takes over there, the same
// shape and body, and the window is hidden until the drop.
void Interface::dragBegin(float from) {
    soloLand(drag_.win);
    auto it = world.windows.find(drag_.win);
    if (it == world.windows.end()) {
        drag_ = Drag{};
        return;
    }
    const Window &w = it->second;
    drag_.phase = Drag::Dragging;
    skiaBarSync();
    // Picked up in the overview: already in its zoomed-out view.
    drag_.zoomed = ov_.open;
    dockDragging();
    outSymbolsSync();  // off its monitor's preview
    const ms_rect r = windowBox(w);
    const float radius = windowRadius();
    // Its own tile first: where a drop would put it back.
    if (drag_.fromOutput) dragOutlines(dragHome(), outPreview(drag_.fromOutput));
    else if (auto t = tiles_.find(drag_.ws); t != tiles_.end() && !t->second.floats()) dragOutlines(drag_.ws, dragPreview(&t->second, mainSpace(), true));
    if (host.canReveal() && carryPickup(w, dragHomeScreen(decorated(w) ? decorationOuter(r) : r), from)) {
        // Skia draws the whole pick-up; the live window waits hidden at its tile for the drop.
        applyWindowLook(w);
        applyDecoration(w);
        decorationDrop(w.id);
        host.item(w.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).opacity(0.f).passthrough(true).instant());
        // Closed while hidden (a dot at its centre), so showing it at the drop can't flash it whole.
        const ms_rect dot{r.w / 2, r.h / 2, 0, 0};
        revealWindow(w, dot, 0.f, dot, 0.f, MS_CURVE_INSTANT);
        return;
    }
    // The icon, the drop's in reverse: twice its size on the card's centre
    // and clear, shrinking onto the card as it fades in. Skia draws it on a
    // canvas when it can; else the core's icon node.
    drag_.icon = carryIcon(w.appId);
    const bool canvasIcon = drag_.icon != 0;
    if (!canvasIcon) drag_.icon = host.nodeCreate(MS_NODE_ICON);
    const int ip = px(kCardIconPx * kLandIconZoom);
    const float cx = float(pointerX_), cy = float(pointerY_);
    host.nodeSet(drag_.icon, Node().rectF(cx - ip / 2.f, cy - ip / 2.f, float(ip), float(ip)).opacity(0.f).z(carriedZ() + 0.01f).shadow(false).screen().instant());
    if (!canvasIcon) host.nodeSet(drag_.icon, Node().icon(w.appId));
    host.nodeSet(drag_.icon, Node().opacity(1.f).curve(MS_CURVE_HERO, true));
    if (!host.canReveal()) {
        // A core without item_reveal: the card straight away.
        host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
        dragHandOver();
        return;
    }
    drag_.picking = true;
    applyWindowLook(w);  // carried, the card's body
    applyDecoration(w);
    applyEdgeCover(w);
    if (w.mapped()) {
        const ms_handle p = host.nodeCreate(MS_NODE_SNAPSHOT);
        host.nodeSnapshot(p, w.surface);
        // The window's picture carries it: the picture shrinks from the box
        // into the card, and the live window is hidden. It keeps its
        // motion in flight, unseen, so its settle still hands over to the card.
        drag_.picture = p;
        const ms_rect sb = dragHomeScreen(r);
        drag_.pictureW = std::max(1, px(sb.w * kLandFrom));
        drag_.pictureH = std::max(1, px(sb.h * kLandFrom));
        host.nodeSet(p, Node().screen().rect(sb.x, sb.y, sb.w, sb.h).z(carriedZ()).radius(radius).color(0, 0, 0, 0).shadow(true).rim(true).catchPointer(false).instant());
        host.item(w.surface, Item().opacity(0.f).passthrough(true).instant());
    } else {
        host.item(w.surface, Item().passthrough(true).instant());
        const ms_rect full{0, 0, r.w, r.h};
        revealWindow(w, full, radius, full, radius, MS_CURVE_INSTANT);
    }
    placeCard(MS_CURVE_HERO);
    drag_.landTimer = host.timerStart(kLandMs, false);
}

// The box has closed in on the card: the card node takes over there.
void Interface::dragHandOver() {
    drag_.picking = false;
    if (drag_.landTimer) host.timerCancel(drag_.landTimer);
    drag_.landTimer = 0;
    auto it = world.windows.find(drag_.win);
    if (it == world.windows.end()) return;
    const Window &w = it->second;
    uint32_t material;
    float fill[4];
    motionBody(w, material, fill);
    const float x = cardAt(pointerX_), y = cardAt(pointerY_);
    drag_.card = host.nodeCreate(MS_NODE_RECT);
    host.nodeSet(drag_.card, Node().rectF(x, y, kCardPx, kCardPx).radius(windowRadius()).z(carriedZ()).color(fill[0], fill[1], fill[2], fill[3])
                                 .material(material).rim(true).shadow(true).screen().instant());
    if (drag_.picture) {
        // The window, at 85 % of its own size and aspect on the pointer, un-reveals from all
        // four sides, held where it lies, into the card's centre until nothing is left behind the
        // icon. The card stays as the symbolic. Hidden, the picture waits there for the drop.
        const ms_frect pb = pictureBox(x, y), centre{x + kCardPx / 2.f, y + kCardPx / 2.f, 0.f, 0.f};
        if (host.canNodePicture()) {
            host.nodePictureF(drag_.picture, &pb, &pb, windowRadius(), MS_CURVE_INSTANT);
            host.nodeSet(drag_.picture, Node().z(carriedZ() + 0.005f).shadow(false).rim(false));
            host.nodePictureF(drag_.picture, &pb, &centre, 0.f, MS_CURVE_HERO);
        } else {
            // A core without node_picture: the picture simply fades.
            host.nodeSet(drag_.picture, Node().opacity(0.f).curve(MS_CURVE_HERO, true));
        }
    }
    host.itemReveal(w.surface, nullptr);
    decorationDrop(w.id);  // the card is the window now
    // Hidden at its tile, unzoomed, for whatever comes next.
    const ms_rect r = windowBox(w);
    host.item(w.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).opacity(0.f).passthrough(true).instant());
    host.nodeSet(drag_.icon, Node().opacity(1.f).instant());
    placeCard(MS_CURVE_INSTANT);
}

// The card centred on the pointer (screen). While the window's box is still
// closing in, the box and its content edge head there instead.
void Interface::placeCard(uint32_t curve) {
    if (drag_.carry) {
        carryPlace();
        return;
    }
    const float x = cardAt(pointerX_), y = cardAt(pointerY_);
    const float ix = x + (kCardPx - kCardIconPx) / 2.f, iy = y + (kCardPx - kCardIconPx) / 2.f;
    for (ms_handle n : {drag_.card, drag_.picture, drag_.icon}) host.nodeFollow(n, pointerX_, pointerY_);
    if (drag_.picking) {
        auto it = world.windows.find(drag_.win);
        if (it == world.windows.end()) return;
        // Zooming down to 85 % about the card's centre as it closes in.
        const ms_rect box = windowBox(it->second), card = cardIn(dragHome(), box);
        ms_rect zoomed, local;
        cardZoom(box, card, zoomed, local);
        const ms_rect dot{local.x + local.w / 2, local.y + local.h / 2, 0, 0};
        host.item(it->second.surface, Item().rect(zoomed.x, zoomed.y, zoomed.w, zoomed.h).configure(box.w, box.h).curve(MS_CURVE_HERO, true));
        if (drag_.picture) {
            const ms_frect pb = pictureBox(x, y);
            host.nodeSet(drag_.picture, Node().rectF(pb.x, pb.y, pb.w, pb.h).curve(MS_CURVE_HERO, true));
        }
        else revealWindow(it->second, local, windowRadius() * card.w / kCardPx / kLandFrom, dot, 0.f, MS_CURVE_HERO);
        host.nodeSet(drag_.icon, Node().rectF(ix, iy, kCardIconPx, kCardIconPx).curve(MS_CURVE_HERO, true));
        return;
    }
    if (drag_.card) host.nodeSet(drag_.card, Node().rectF(x, y, kCardPx, kCardPx).curve(curve, true));
    if (drag_.picture) {
        // The picture still un-revealing follows the card: held where the card is now, its clip
        // springing on to the card's centre (a jump would cut the un-reveal short).
        const ms_frect pb = pictureBox(x, y), centre{x + kCardPx / 2.f, y + kCardPx / 2.f, 0.f, 0.f};
        host.nodePictureF(drag_.picture, &pb, &centre, 0.f, MS_CURVE_HERO);
        host.nodeSet(drag_.picture, Node().rectF(pb.x, pb.y, pb.w, pb.h).curve(curve, true));
    }
    host.nodeSet(drag_.icon, Node().rectF(ix, iy, kCardIconPx, kCardIconPx).curve(curve, true));
}

// Zoomed out, the gap the pointer is in (between workspace g-1 and g, or
// past the last: g = count), 0 if none: the pointer in the gap, or within
// reach of it inside a workspace, read off what's on screen along the
// strip. `gapPx`: how wide the gap is on screen.
uint32_t Interface::dragGapAt(double &gapPx) const {
    if (!drag_.zoomed) return 0;
    // Along the strip (y for the column, x for the row) and across it.
    const StripAxis ax = axis();
    const double across = ax.across(pointerX_, pointerY_), y = ax.along(pointerX_, pointerY_);
    auto at = [&](double a, uint32_t &ws) {
        double sx = 0, sy = 0, lx, ly;
        ax.point(a, across, sx, sy);
        return host.spaceAt(sx, sy, ws, lx, ly);
    };
    // How far from `from` in `dir` what's on screen changes, and to what.
    // An open slot is a whole workspace wide: looked across all of it.
    const double scan = kScanPx + (drag_.slot ? ax.length(world.output.rect) * kViewZoom : 0.0);
    auto change = [&](double from, int dir, bool &found, uint32_t &ws) {
        uint32_t here = 0;
        const bool on = at(from, here);
        for (double d = 1; d <= scan; d += 1) {
            uint32_t s = 0;
            const bool f = at(from + dir * d, s);
            if (f != on || (f && s != here)) {
                found = f;
                ws = s;
                return d;
            }
        }
        found = false;
        return scan;
    };
    const uint32_t count = world.workspaces.count;
    uint32_t g = 0, s = 0, n = 0;
    bool f = false;
    gapPx = 2 * kWsGapPx;
    if (at(y, s)) {
        // In a workspace: within reach of its bottom edge, or its top.
        const double down = change(y, 1, f, n);
        if (down <= kGapReachPx) {
            const double wide = f ? 0 : change(y + down, 1, f, n);
            if (f && n == s + 1) g = n, gapPx = wide;
            else if (!f && s + 1 == count) g = count;
        } else {
            const double up = change(y, -1, f, n);
            if (up <= kGapReachPx && !f) {
                const double wide = change(y - up, -1, f, n);
                if (f && n + 1 == s) g = s, gapPx = wide;
            }
        }
    } else {
        // In the gap itself.
        uint32_t a = 0, b = 0;
        bool fa = false, fb = false;
        const double up = change(y, -1, fa, a), down = change(y, 1, fb, b);
        if (fa && fb && b == a + 1) g = b, gapPx = up + down;
        else if (fa && !fb && a + 1 == count) g = count;
    }
    if (g < 1) return 0;
    // Alone in its workspace: a new one right before or after changes nothing.
    // Except out of a fixed one (roles/fixed_workspaces.cpp): the gap before
    // the fixed ones takes it back into the dynamic ones.
    if (!drag_.fromOutput && tiles_.count(drag_.ws) && tiles_.at(drag_.ws).count() == 1 && (g == drag_.ws || g == drag_.ws + 1) && !floatsOn(drag_.ws) && !(fixedOf(drag_.ws) && g == firstFixed())) return 0;
    return g;
}

// The tiles of `t` (none: empty) in the room `s` with the carried window dropped at (lx, ly):
// traded with the one under it, beside one, in its column, along an edge (Lanes::dropAt). None:
// no drop there.
std::vector<Lanes> Interface::dragPlace(const TileTree *t, const tiling::Space &s, double lx, double ly) const {
    if (s.area.w <= 0) return {};
    // The margin round the tiles is theirs (the screen's very edge).
    const double r = s.area.x + s.area.w, b = s.area.y + s.area.h;
    if (lx < s.area.x - kEdgeSlack || ly < s.area.y - kEdgeSlack || lx > r + kEdgeSlack || ly > b + kEdgeSlack) return {};
    lx = std::clamp(lx, double(s.area.x), r - 1), ly = std::clamp(ly, double(s.area.y), b - 1);
    return (t ? t->lanes() : Lanes{}).dropAt(drag_.win, s, lx, ly).to;
}

// The outlines there: the tiles as the drop leaves them (drag_.place: exactly what it commits). In
// its own workspace those that change, and the carried window's always (no drop: back to its own
// tile); elsewhere all of them.
TileRects Interface::dragPreview(const TileTree *t, const tiling::Space &s, bool own) const {
    const TileRects before = t && s.area.w > 0 ? t->lanes().layout(s) : TileRects{};
    const TileRects after = drag_.place.empty() ? before : drag_.place[0].layout(s);
    if (!own) return drag_.place.empty() ? TileRects{} : after;
    TileRects out;
    for (auto &[id, r] : after) {
        bool changed = id == drag_.win;
        for (auto &[bid, br] : before)
            if (bid == id) changed |= br.x != r.x || br.y != r.y || br.w != r.w || br.h != r.h;
        if (changed) out.emplace_back(id, r);
    }
    return out;
}

// What a drop here would do, and its outlines.
void Interface::dragTarget() {
    Drag::Target target = Drag::None;
    std::vector<Lanes> place;
    // Where the pointer is in workspace terms (zoomed out: whichever is
    // under it; at 1:1, the one on screen).
    uint32_t ws = drag_.zoomed ? drag_.ws : drag_.view;
    double lx = pointerX_, ly = pointerY_;
    const bool onSpace = !drag_.zoomed || host.spaceAt(pointerX_, pointerY_, ws, lx, ly);
    const bool floats = onSpace && floatsOn(ws);
    const ms_rect wasDrop = std::exchange(freeDrop_, floats ? freeDropAt(drag_.win, lx, ly) : ms_rect{});
    double gapPx = 0;
    const uint32_t gap = dragGapAt(gapPx);
    // An extra monitor (roles/extra_outputs.cpp): the pointer on it, or
    // zoomed out over its preview or symbol (where on it: where on the monitor).
    uint32_t outId = 0;
    double olx = 0, oly = 0;
    if (const OutputInfo *po = pointerOutput()) {
        outId = po->id;
        olx = pointerX_ - po->rect.x, oly = pointerY_ - po->rect.y;
    } else if (drag_.zoomed) {
        outId = outStandInAt(pointerX_, pointerY_, &olx, &oly);
    }
    if (const OutputInfo *o = outId ? world.extraOutput(outId) : nullptr) {
        if (outId == drag_.fromOutput) {
            // Its own monitor: rearranged; no drop there, back to its own tile.
            place = dragPlace(&outTiles_[outId], outSpace(*o), olx, oly);
            target = Drag::Output;
        } else {
            // Anywhere on it (its edges are the tiles' too); not onto a full one.
            const tiling::Space s = outSpace(*o);
            const ms_rect a = s.area;
            auto t = outTiles_.find(outId);
            place = dragPlace(t != outTiles_.end() ? &t->second : nullptr, s, std::clamp(olx, double(a.x), double(a.x + a.w)),
                              std::clamp(oly, double(a.y), double(a.y + a.h)));
            if (!place.empty()) target = Drag::Output;
        }
    } else if (minimizeDrop_.w > 0 && inside(minimizeDrop_, pointerX_, pointerY_)) {
        target = Drag::Minimize;
    } else if (drag_.convert) {
        target = Drag::Convert;
    } else if (gap && gap <= firstFixed()) {  // no new workspace among the fixed ones (roles/fixed_workspaces.cpp)
        target = Drag::Gap;
        ws = gap;
    } else if (onSpace && ws == drag_.ws && !drag_.fromOutput) {
        if (floats) place = {Lanes{}};
        else if (auto t = tiles_.find(ws); t != tiles_.end()) place = dragPlace(&t->second, mainSpace(), lx, ly);
        if (!place.empty()) target = Drag::Arrange;
    } else if (drag_.zoomed && drag_.fromOutput && onSpace && ws == 0) {
        // Off a monitor onto the desktop (all there is with the strip empty): a new first workspace.
        target = Drag::Gap;
        ws = 1;
        gapPx = 2 * kWsGapPx;
    } else if (!drag_.zoomed && ws == 0) {
        target = Drag::Desktop;
    } else if (onSpace && ws != 0) {
        // Not into a full workspace, nor a maximized window's.
        auto t = tiles_.find(ws);
        if (floats) place = {Lanes{}};
        else if (!isSolo(ws) && !agentBars(drag_.win, ws) && (t == tiles_.end() || !holdsMaximized(t->second))) place = dragPlace(t != tiles_.end() ? &t->second : nullptr, mainSpace(), lx, ly);
        if (!place.empty()) target = Drag::Workspace;
    }
    if (target != Drag::Workspace && target != Drag::Gap) ws = drag_.ws;
    const uint32_t toOutput = target == Drag::Output ? outId : 0;
    // Where windows float it is one again, but at the strip's end and on the bar, where more may come of it.
    const StripAxis ends = axis();
    const double along = ends.along(pointerX_, pointerY_);
    const bool unfolds = drag_.carry && floats && (target == Drag::Arrange || target == Drag::Workspace) &&
                         (drag_.zoomed || (along > kFoldPx && along < ends.length(world.output.rect) - kFoldPx && !barAt(pointerX_, pointerY_)));
    carryAim(unfolds, unfolds ? static_cast<float>(freeDrop_.w * (drag_.zoomed ? kViewZoom : 1.f) / std::max(1.f, drag_.pickW)) : 1.f);
    if (target == drag_.target && ws == drag_.targetWs && toOutput == drag_.targetOutput && place == drag_.place && wasDrop.x == freeDrop_.x && wasDrop.y == freeDrop_.y) return;
    drag_.target = target;
    drag_.place = std::move(place);
    drag_.targetWs = ws;
    drag_.targetOutput = toOutput;
    const bool wasOver = outHover_ != 0;
    outHover_ = toOutput;  // its symbol and preview lit, the preview's tiles as the drop would leave them
    if (wasOver || toOutput) outSymbolsSync();
    if (host.canStripSlot()) {
        dragSlot(target == Drag::Gap ? ws : 0);
        if (target == Drag::Gap) drag_.gap = ws;
    } else {
        if (drag_.gapHandle) host.nodeDestroy(drag_.gapHandle);
        drag_.gapHandle = 0;
        if (target == Drag::Gap) {
            // The handle, across the middle of the gap: in the space of the
            // workspace after it (above its top edge), or past the last one's.
            drag_.gap = ws;
            const double z = kViewZoom;
            const StripAxis ax = axis();
            const int thick = static_cast<int>(std::lround(kHandlePx / z));
            const int mid = static_cast<int>(std::lround(gapPx / z / 2));
            const bool last = ws >= world.workspaces.count;
            const uint32_t space = last ? ws - 1 : ws;
            const int length = ax.length(world.output.rect), cross = ax.breadth(world.output.rect);
            const int at = last ? length + mid - thick / 2 : -mid - thick / 2;
            const ms_rect h = ax.rect(at, cross / 5, thick, cross * 3 / 5);
            const ui::Rgba gtint = themePalette().primary;
            drag_.gapHandle = host.nodeCreate(MS_NODE_RECT);
            host.nodeSet(drag_.gapHandle, Node().rect(h.x, h.y, h.w, h.h).radius(thick / 2.f).z(heights_.window + kOutlineLift)
                                              .color(gtint.r, gtint.g, gtint.b, 0.9f).shadow(false).space(space).instant());
        }
    }
    // The tree as the drop would leave it (nothing for the tray, the
    // desktop or a gap: the slot's symbolic says that). An extra monitor's
    // in its own px; carried off one, its own tile there.
    if (target == Drag::Output) dragOutlines(MS_SPACE_OUTPUT(toOutput), outPreview(toOutput));
    else if (drag_.fromOutput && target == Drag::None) dragOutlines(MS_SPACE_OUTPUT(drag_.fromOutput), outPreview(drag_.fromOutput));
    else {
        const uint32_t on = target == Drag::Workspace ? ws : drag_.ws;
        auto t = tiles_.find(on);
        const bool drops = target == Drag::Arrange || target == Drag::Workspace;
        if (target == Drag::Convert) dragOutlines(drag_.ws, layoutPreview(drag_.ws, drag_.win));
        else if (floatsOn(on)) dragOutlines(on, drops && !drag_.carry ? TileRects{{drag_.win, freeDrop_}} : TileRects{});
        else dragOutlines(on, dragPreview(t != tiles_.end() ? &t->second : nullptr, mainSpace(), target != Drag::Workspace));
    }
}

// The space the carried window came from: its extra monitor's, else its workspace.
uint32_t Interface::dragHome() const { return drag_.fromOutput ? MS_SPACE_OUTPUT(drag_.fromOutput) : drag_.ws; }

// Its box `r` (in dragHome()'s px) on screen, main px.
ms_rect Interface::dragHomeScreen(const ms_rect &r) const {
    if (drag_.fromPreview) {
        const ms_frect p = outPreviewRect(drag_.fromOutput, r);
        if (p.w > 0) return {px(p.x), px(p.y), std::max(1, px(p.w)), std::max(1, px(p.h))};
    }
    if (drag_.fromOutput) {
        const OutputInfo *o = world.extraOutput(drag_.fromOutput);
        return o ? ms_rect{o->rect.x + r.x, o->rect.y + r.y, r.w, r.h} : r;
    }
    return onScreen(drag_.ws, r);
}

bool Interface::dragKey(uint32_t sym) {
    if (sym != kEscape) return false;
    if (freeGrab_.win) {  // moved or resized by hand (roles/floating.cpp): as it was
        freeGrab_.escaped = true;
        host.pointerGrabEnd();
        return true;
    }
    if (drag_.phase == Drag::Idle || drag_.phase == Drag::Landing) return false;
    drag_.escaped = true;
    host.pointerGrabEnd();
    return true;
}

// All buttons up (or the grab taken away / Escape): the drop.
void Interface::onGrabEnd(bool cancelled) {
    if (splitGrabEnd()) return;        // a divider dragged
    if (skiaWidgetsGrabEnd()) return;  // the widgets popout drag
    if (desktopGrabEnd()) return;      // an icon or the shelf card being moved
    if (pipGrabEnd()) return;
    if (freeGrabEnd(cancelled || freeGrab_.escaped)) return;
    if (std::exchange(again_, {}).win && drag_.phase == Drag::Landing) return;  // likewise: it lands on
    if (drag_.phase == Drag::Armed) {  // a click, not a drag
        drag_ = Drag{};
        return;
    }
    if (drag_.phase != Drag::Dragging) return;
    if (cancelled || drag_.escaped) drag_.target = Drag::None;
    if (drag_.target != Drag::Gap) dragSlot(0);
    auto it = world.windows.find(drag_.win);
    if (it == world.windows.end()) {
        dragFinish();
        return;
    }
    for (ms_handle *t : {&drag_.dwellTimer, &drag_.iconTimer, &drag_.edgeTimer, &drag_.barTimer})
        if (*t) {
            host.timerCancel(*t);
            *t = 0;
        }
    // A glide (or a touchpad scroll) still to settle: settled now, before
    // the drop moves the view (it would pull the camera back later).
    if (scrollSnapTimer_) {
        host.timerCancel(scrollSnapTimer_);
        scrollTimer(scrollSnapTimer_);
    }
    outHover_ = 0;
    // Minimized off an extra monitor: its restore is the strip's.
    if (drag_.fromOutput && (drag_.target == Drag::Minimize || drag_.target == Drag::Desktop)) releaseFromOutput(drag_.win, 0);
    if (drag_.target == Drag::Minimize) {
        // Dropped into the tray's open slot: minimized there and then,
        // without the minimize flight (the card is already on the slot).
        dragMinimizeNow();
        return;
    }
    if (drag_.target == Drag::Desktop && drag_.card) {
        // Dropped on the desktop (the home icon's): minimized, the card
        // flying into the tray's slot as the minimize box would, then
        // minimized in place there. The view stays on the desktop.
        clearWsOutlines();
        const MinTile t = predictTile(it->second);
        const ms_rect &to = t.rect;
        const int ip = std::min(t.iconPx, std::min(to.w, to.h));
        host.nodeSet(drag_.card, Node().rect(to.x, to.y, to.w, to.h).radius(static_cast<float>(t.radius)).curve(MS_CURVE_MINIMIZE, true));
        host.nodeSet(drag_.icon, Node().rect(to.x + (to.w - ip) / 2, to.y + (to.h - ip) / 2, ip, ip).curve(MS_CURVE_MINIMIZE, true));
        drag_.phase = Drag::Landing;
        drag_.toTray = true;
        dockDragging();
        if (drag_.landTimer) host.timerCancel(drag_.landTimer);
        drag_.landTimer = host.timerStart(kLandMs, false);
        return;
    }
    if (drag_.target == Drag::Desktop) {
        // Still closing in on the card (no card yet): minimized at once.
        dragMinimizeNow();
        return;
    }
    ms_rect to = windowBox(it->second);
    // What was there when the outlines were worked out may have changed since (a window opened): no
    // room now, back to its own tile.
    if (drag_.target == Drag::Workspace && !tileTree(drag_.targetWs).takes(drag_.win, drag_.place[0]) && !roomOn(drag_.targetWs, drag_.win))
        drag_.target = Drag::None;
    if ((drag_.target == Drag::Arrange && floatsOn(drag_.ws)) || (drag_.target == Drag::Workspace && floatsOn(drag_.targetWs))) freeRects_[drag_.win] = freeDrop_;
    if (drag_.target == Drag::Convert) {
        // Its workspace the other way, it with them.
        const uint64_t uid = workspaceUid(drag_.ws);
        const bool on = !floatsOn(drag_.ws);
        clearWsOutlines();
        freeNumberNote(fixedOf(drag_.ws), on);
        layoutSet(drag_.ws, on, drag_.win);
        drag_.ws = drag_.view = indexOfUid(uid);
        to = windowBox(world.windows[drag_.win]);
        dragZoomIn(drag_.ws);
    } else
    if (drag_.target == Drag::Arrange) {
        tileTree(drag_.ws).take(drag_.win, drag_.place[0]);
        layoutWorkspace(drag_.ws);
        to = windowBox(world.windows[drag_.win]);
        dragZoomIn(drag_.ws);
    } else if (drag_.target == Drag::Gap) {
        // Alone on a new workspace in the gap; the camera follows it there.
        const uint32_t g = drag_.gap;
        clearWsOutlines();
        // The symbolic goes as the window takes its place (the core lands
        // the new workspace in the open slot).
        for (ms_handle *n : {&drag_.slotFrame, &drag_.slotFill, &drag_.slotShutFrame, &drag_.slotShutFill})
            if (*n) {
                host.nodeDestroy(*n);
                *n = 0;
            }
        if (drag_.fromOutput) releaseFromOutput(drag_.win, 0);  // off its monitor first
        insertWorkspaceWithWindow(g, drag_.win);
        to = windowBox(world.windows[drag_.win]);
        drag_.ws = g;
        dragZoomIn(g);
    } else if (drag_.target == Drag::Output) {
        // Onto an extra monitor (roles/extra_outputs.cpp), into the tile
        // under the pointer; or, on its own, rearranged.
        const uint32_t o = drag_.targetOutput;
        if (o == drag_.fromOutput) {
            if (!drag_.place.empty()) outTree(o).take(drag_.win, drag_.place[0]);
            layoutOutput(o);
        } else {
            moveToOutput(drag_.win, o, &drag_.place[0]);
        }
        to = windowBox(world.windows[drag_.win]);
        dragZoomIn(drag_.ws);
        clearWsOutlines();
        outFlash(o);
    } else if (drag_.target == Drag::Workspace) {
        // Out of its workspace into the other; the camera follows it there.
        if (drag_.fromOutput) releaseFromOutput(drag_.win, drag_.targetWs);  // off its monitor, onto that workspace
        tiles_[drag_.ws].remove(drag_.win);
        layoutWorkspace(drag_.ws);
        if (auto &t = tileTree(drag_.targetWs); !t.take(drag_.win, drag_.place[0])) t.addWindow(drag_.win);
        host.moveToWorkspace(drag_.win, drag_.targetWs);
        layoutWorkspace(drag_.targetWs, drag_.win);
        to = windowBox(world.windows[drag_.win]);
        drag_.ws = drag_.targetWs;
        dragZoomIn(drag_.targetWs);
        clearWsOutlines();
    } else {
        dragZoomIn(drag_.ws);
    }
    drag_.phase = Drag::Landing;
    dockDragging();
    if (drag_.landTimer) host.timerCancel(drag_.landTimer);
    drag_.landTimer = 0;
    // Workspaces that came on screen on the way gave the focus to a window of theirs.
    if (freeMode() && !outputOf(drag_.win)) host.activate(drag_.win);
    // The outlines have said what the drop does: gone, the window takes the tile.
    clearWsOutlines();
    outSymbolsSync();  // into its tile on its monitor's preview too
    const Window &w = it->second;
    const float radius = windowRadius();
    if (drag_.picture) {
        host.nodeDestroy(drag_.picture);
        drag_.picture = 0;
    }
    // Where it lands: its extra monitor's px (roles/extra_outputs.cpp), at
    // 1:1; else its workspace's, zoomed with the camera.
    const uint32_t landOut = outputOf(drag_.win);
    const uint32_t land = landOut ? MS_SPACE_OUTPUT(landOut) : drag_.ws;
    if (!host.canReveal()) {
        // A core without item_reveal: the card flies to the tile, the window
        // shown there when it lands.
        const ms_rect c = cardIn(land, {0, 0, 0, 0});
        host.nodeSet(drag_.card, Node().rect(c.x, c.y, c.w, c.h).space(land).instant());
        host.nodeSet(drag_.card, Node().rect(to.x, to.y, to.w, to.h).radius(radius).curve(MS_CURVE_HERO, true));
        drag_.landTimer = host.timerStart(kLandMs, false);
        return;
    }
    // The card, in the window's workspace from here (the view may move under it): its body
    // (the canvas becomes just the icon) and the icon on it.
    // Dropped before it was the card: it goes on from what it is, the box and the picture where they are.
    ms_frect box{}, pic{};
    float had = 0.f;
#ifdef MYSHELL_HAVE_SKIA
    if (drag_.carry && carry_ && drag_.pickT < 0.98f && carry_->heroNow(drag_.icon, box, pic)) had = 1.f - drag_.pickT;
#endif
    const float z = landOut ? 1.f : cameraZoom_ > 0.01f ? cameraZoom_ : 1.f;
    ms_rect card = cardIn(land, {0, 0, 0, 0});
    if (had > 0.f) {
        // Node px to the landing's: about the pointer, which is the card's middle.
        const float mx = card.x + card.w / 2.f, my = card.y + card.h / 2.f, k = carryZoom();
        auto there = [&](const ms_frect &r) {
            return ms_rect{px(mx + (r.x - drag_.pickG.first * k) / z), px(my + (r.y - drag_.pickG.second * k) / z), std::max(1, px(r.w / z)), std::max(1, px(r.h / z))};
        };
        card = there(box);
        drag_.hero.pic = there(pic);
    }
    const ms_rect picAt = drag_.hero.pic;
    uint32_t material;
    float fill[4];
    motionBody(w, material, fill, true);
    if (!drag_.card) drag_.card = host.nodeCreate(MS_NODE_RECT);
    host.nodeSet(drag_.card, Node().rect(card.x, card.y, card.w, card.h).radius(radius / z).z(carriedZ()).color(fill[0], fill[1], fill[2], fill[3])
                                 .material(material).rim(true).shadow(true).opacity(1.f).space(land).catchPointer(false).instant());
    host.glassFrom(drag_.card, drag_.icon);
    carryToIcon();
    drag_.picking = false;
    if (!landOut) growthCard(drag_.win, drag_.card, card, radius / z, fill);
    CardHero &h = drag_.hero;
    h = CardHero{};
    h.ws = land;
    h.from = card;
    h.to = to;
    h.icon = drag_.icon;
    h.had = had;
    if (had > 0.f) h.pic = picAt;
    h.iconPx = std::min(card.w, card.h) * static_cast<float>(kCardIconPx) / kCardPx;
    const int ip = px(h.iconPx);
    host.nodeSet(drag_.icon, Node().rect(card.x + (card.w - ip) / 2, card.y + (card.h - ip) / 2, ip, ip).opacity(1.f).z(carriedZ() + 0.01f)
                                 .space(land).instant());
    if (!landOut) host.glassView(drag_.icon, MS_GLASS_UNSEEN);
    // Flying to the tile (TileDrag's landing): the hero starts the moment the card is inside it
    // (a tile smaller than the card: its centre inside), worked out from the flight's spring.
    const float dx = std::abs(card.x + card.w / 2.f - (to.x + to.w / 2.f)), dy = std::abs(card.y + card.h / 2.f - (to.y + to.h / 2.f));
    const float ax = to.w >= card.w ? (to.w - card.w) / 2.f : to.w / 2.f, ay = to.h >= card.h ? (to.h - card.h) / 2.f : to.h / 2.f;
    double left = 1.0;  // how much of the way may still be left when it's inside
    if (dx > ax) left = std::min(left, double(ax) / dx);
    if (dy > ay) left = std::min(left, double(ay) / dy);
    if (left >= 1.0 || had > 0.f) {
        dragExpand();
        return;
    }
    const int tx = to.x + (to.w - card.w) / 2, ty = to.y + (to.h - card.h) / 2;
    host.nodeSet(drag_.card, Node().rect(tx, ty, card.w, card.h).curve(MS_CURVE_OVERVIEW, true));
    host.nodeSet(drag_.icon, Node().rect(tx + (card.w - ip) / 2, ty + (card.h - ip) / 2, ip, ip).curve(MS_CURVE_OVERVIEW, true));
    h.start = nowMs();
    drag_.flyTimer = host.timerStart(std::max<uint32_t>(1, static_cast<uint32_t>(springTimeTo(MS_CURVE_OVERVIEW, 1.0 - left))), false);
}

// The card inside its tile: it grows into the window (CardHero), from where the flight has it.
void Interface::dragExpand() {
    if (drag_.flyTimer) host.timerCancel(drag_.flyTimer);
    drag_.flyTimer = 0;
    auto it = world.windows.find(drag_.win);
    if (it == world.windows.end()) {
        dragFinish();
        return;
    }
    CardHero &h = drag_.hero;
    if (h.start > 0) {
        const float s = static_cast<float>(springAt(MS_CURVE_OVERVIEW, nowMs() - h.start));
        const float tx = h.to.x + (h.to.w - h.from.w) / 2.f, ty = h.to.y + (h.to.h - h.from.h) / 2.f;
        h.from.x = px(h.from.x + (tx - h.from.x) * s);
        h.from.y = px(h.from.y + (ty - h.from.y) * s);
    }
    const float z = MS_SPACE_IS_OUTPUT(h.ws) ? 1.f : cameraZoom_ > 0.01f ? cameraZoom_ : 1.f;
    // The window's picture as it sets out: zoomed about its tile's middle, or where a drop midway had it
    // (at the size it has now).
    const float k = h.pic.w > 0 ? std::clamp(float(h.pic.w) * z / std::max(1.f, float(drag_.pickW) * carryZoom()), 0.5f, 1.f) : 0.92f;
    const float mx = h.pic.w > 0 ? h.pic.x + h.pic.w / 2.f : h.to.x + h.to.w / 2.f, my = h.pic.w > 0 ? h.pic.y + h.pic.h / 2.f : h.to.y + h.to.h / 2.f;
    // (With a titlebar of ours the picture is the two; the window's own part of it lies under the bar.)
    const ms_rect whole = decorated(it->second) ? decorationOuter(h.to) : h.to;
    const int over = h.to.y - whole.y;
    const ms_rect pic{px(mx - h.to.w * k / 2), px(my - whole.h * k / 2 + over * k), std::max(1, px(h.to.w * k)), std::max(1, px(h.to.h * k))};
    // (Before the window shows: it asks for its picture, and what was said before a question may be drawn alone.)
    if (!MS_SPACE_IS_OUTPUT(h.ws)) {
        growthStart(it->second, h.ws, h.from, windowRadius() / z, pic, h.to, false, MS_CURVE_HERO);
        if (h.icon) host.glassView(h.icon, MS_GLASS_UNSEEN);
    }
    host.glassFrom(it->second.surface, drag_.card);
    heroFromCard(it->second, h.to, h.from, windowRadius() / z, &pic);
    // Down to its resting height as it grows: its glass turns from the popouts' blur into a tile's on the way.
    host.item(it->second.surface, Item().z(restZ(it->second)).curve(MS_CURVE_HERO, true));
    // Its input back now: it is the window again as it grows, not a picture of one (waiting for
    // the reveal's settle left it deaf for a second after the drop).
    host.item(it->second.surface, Item().reset(MS_ITEM_INPUT));
    if (drag_.card) host.nodeDestroy(drag_.card);
    drag_.card = 0;
    if (host.canNodeAttach()) {
        // The card's body over it, on the same springs, going as the window's content comes (landLook).
        uint32_t material;
        float fill[4];
        motionBody(it->second, material, fill, true);
        const float q = float(std::max(1, pic.w)) / float(std::max(1, h.to.w));
        drag_.card = host.nodeCreate(MS_NODE_RECT);
        host.nodeAttach(drag_.card, it->second.surface);
        host.nodeSet(drag_.card, Node().rectF((h.from.x - pic.x) / q, (h.from.y - pic.y) / q, h.from.w / q, h.from.h / q).radius(windowRadius())
                                     .color(fill[0], fill[1], fill[2], fill[3]).material(MS_MATERIAL_NONE).shadow(false).rim(false).z(0.002f)
                                     .catchPointer(false).instant());
        host.nodeSet(drag_.card, Node().rectF(0, float(-over), float(whole.w), float(whole.h)).curve(MS_CURVE_HERO, true));
        if (!MS_SPACE_IS_OUTPUT(h.ws)) host.glassView(drag_.card, MS_GLASS_UNSEEN);
    }
    h.heroing = true;
    h.start = nowMs();
    landLook();
    if (h.icon) heroIconTick(h);
    h.tick = host.timerStart(kGlideTickMs / 2, true);
    // Landed when the hero spring is visually there (HeroMotion::settled), not on the reveal's
    // quarter-pixel settle, which comes ~0.3 s later.
    drag_.landTimer = host.timerStart(static_cast<uint32_t>(springTimeTo(MS_CURVE_HERO, 0.995)), false);
}

// The landing window's look now: its content coming, the card's body over it going (CarryIcon's, the other way).
void Interface::landLook() {
    auto it = world.windows.find(drag_.win);
    if (it == world.windows.end()) return;
    const CardHero &h = drag_.hero;
    const float hero = h.had + (1.f - h.had) * static_cast<float>(springAt(MS_CURVE_HERO, nowMs() - h.start));
    float opacity = 1.f, content = 1.f, body = 0.f;
    windowGlass(it->second, &opacity);
#ifdef MYSHELL_HAVE_SKIA
    if (drag_.card) content = ui::CarryIcon::heroContent(hero), body = ui::CarryIcon::heroBody(hero);
#endif
    host.item(it->second.surface, Item().contentOpacity(opacity * content));
    if (drag_.card) host.nodeSet(drag_.card, Node().opacity(body).instant());
}

bool Interface::dragSettled(ms_handle item) {
    // An outline that has faded out.
    if (auto f = std::find(drag_.fadingOutlines.begin(), drag_.fadingOutlines.end(), item); item && f != drag_.fadingOutlines.end()) {
        host.nodeDestroy(item);
        drag_.fadingOutlines.erase(f);
        return true;
    }
    if (drag_.phase != Drag::Dragging && drag_.phase != Drag::Landing) return false;
    auto it = world.windows.find(drag_.win);
    const bool window = it != world.windows.end() && item == it->second.surface;
    if (drag_.phase == Drag::Dragging) {
        if (!drag_.picking || !window) return false;
        dragHandOver();
        return true;
    }
    // Landing: the window grown out of the card (the card itself, on a core without item_reveal).
    if (window && drag_.hero.heroing) {
        dragFinish();
        return true;
    }
    if (!host.canReveal() && drag_.card && item == drag_.card) {
        dragFinish();
        return true;
    }
    return window || (drag_.card && item == drag_.card);
}

bool Interface::dragTimer(ms_handle t) {
    if (t && t == drag_.dwellTimer) {
        dragEdge();
        return true;
    }
    if (t && t == drag_.barTimer) {
        drag_.barTimer = 0;
        drag_.convert = drag_.phase == Drag::Dragging && !drag_.zoomed;
        if (drag_.convert) dragTarget();
        return true;
    }
    if (t && t == drag_.edgeTimer) {
        dragEdgeGlide();
        return true;
    }
    if (t && t == drag_.iconTimer) {
        // Held over a bar icon: its workspace (the desktop's) on screen.
        drag_.iconTimer = 0;
        if (drag_.phase == Drag::Dragging && !drag_.zoomed && drag_.iconHover >= 0) {
            drag_.view = static_cast<uint32_t>(drag_.iconHover);
            host.camera(static_cast<float>(drag_.view), 1.f);
            host.activateWorkspace(drag_.view);
            dragTarget();
        }
        return true;
    }
    if (t && t == drag_.pickTimer) {
        carryTick();
        return true;
    }
    if (t && t == drag_.flyTimer) {
        drag_.flyTimer = 0;
        dragExpand();
        return true;
    }
    if (t && t == drag_.hero.tick) {
        landLook();
        if (drag_.hero.icon && !heroIconTick(drag_.hero)) {
            drag_.hero.icon = 0;  // (drag_.icon's: gone with it)
            host.nodeSet(drag_.icon, Node().opacity(0.f).instant());
        }
        return true;
    }
    if (t != drag_.landTimer || !t) return false;
    drag_.landTimer = 0;
    if (drag_.phase == Drag::Dragging) {
        if (drag_.picking) dragHandOver();
    } else {
        dragFinish();
    }
    return true;
}

// Minimized where the drag left it (the tray's slot, or the card flown
// there from the desktop): no minimize flight; the drag's nodes gone. The
// view stays where it is unless zoomed out.
void Interface::dragMinimizeNow() {
    const uint64_t win = drag_.win;
    growthStop(win);
    if (drag_.zoomed) dragZoomIn(drag_.ws);
    clearWsOutlines();
    if (drag_.slot) host.stripSlot(drag_.slot, 0.f);
    dragIconDestroy(drag_.icon);
    for (ms_handle n : {drag_.card, drag_.picture, drag_.slotFrame, drag_.slotFill, drag_.slotShutFrame, drag_.slotShutFill})
        if (n) host.nodeDestroy(n);
    for (ms_handle t : {drag_.landTimer, drag_.dwellTimer, drag_.iconTimer, drag_.edgeTimer, drag_.barTimer, drag_.pickTimer, drag_.flyTimer, drag_.hero.tick})
        if (t) host.timerCancel(t);
    drag_ = Drag{};
    dockDragging();
    auto it = world.windows.find(win);
    if (it == world.windows.end()) return;
    host.itemReveal(it->second.surface, nullptr);
    decorationDrop(win);
    const ms_rect r = windowBox(it->second);  // unzoomed (still closing in)
    host.item(it->second.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).opacity(0.f).passthrough(true).instant());
    minimizeInPlace_.insert(win);
    host.setMinimized(win, true);
}

// The window back in its tile, as it is at rest; the drag's nodes gone.
void Interface::dragFinish() {
    const auto again = std::exchange(again_, {});
    if (outHover_) {
        outHover_ = 0;  // no symbol lit (roles/extra_outputs.cpp)
        outSymbolsSync();
    }
    if (drag_.toTray) {
        dragMinimizeNow();
        return;
    }
    if (drag_.landTimer) host.timerCancel(drag_.landTimer);
    if (drag_.dwellTimer) host.timerCancel(drag_.dwellTimer);
    if (drag_.edgeTimer) host.timerCancel(drag_.edgeTimer);
    if (drag_.iconTimer) host.timerCancel(drag_.iconTimer);
    if (drag_.barTimer) host.timerCancel(drag_.barTimer);
    if (drag_.pickTimer) host.timerCancel(drag_.pickTimer);
    if (drag_.flyTimer) host.timerCancel(drag_.flyTimer);
    if (drag_.hero.tick) host.timerCancel(drag_.hero.tick);
    dragZoomIn(drag_.ws);
    clearWsOutlines();
    if (drag_.slot) host.stripSlot(drag_.slot, 0.f);
    dragIconDestroy(drag_.icon);
    for (ms_handle n : {drag_.card, drag_.picture, drag_.slotFrame, drag_.slotFill, drag_.slotShutFrame, drag_.slotShutFill})
        if (n) host.nodeDestroy(n);
    const uint64_t win = drag_.win;
    drag_ = Drag{};
    skiaBarSync();
    dockDragging();
    if (limitsDue_) enforceLimits();  // a window's own smallest size changed meanwhile
    scheduleCleanup();  // held off while the drag was on (a workspace it emptied)
    auto it = world.windows.find(win);
    if (it == world.windows.end()) return;
    host.itemReveal(it->second.surface, nullptr);
    // Its tile as the layout has it now (skipped while the drag drew it).
    const ms_rect r = windowBox(it->second);
    host.item(it->second.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
    applyWindowLook(it->second);
    decorationLand(it->second);
    if (again.win && onMoveRequest(again.win)) drag_.press = again.press;  // held already
}

}  // namespace stillwater::iface
