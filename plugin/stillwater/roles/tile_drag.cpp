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
//  - Outlines show what a drop would do, as the original's phantoms: the
//    tree the drop would leave, worked out on a copy (so the outlines are
//    the layout the drop commits). In its own workspace (the original's
//    resolveOwnTarget): over a tile of the same size the two trade tiles;
//    with three windows, a quarter over the half-sized one takes the part
//    of that half under the pointer (its partner grows into the half it
//    leaves); anything else, back to its own tile. Over another workspace,
//    the half and quarter under the pointer (the original's overviewSlotAt);
//    a full one takes nothing. Over the dock tray's open slot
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
#include "ui/bar_theme.hpp"
#include "ui/carry_icon.hpp"
#include "ui/kit/palette.hpp"
#include "ui/skia_gpu.hpp"
#endif
#include "util/icons.hpp"

#include <algorithm>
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
constexpr double kEdgePx = 3.0;   // the band at the top/bottom edge
constexpr uint32_t kDwellMs = 450; // held there this long: zoom out / step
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

bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
}  // namespace

bool Interface::onMoveRequest(uint64_t id) {
    if (pipMoveRequest(id)) return true;
    auto it = world.windows.find(id);
    if (it == world.windows.end() || drag_.phase != Drag::Idle) return false;
    const Window &w = it->second;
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
    auto openPast = [&](double a) {
        double x = 0, y = 0;
        ax.point(a, ax.across(pointerX_, pointerY_), x, y);
        return !offMainAt(x, y);
    };
    const bool lowOpen = openPast(-2.0), highOpen = openPast(length + 2.0);
    // At 1:1, held at the very edge: zoom out. Zoomed out, within the band:
    // the camera glides that way.
    const bool edge = !offMain && !drag_.zoomed && ((lowOpen && along <= kEdgePx) || (highOpen && along >= length - 1 - kEdgePx));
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
    if (edge && !drag_.dwellTimer) drag_.dwellTimer = host.timerStart(kDwellMs, false);
    else if (!edge && drag_.dwellTimer) {
        host.timerCancel(drag_.dwellTimer);
        drag_.dwellTimer = 0;
    }
    dragIcons();
    dragTarget();
}

// Over a window's icon in the bar (or the home icon): held there, the view
// switches to its workspace (the desktop's) for the drop. Not zoomed out
// (the strip is there for that), and not to a workspace that's full.
void Interface::dragIcons() {
    int hover = -1;
    if (!drag_.zoomed) {
        if (homeIcon_.w > 0 && inside(homeIcon_, pointerX_, pointerY_)) {
            hover = 0;
        } else {
            for (auto &[id, r] : winIcons_) {
                auto it = world.windows.find(id);
                if (it == world.windows.end() || !inside(r, pointerX_, pointerY_)) continue;
                const Window &w = it->second;
                if (!w.mapped() || w.minimized() || pips_.count(id) || w.workspace == 0) continue;
                hover = static_cast<int>(w.workspace);
                break;
            }
        }
        // Room for one more: its own workspace always has room for it.
        const uint32_t ws = hover > 0 ? static_cast<uint32_t>(hover) : 0;
        if (ws && ws != drag_.ws && tiles_.count(ws) && static_cast<int>(tiles_.at(ws).count()) >= settings_.maxWindowsPerWorkspace) hover = -1;
    }
    if (hover == drag_.iconHover) return;
    drag_.iconHover = hover;
    if (drag_.iconTimer) host.timerCancel(drag_.iconTimer);
    drag_.iconTimer = 0;
    if (hover >= 0 && static_cast<uint32_t>(hover) != drag_.view) drag_.iconTimer = host.timerStart(kIconDwellMs, false);
}

// Held at the edge at 1:1: zoom out (the glide takes over from there).
void Interface::dragEdge() {
    drag_.dwellTimer = 0;
    if (drag_.phase != Drag::Dragging || drag_.zoomed) return;
    dragEnterZoom();
    dragPointer();  // the band, at once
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
    Dwindle alone;
    alone.addWindow(drag_.win);
    ms_rect tile = t;
    for (auto &[id, r] : tileRects(alone))
        if (id == drag_.win) tile = r;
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

namespace {
double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
#ifdef MYSHELL_HAVE_SKIA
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
#endif
}  // namespace

// Picked up with Skia: one canvas the window's size on screen carries the whole thing (the
// window's capture, the card's body, the symbolic), so it all moves with the pointer as one.
// False: no Skia, no canvases (the caller takes the core's path).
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
    ms_handle snap = 0;
    sk_sp<SkImage> picture;
    if (host.canNodeTexture()) {
        snap = host.nodeCreate(MS_NODE_SNAPSHOT);
        if (snap && host.nodeSnapshot(snap, w.surface)) {
            host.nodeSet(snap, Node().screen().rect(0, 0, 0, 0).opacity(0.f).shadow(false).rim(false).catchPointer(false).instant());
        } else if (snap) {
            host.nodeDestroy(snap);
            snap = 0;
        }
    }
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
bool Interface::carryPickup(const Window &w, const ms_rect &sb) {
    uint32_t material;
    float fill[4];
    motionBody(w, material, fill, true);  // the theme's glass colour (myshell-glass) over the blur
#ifdef MYSHELL_HAVE_SKIA
    if (!host.canCanvas() || sb.w <= 0 || sb.h <= 0) return false;
    if (!gpu_) gpu_ = new ui::Gpu(host);
    if (!carry_) carry_ = new ui::CarryIcon(host, *gpu_, [](const std::string &key) { return iconPathFor(key); });
    // The card turns up under the pointer, the window closing in on it from where it lies.
    const float gx = std::clamp(static_cast<float>(pointerX_ - sb.x), 0.f, float(sb.w));
    const float gy = std::clamp(static_cast<float>(pointerY_ - sb.y), 0.f, float(sb.h));
    ms_handle snap = 0;
    sk_sp<SkImage> picture;
    if (host.canNodeTexture()) {
        snap = host.nodeCreate(MS_NODE_SNAPSHOT);
        if (snap && host.nodeSnapshot(snap, w.surface)) {
            host.nodeSet(snap, Node().screen().rect(0, 0, 0, 0).opacity(0.f).shadow(false).rim(false).catchPointer(false).instant());
        } else if (snap) {
            host.nodeDestroy(snap);
            snap = 0;
        }
    }
    if (!snap) {
        ms_capture cap{-1, 0, 0, 0, 0, 1.f};
        if (host.surfaceCapture(w.surface, cap)) picture = captureImage(cap);
    }
    const double scale = world.output.scale > 0 ? world.output.scale : 1.0;
    const ms_handle node = carry_->createHero(w.appId, snap, picture, sb.w, sb.h, scale, gx, gy, float(kCardPx), float(kCardPx), windowRadius(),
                                              float(kCardIconPx), windowRadius(), fill);
    float cx = 0, cy = 0;
    int nw = 0, nh = 0;
    if (!node || !carry_->heroOrigin(node, cx, cy, nw, nh)) {
        if (node) carry_->destroy(node);
        return false;
    }
    host.nodeSet(node, Node().screen().rectF(float(pointerX_ - cx), float(pointerY_ - cy), float(nw), float(nh)).z(carriedZ()).order(heights_.zFor(2.f) + 0.01f)
                           .opacity(1.f).catchPointer(false).instant());
    drag_.pickG = {cx, cy};
    drag_.icon = node;
    drag_.carry = true;
    drag_.pickFrom = {0, 0, nw, nh};
    drag_.pickT = 0.f;
    drag_.pickStart = nowMs();
    drag_.pickTimer = host.timerStart(kGlideTickMs, true);
    return true;
#else
    (void)w, (void)sb, (void)fill;
    return false;
#endif
}

// The canvas rides the pointer: the card's centre on it, the window's picture (while it shows)
// where it lay relative to the card, as the original's card tree carried both.
void Interface::carryPlace() {
    if (!drag_.carry || !drag_.icon) return;
    const ms_rect &f = drag_.pickFrom;
    host.nodeSet(drag_.icon, Node().rectF(float(pointerX_ - drag_.pickG.first), float(pointerY_ - drag_.pickG.second), float(f.w), float(f.h)).instant());
}

void Interface::carryTick() {
    // The hero spring (HeroMotion): settled within a hair of the card.
    const double s = springAt(MS_CURVE_HERO, nowMs() - drag_.pickStart);
    drag_.pickT = s >= 0.995 ? 1.f : static_cast<float>(s);
#ifdef MYSHELL_HAVE_SKIA
    if (carry_) carry_->setProgress(drag_.icon, drag_.pickT);
#endif
    carryPlace();
    if (drag_.pickT >= 1.f && drag_.pickTimer) {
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
void Interface::dragBegin() {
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
    // Its own tile outlined (a drop now puts it back there).
    if (drag_.fromOutput) dragOutlines(MS_SPACE_OUTPUT(drag_.fromOutput), outPreview(drag_.fromOutput, Drag::None, 0, {}));
    else dragOutlines(drag_.ws, dragPreview(Drag::None, drag_.ws, 0, {}));
    if (host.canReveal() && carryPickup(w, dragHomeScreen(r))) {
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
    if (const ms_handle p = host.nodeCreate(MS_NODE_SNAPSHOT); p && host.nodeSnapshot(p, w.surface)) {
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
        if (p) host.nodeDestroy(p);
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
        if (host.nodePictureF(drag_.picture, &pb, &pb, windowRadius(), MS_CURVE_INSTANT)) {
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
    if (!drag_.fromOutput && tiles_.count(drag_.ws) && tiles_.at(drag_.ws).count() == 1 && (g == drag_.ws || g == drag_.ws + 1) && !(fixedOf(drag_.ws) && g == firstFixed())) return 0;
    return g;
}

// The tiled window (not the carried one) whose tile in workspace ws (its
// space) holds the point; 0 if none.
uint64_t Interface::dragWindowAt(uint32_t ws, double lx, double ly) const {
    auto t = tiles_.find(ws);
    if (t == tiles_.end()) return 0;
    for (auto &[id, r] : tileRects(t->second))
        if (id != drag_.win && inside(r, lx, ly)) return id;
    return 0;
}

// In its own workspace (the original's resolveOwnTarget): over a tile of
// the same size, the two trade (Swap); with three, a quarter over the
// half-sized window takes the part of that half under the pointer (Split);
// anything else, None.
Drag::Target Interface::dragOwnTarget(uint32_t ws, double lx, double ly, uint64_t &other, DwindleSlot &slot) const {
    auto t = tiles_.find(ws);
    if (t == tiles_.end() || t->second.count() < 2) return Drag::None;
    const uint64_t over = dragWindowAt(ws, lx, ly);
    if (!over) return Drag::None;
    const Dwindle &d = t->second;
    const int mine = d.depthOf(drag_.win), theirs = d.depthOf(over);
    other = over;
    if (mine == theirs) return Drag::Swap;
    if (d.count() == 3 && mine == 2 && theirs == 1) {
        ms_rect box{};
        for (auto &[id, r] : tileRects(d))
            if (id == over) box = r;
        slot = DwindleSlot{};
        slot.firstHalf = d.halfOf(over) == 0;
        slot.split = true;
        slot.firstSub = landscape() ? ly < box.y + box.h / 2.0 : lx < box.x + box.w / 2.0;
        return Drag::Split;
    }
    other = 0;
    return Drag::None;
}

// Over another workspace (the original's overviewSlotAt): the primary half
// under the pointer, and the secondary piece of it when it has to split to
// make room, as the tree stands. False: no room there.
bool Interface::dragSlotAt(uint32_t ws, double lx, double ly, DwindleSlot &slot) const {
    const ms_rect b = tileArea();
    if (b.w <= 0 || !inside(b, lx, ly)) return false;
    const double fx = (lx - b.x) / b.w, fy = (ly - b.y) / b.h;
    const bool land = landscape();
    slot = DwindleSlot{};
    slot.firstHalf = (land ? fx : fy) < 0.5;
    slot.firstSub = (land ? fy : fx) < 0.5;
    DwindleShape shape;
    if (auto t = tiles_.find(ws); t != tiles_.end()) shape = t->second.shape(drag_.win);
    switch (shape.total) {
    case 0:
        slot.whole = true;
        return true;
    case 1:
        return true;  // a whole half
    case 2:
        slot.split = true;  // the half under it splits
        return true;
    case 3:
        if ((slot.firstHalf ? shape.first : shape.second) != 1) return false;  // that half is split already
        slot.split = true;
        return true;
    default:
        return false;
    }
}

// The tiles of the workspace a drop would change, as the drop would leave
// them (worked out on a copy: exactly what it commits). In its own
// workspace (None, Swap, Split): the tiles that move, and its own; on
// another (Workspace): all of them.
std::vector<std::pair<uint64_t, ms_rect>> Interface::dragPreview(Drag::Target target, uint32_t ws, uint64_t other, const DwindleSlot &slot) const {
    Dwindle t;
    if (auto it = tiles_.find(ws); it != tiles_.end()) t = it->second.clone();
    const auto before = tileRects(t);
    switch (target) {
    case Drag::None:
        break;
    case Drag::Swap:
        t.swap(drag_.win, other);
        break;
    case Drag::Split:
        t.remove(drag_.win);
        t.insertAt(drag_.win, slot);
        break;
    case Drag::Workspace:
        t.insertAt(drag_.win, slot);
        return tileRects(t);
    default:
        return {};
    }
    std::vector<std::pair<uint64_t, ms_rect>> out;
    for (auto &[id, r] : tileRects(t)) {
        bool moved = id == drag_.win;
        for (auto &[bid, br] : before)
            if (bid == id && (br.x != r.x || br.y != r.y || br.w != r.w || br.h != r.h)) moved = true;
        if (moved) out.emplace_back(id, r);
    }
    return out;
}

// What a drop here would do, and its outlines.
void Interface::dragTarget() {
    Drag::Target target = Drag::None;
    uint64_t other = 0;
    DwindleSlot place{};
    // Where the pointer is in workspace terms (zoomed out: whichever is
    // under it; at 1:1, the one on screen).
    uint32_t ws = drag_.zoomed ? drag_.ws : drag_.view;
    double lx = pointerX_, ly = pointerY_;
    const bool onSpace = !drag_.zoomed || host.spaceAt(pointerX_, pointerY_, ws, lx, ly);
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
            // Its own monitor: over a tile as deep as its own the two trade; anywhere else, back to its own.
            const uint64_t over = outWindowAt(outId, olx, oly);
            const Dwindle &d = outTiles_[outId];
            if (over && d.depthOf(over) == d.depthOf(drag_.win)) other = over;
            target = Drag::Output;
        } else if (outSlotAt(*o, olx, oly, place)) {
            target = Drag::Output;  // not onto a full one
        }
    } else if (minimizeDrop_.w > 0 && inside(minimizeDrop_, pointerX_, pointerY_)) {
        target = Drag::Minimize;
    } else if (gap && gap <= firstFixed()) {  // no new workspace among the fixed ones (roles/fixed_workspaces.cpp)
        target = Drag::Gap;
        ws = gap;
    } else if (onSpace && ws == drag_.ws && !drag_.fromOutput) {
        target = dragOwnTarget(ws, lx, ly, other, place);
    } else if (drag_.zoomed && drag_.fromOutput && onSpace && ws == 0) {
        // Off a monitor onto the desktop (all there is with the strip empty): a new first workspace.
        target = Drag::Gap;
        ws = 1;
        gapPx = 2 * kWsGapPx;
    } else if (!drag_.zoomed && ws == 0) {
        target = Drag::Desktop;
    } else if (onSpace && ws != 0) {
        // Not into a full workspace.
        const bool full = tiles_.count(ws) && static_cast<int>(tiles_.at(ws).count()) >= settings_.maxWindowsPerWorkspace;
        if (!full && dragSlotAt(ws, lx, ly, place)) target = Drag::Workspace;
    }
    if (target != Drag::Workspace && target != Drag::Gap) ws = drag_.ws;
    auto samePlace = [](const DwindleSlot &a, const DwindleSlot &b) {
        return a.firstHalf == b.firstHalf && a.split == b.split && a.firstSub == b.firstSub && a.alongPrimary == b.alongPrimary;
    };
    const uint32_t toOutput = target == Drag::Output ? outId : 0;
    if (target == drag_.target && other == drag_.other && ws == drag_.targetWs && toOutput == drag_.targetOutput && samePlace(place, drag_.place)) return;
    drag_.target = target;
    drag_.other = other;
    drag_.place = place;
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
    if (target == Drag::Output) dragOutlines(MS_SPACE_OUTPUT(toOutput), outPreview(toOutput, target, other, place));
    else if (drag_.fromOutput && target == Drag::None) dragOutlines(MS_SPACE_OUTPUT(drag_.fromOutput), outPreview(drag_.fromOutput, Drag::None, 0, {}));
    else dragOutlines(target == Drag::Workspace ? ws : drag_.ws, dragPreview(target, ws, other, place));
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
    if (drag_.phase == Drag::Idle || drag_.phase == Drag::Landing || sym != kEscape) return false;
    drag_.target = Drag::None;
    host.pointerGrabEnd();
    return true;
}

// All buttons up (or the grab taken away / Escape): the drop.
void Interface::onGrabEnd(bool cancelled) {
    if (splitGrabEnd()) return;        // a divider dragged
    if (skiaWidgetsGrabEnd()) return;  // the widgets popout drag
    if (desktopGrabEnd()) return;      // an icon or the shelf card being moved
    if (pipGrabEnd()) return;
    if (drag_.phase == Drag::Armed) {  // a click, not a drag
        drag_ = Drag{};
        return;
    }
    if (drag_.phase != Drag::Dragging) return;
    if (cancelled) drag_.target = Drag::None;
    if (drag_.target != Drag::Gap) dragSlot(0);
    auto it = world.windows.find(drag_.win);
    if (it == world.windows.end()) {
        dragFinish();
        return;
    }
    for (ms_handle *t : {&drag_.dwellTimer, &drag_.iconTimer, &drag_.edgeTimer})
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
    if (drag_.target == Drag::Swap || drag_.target == Drag::Split) {
        if (drag_.target == Drag::Swap) {
            tiles_[drag_.ws].swap(drag_.win, drag_.other);
        } else {
            tiles_[drag_.ws].remove(drag_.win);
            tiles_[drag_.ws].insertAt(drag_.win, drag_.place);
        }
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
        // under the pointer; or, on its own, traded with the one under it.
        const uint32_t o = drag_.targetOutput;
        if (o == drag_.fromOutput) {
            if (drag_.other) outTiles_[o].swap(drag_.win, drag_.other);
            layoutOutput(o);
        } else {
            moveToOutput(drag_.win, o, &drag_.place);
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
        tiles_[drag_.targetWs].insertAt(drag_.win, drag_.place);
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
    carryToIcon();
    drag_.picking = false;
    const float z = landOut ? 1.f : cameraZoom_ > 0.01f ? cameraZoom_ : 1.f;
    const ms_rect card = cardIn(land, {0, 0, 0, 0});
    uint32_t material;
    float fill[4];
    motionBody(w, material, fill, true);
    if (!drag_.card) drag_.card = host.nodeCreate(MS_NODE_RECT);
    host.nodeSet(drag_.card, Node().rect(card.x, card.y, card.w, card.h).radius(radius / z).z(carriedZ()).color(fill[0], fill[1], fill[2], fill[3])
                                 .material(material).rim(true).shadow(true).opacity(1.f).space(land).catchPointer(false).instant());
    CardHero &h = drag_.hero;
    h = CardHero{};
    h.ws = land;
    h.from = card;
    h.to = to;
    h.icon = drag_.icon;
    h.iconPx = card.w * static_cast<float>(kCardIconPx) / kCardPx;
    const int ip = px(h.iconPx);
    host.nodeSet(drag_.icon, Node().rect(card.x + (card.w - ip) / 2, card.y + (card.h - ip) / 2, ip, ip).opacity(1.f).z(carriedZ() + 0.01f)
                                 .space(land).instant());
    // Flying to the tile (TileDrag's landing): the hero starts the moment the card is inside it
    // (a tile smaller than the card: its centre inside), worked out from the flight's spring.
    const float dx = std::abs(card.x + card.w / 2.f - (to.x + to.w / 2.f)), dy = std::abs(card.y + card.h / 2.f - (to.y + to.h / 2.f));
    const float ax = to.w >= card.w ? (to.w - card.w) / 2.f : to.w / 2.f, ay = to.h >= card.h ? (to.h - card.h) / 2.f : to.h / 2.f;
    double left = 1.0;  // how much of the way may still be left when it's inside
    if (dx > ax) left = std::min(left, double(ax) / dx);
    if (dy > ay) left = std::min(left, double(ay) / dy);
    if (left >= 1.0) {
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
    heroFromCard(it->second, h.to, h.from, windowRadius() / z);
    // Its input back now: it is the window again as it grows, not a picture of one (waiting for
    // the reveal's settle left it deaf for a second after the drop).
    host.item(it->second.surface, Item().reset(MS_ITEM_INPUT));
    if (drag_.card) host.nodeDestroy(drag_.card);
    drag_.card = 0;
    h.heroing = true;
    h.start = nowMs();
    if (h.icon) {
        heroIconTick(h);
        h.tick = host.timerStart(kGlideTickMs, true);
    }
    // Landed when the hero spring is visually there (HeroMotion::settled), not on the reveal's
    // quarter-pixel settle, which comes ~0.3 s later.
    drag_.landTimer = host.timerStart(static_cast<uint32_t>(springTimeTo(MS_CURVE_HERO, 0.995)), false);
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
        if (!heroIconTick(drag_.hero)) {
            host.timerCancel(drag_.hero.tick);
            drag_.hero.tick = 0;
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
    if (drag_.zoomed) dragZoomIn(drag_.ws);
    clearWsOutlines();
    if (drag_.slot) host.stripSlot(drag_.slot, 0.f);
    dragIconDestroy(drag_.icon);
    for (ms_handle n : {drag_.card, drag_.picture, drag_.slotFrame, drag_.slotFill, drag_.slotShutFrame, drag_.slotShutFill})
        if (n) host.nodeDestroy(n);
    for (ms_handle t : {drag_.landTimer, drag_.dwellTimer, drag_.iconTimer, drag_.edgeTimer, drag_.pickTimer, drag_.flyTimer, drag_.hero.tick})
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
    scheduleCleanup();  // held off while the drag was on (a workspace it emptied)
    auto it = world.windows.find(win);
    if (it == world.windows.end()) return;
    host.itemReveal(it->second.surface, nullptr);
    // Its tile as the layout has it now (skipped while the drag drew it).
    const ms_rect r = windowBox(it->second);
    host.item(it->second.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).reset(MS_ITEM_OPACITY | MS_ITEM_INPUT));
    applyWindowLook(it->second);
    decorationLand(it->second);
}

}  // namespace stillwater::iface
