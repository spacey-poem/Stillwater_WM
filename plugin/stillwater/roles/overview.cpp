// The overview, the original's TileDrag overview half (compositor/src/
// tile_drag.cpp, Seat::handleOverviewButton, the shortcuts): the tile
// drag's zoomed-out view with nothing carried. The plugin's, not the core's
// (MS_TAKE_OVERVIEW): the core only zooms the camera and draws the nodes.
//  - Opened by the bottom-left hot corner, XF86LaunchA, the core's
//    "overview" binding, TOGGLE_OVERVIEW / SET_OVERVIEW, or a swipe across
//    the strip (the zoom following the fingers; lifted, it runs on to open or
//    shut by the fingers' speed, else by how far it got).
//  - The camera zooms out to kViewZoom (camera_params: the workspaces
//    touch at 1:1 and part by 56 px zoomed out, the zoom pivoting on the
//    tiled area's centre, so the strip sits between the bars whichever
//    edges they are on). The desktop stays behind the workspace on screen
//    (its layers in the camera's space) over the original's backdrop
//    gradient (the splash palette's, util/gradient.cpp) and an inset shadow
//    along the screen's edges (an edge-to-edge bar's inner edge where one
//    hides the screen's); every workspace but 0 gets a tint in the theme's
//    colours, stronger for the one on screen, and a numbered one its number;
//    all of it on the zoom's one curve.
//  - Every way of moving asks the strip's axis (StripAxis), so a row (the
//    top and bottom bars) and a column (the side bar, the islands) behave
//    alike: the arrows along the strip and the wheel step one workspace, a
//    touchpad scroll along it moves the strip with the fingers and settles
//    on the nearest; workspace 0, the bare desktop, included. The arrows
//    across it pick the windows on the workspace in view in turn (a ring
//    shows which); Return goes to the picked one.
//  - A window pressed and moved is picked up as by its titlebar
//    (roles/tile_drag.cpp) and, dropped, stays in the overview, in its new
//    place. A click on a window goes to it, on a workspace there, anywhere
//    else (and Escape, Return with nothing picked) closes the view where it is.
//  - The shell's surfaces over the view (the dock) work as ever: zoomed
//    out the core gives windows and the desktop no pointer, and a press or
//    scroll the shell gets (pointer_focus) is left to it.
//  - Glass over the view, the bars' and the popouts' alike, follows one rule
//    (glassBehind): live only where a window will really be under it.
// On a core without camera_params the core's own overview runs instead.

#include "interface.hpp"

#include "ui/draw_util.hpp"
#include "ui/skia_gpu.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr uint32_t kBtnLeft = 0x110;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kKpEnter = 0xff8d;
constexpr float kGapOut = 56.f;           // kTileDragWorkspaceGap: px between workspaces zoomed out
constexpr double kSwipeTravel = 400.0;    // kOverviewSwipeTravel: swipe px for the whole way
constexpr double kFingerScroll = 1.5;     // the touchpad moves the strip this much faster
constexpr float kFrameZ = 0.02f;          // over the desktop, under every window
constexpr float kBackdropZ = -1.f;        // below 0: under the whole desktop, wallpaper and all
constexpr float kBackdropShadowZ = -0.5f; // over the backdrop, still under the desktop
constexpr float kSymbolGap = 24.f;        // between the monitors' symbolic and the strip zoomed out
constexpr float kRingPx = 6.f;            // the picked window's ring: workspace px outside its tile (3 on screen)
constexpr float kRingUnder = 0.01f;       // just under its window: only the band outside shows
// A numbered workspace's label, in workspace px (half that on screen zoomed out).
constexpr float kLabelFont = 30.f, kLabelH = 52.f, kLabelInset = 22.f;
constexpr float kLabelLift = 0.12f;       // over the windows (floating ones too), under the popouts
// The workspace tints' alpha: the one in view, the others.
constexpr float kTintActive = 0.55f, kTintOther = 0.40f;

bool inside(const ms_rect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
}  // namespace

// ---- setup -------------------------------------------------------------------

// Ours if the core can take the strip's geometry from us (camera_params
// came with MS_TAKE_OVERVIEW).
void Interface::setupOverview() {
    ownsOverview_ = host.canCameraParams();
    host.cameraParams(nullptr);
    overviewParams();
    ensureBackdropShadow();
}

// The box the backdrop's inset shadow lines: the screen, less the edge an
// edge-to-edge bar runs along (the top bar; the side bar on its edge; the
// bottom bar), which hides that edge and would hide the shadow's strongest
// part with it. The floating islands leave the screen's edge in sight.
ms_rect Interface::backdropFrame() const {
    const int W = world.output.rect.w, H = world.output.rect.h;
    const ms_rect u = world.output.usable;
    if (u.w <= 0 || u.h <= 0) return {0, 0, W, H};
    if (styleStripPx()) return {0, 0, W, H};  // a strip and a dock: nothing runs along an edge
    int x0 = 0, y0 = 0, x1 = W, y1 = H;
    if (topBarLayout()) y0 = std::clamp(u.y, 0, H / 2);
    if (sideBarStyle()) {
        switch (sideBarEdge()) {
        case 0: x1 = std::clamp(u.x + u.w, W / 2, W); break;
        case 1: x0 = std::clamp(u.x, 0, W / 2); break;
        default: y1 = std::clamp(u.y + u.h, H / 2, H); break;
        }
    }
    return {x0, y0, x1 - x0, y1 - y0};
}

// Builds the 4 HiDPI inset shadow edge strips once per frame box and scale,
// avoiding full-screen overdraw across the transparent center.
bool Interface::ensureBackdropShadow() {
    if (!ownsOverview_ || !host.canNodePixels()) return false;
    const ms_rect F = backdropFrame();
    const int W = F.w, H = F.h;
    if (W <= 0 || H <= 0) return false;
    const float scale = world.output.scale > 0.f ? world.output.scale : 1.f;
    for (int i = 0; i < 4; ++i) {
        if (!ov_.shadow[i]) {
            ov_.shadow[i] = host.nodeCreate(MS_NODE_SNAPSHOT);
            ov_.shadowW = ov_.shadowH = 0;
            ov_.shadowScale = 0.f;
            ov_.backdropSent = {};
            host.nodeSet(ov_.shadow[i], Node().z(kBackdropShadowZ).color(0.f, 0.f, 0.f, 0.f).shadow(false).rim(false).catchPointer(false).screen().opacity(0.f).instant());
        }
    }
    if (F == ov_.shadowFrame && std::abs(scale - ov_.shadowScale) <= 1e-3f) return false;
    // The strips in the frame's own px, then placed on screen.
    const int reach = backdropShadowReach(W, H);
    const int topH = std::min(reach, H / 2);
    const int botH = std::min(reach, H - topH);
    const int midH = std::max(0, H - topH - botH);
    const int leftW = std::min(reach, W / 2);
    const int rightW = std::min(reach, W - leftW);
    const ms_rect local[4] = {{0, 0, W, topH}, {0, H - botH, W, botH}, {0, topH, leftW, midH}, {W - rightW, topH, rightW, midH}};

    const int pw = std::clamp<int>(static_cast<int>(std::lround(W * scale)), 1, 7680);
    const int ph = std::clamp<int>(static_cast<int>(std::lround(H * scale)), 1, 4320);
    const float sx = static_cast<float>(pw) / W;
    const float sy = static_cast<float>(ph) / H;
    bool ok = true;
    for (int i = 0; i < 4; ++i) {
        const ms_rect &r = local[i];
        ov_.shadowRect[i] = {F.x + r.x, F.y + r.y, r.w, r.h};
        if (r.w <= 0 || r.h <= 0) continue;
        const int rx = static_cast<int>(std::lround(r.x * sx));
        const int ry = static_cast<int>(std::lround(r.y * sy));
        const int rw = std::max(1, static_cast<int>(std::lround((r.x + r.w) * sx)) - rx);
        const int rh = std::max(1, static_cast<int>(std::lround((r.y + r.h) * sy)) - ry);
        const std::vector<uint8_t> px = renderBackdropShadowRect(pw, ph, rx, ry, rw, rh);
        host.nodePixels(ov_.shadow[i], rw, rh, px.data());
    }
    if (ok) {
        ov_.shadowW = W;
        ov_.shadowH = H;
        ov_.shadowScale = scale;
        ov_.shadowFrame = F;
    }
    ov_.backdropSent = {};  // placed again on the next chrome
    return true;
}

// The original's chrome geometry: no gap at 1:1 (stepPx is the screen),
// chromeGap zoomed out, chromeRestZoom. The pivot is the tiled area's
// centre, both ways: zoomed out the workspace in view sits in the middle of
// the room the bars leave, whichever edges they are on (at 1:1 the pivot
// moves nothing, so the strip still steps a whole screen).
void Interface::overviewParams() {
    if (!ownsOverview_) return;
    StripGeometry g;
    g.gapRest = 0.f;
    g.gapOut = kGapOut;
    g.zoomOut = kViewZoom;
    const ms_rect t = tileArea();
    if (t.w > 0 && t.h > 0) {
        g.pivotX = t.x + t.w / 2.f;
        g.pivotY = t.y + t.h / 2.f;
        // Room for the monitors' symbolic in the top right (roles/
        // extra_outputs.cpp): zoomed out, the column moves left, the row
        // down, clear of it. The pivot moves the zoomed-out strip only (at
        // 1:1 nothing moves): shifted by d, it lies d / (1 - zoom) away.
        if (const ms_rect sym = outSymbolsBox(); sym.w > 0 && g.zoomOut < 0.99f) {
            const float z = g.zoomOut, k = 1.f / (1.f - z);
            const float W = static_cast<float>(world.output.rect.w);
            // ...and for the monitors' previews beside it (roles/output_previews.cpp).
            float low = static_cast<float>(sym.y + sym.h), left = static_cast<float>(sym.x);
            for (auto &[id, b] : outPreviewBoxes()) {
                low = std::max(low, b.y + b.h);
                left = std::min(left, b.x);
            }
            if (axis().row) {
                // The row's top edge below them.
                const float top = g.pivotY * (1.f - z), want = low + kSymbolGap;  // y' = p + (0 - p) z
                const float d = std::max(want - top, sym.h * 0.5f);
                g.pivotY += d * k;
            } else {
                // The column's right edge left of them.
                const float right = g.pivotX * (1.f - z) + W * z, want = left - kSymbolGap;  // x' = p + (W - p) z
                const float d = std::max(right - want, sym.w * 0.5f);
                g.pivotX -= d * k;
            }
        }
    }
    strip_ = g;
    const ms_camera_params p{g.gapRest, g.gapOut, g.zoomOut, g.pivotX, g.pivotY, 0};
    host.cameraParams(&p);
    ensureBackdropShadow();
}

// 0 at 1:1 .. 1 zoomed out (the original's openness).
float Interface::viewProgress() const {
    return std::clamp((1.f - cameraZoom_) / std::max(0.01f, 1.f - strip_.zoomOut), 0.f, 1.f);
}

// The core's to_screen, from the geometry we gave it.
ms_rect Interface::onScreenAt(uint32_t ws, ms_rect r, float position, float zoom) const {
    const float W = static_cast<float>(world.output.rect.w), H = static_cast<float>(world.output.rect.h);
    const float px = strip_.pivotX >= 0.f ? strip_.pivotX : W / 2.f;
    const float py = strip_.pivotY >= 0.f ? strip_.pivotY : H / 2.f;
    const float progress = std::clamp((1.f - zoom) / std::max(0.01f, 1.f - strip_.zoomOut), 0.f, 1.f);
    const float gap = strip_.gapRest + strip_.gapOut * progress;
    const StripAxis ax = axis();
    const float along = (static_cast<float>(ws) - position) * (ax.along(W, H) * zoom + gap);
    float x = px + (r.x - px) * zoom, y = py + (r.y - py) * zoom;
    (ax.row ? x : y) += along;
    return {static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y)), static_cast<int>(std::lround(r.w * zoom)),
            static_cast<int>(std::lround(r.h * zoom))};
}

ms_rect Interface::onScreen(uint32_t ws, ms_rect r) const { return onScreenAt(ws, r, cameraPos_, cameraZoom_); }

void Interface::toSpace(uint32_t ws, double sx, double sy, double &lx, double &ly) const {
    const ms_rect o = onScreen(ws, {0, 0, world.output.rect.w, world.output.rect.h});
    const double z = cameraZoom_ > 0.01f ? cameraZoom_ : 1.0;
    lx = (sx - o.x) / z;
    ly = (sy - o.y) / z;
}

// ---- glass -------------------------------------------------------------------

// Where every window on the main output will be drawn once the view settles:
// at 1:1 the active workspace's as they are (and a PiP, on the screen
// itself); zoomed out every workspace's, through the camera headed where it
// is going (a PiP folds away then). Glass is chosen when things change, not
// every frame, so it is the settled picture that counts.
std::vector<ms_rect> Interface::windowsOnScreen() const {
    std::vector<ms_rect> out;
    const bool zoomed = viewAimedOut();
    const float position = !ownsOverview_ ? cameraPos_ : ov_.open ? ov_.camera : drag_.zoomed ? drag_.camera : cameraPos_;
    const float zoom = !ownsOverview_ ? cameraZoom_ : kViewZoom;
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || w.minimized() || w.output != 0) continue;
        const bool pip = pips_.count(id) > 0;
        if (!zoomed) {
            if (pip || w.workspace == world.workspaces.active) out.push_back(w.rect);
        } else if (!pip) {
            out.push_back(onScreenAt(w.workspace, w.rect, position, zoom));
        }
    }
    return out;
}

uint32_t Interface::glassBehind(const ms_rect &box, bool gesture) const {
    return ui::hero::backdropMaterial(windowsOnScreen(), box, gesture);
}

uint32_t Interface::popoutGlass(const ui::Theme &theme, const ms_rect &box, bool gesture) const {
    // Beside the islands a popout is a card of its own, up out of water: glass like the start panel's.
    if (!topBarLayout() && !sideBarStyle() && theme.islands) return glassBehind(box, gesture);
    return ui::hero::glassMaterial(theme, windowsOnScreen(), box, gesture);
}

// ---- open and shut ---------------------------------------------------------

void Interface::openOverview() {
    if (!ownsOverview_) {
        host.setOverview(true);
        return;
    }
    if (ov_.open) return;
    // The last drop's card lands at once.
    if (drag_.phase == Drag::Landing) dragFinish();
    ov_.pressWindow = 0;
    ov_.pressed = false;
    ov_.selected = 0;
    ov_.open = true;
    overviewChrome();  // the backdrop, before anything shrinks away from it
    // Carrying one already: on into its own zoomed-out view, which the
    // overview now keeps open after the drop.
    if (drag_.phase == Drag::Dragging) {
        ov_.camera = drag_.zoomed ? drag_.camera : static_cast<float>(drag_.ws);
        dragEnterZoom();
    } else {
        ov_.camera = static_cast<float>(world.workspaces.active);
    }
    host.camera(ov_.camera, kViewZoom);
    overviewEvents();
    dockDragging();
    skiaBarSync();  // the bars' glass: where the windows will be zoomed out
}

// Back to 1:1, on workspace ws if given, the one on screen otherwise. A
// window still carried keeps its zoomed-out view and closes it on the drop.
void Interface::closeOverview(int ws) {
    if (!ownsOverview_) {
        host.setOverview(false);
        return;
    }
    if (!ov_.open) return;
    ov_.open = false;
    ov_.swiping = false;
    ov_.pressWindow = 0;
    ov_.pressed = false;
    ov_.selected = 0;
    overviewRing();
    if (drag_.phase == Drag::Landing) dragFinish();
    // Wherever a touchpad scroll was about to settle.
    if (scrollSnapTimer_) {
        host.timerCancel(scrollSnapTimer_);
        scrollTimer(scrollSnapTimer_);
    }
    const int last = world.workspaces.count ? static_cast<int>(world.workspaces.count) - 1 : 0;
    const uint32_t target = static_cast<uint32_t>(std::clamp(ws >= 0 ? ws : static_cast<int>(std::lround(ov_.camera)), 0, last));
    ov_.camera = static_cast<float>(target);
    if (drag_.phase == Drag::Dragging) {
        drag_.camera = std::max(static_cast<float>(target), std::min(1.f, static_cast<float>(last)));
        host.camera(drag_.camera, kViewZoom);
    } else {
        host.camera(static_cast<float>(target), 1.f);
        host.activateWorkspace(target);
    }
    overviewEvents();
    dockDragging();
    skiaBarSync();
}

// The dock keeps only the window icons and the tray while a window is
// carried or the overview is up (the original's setDockState).
void Interface::dockDragging() {
    const int dragging = drag_.phase == Drag::Dragging || ov_.open ? 1 : 0;
    if (dragging == ov_.dockDragging) return;
    const bool first = ov_.dockDragging < 0;
    ov_.dockDragging = dragging;
    if (first && !dragging) return;
    broadcast("EVENT:TILE_DRAG_DOCK 0 -1 0 " + std::to_string(dragging));
}

// ---- the pointer -----------------------------------------------------------

// The window drawn under a screen point: the last of any overlapping ones,
// a floating one over the tiled.
uint64_t Interface::overviewWindowAt(double x, double y) const {
    uint32_t ws = 0;
    double lx = 0, ly = 0;
    if (!host.spaceAt(x, y, ws, lx, ly)) return 0;
    uint64_t hit = 0;
    bool hitFloating = false;
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || w.minimized() || pips_.count(id) || w.output != 0 || w.workspace != ws || !inside(w.rect, lx, ly)) continue;
        if (hit && hitFloating && !w.floating()) continue;
        hit = id;
        hitFloating = w.floating();
    }
    return hit;
}

// The workspace whose box a screen point is in; workspace 0 (the desktop)
// only while it's the one on screen. -1 if none.
int Interface::overviewWorkspaceAt(double x, double y) const {
    uint32_t ws = 0;
    double lx = 0, ly = 0;
    if (!host.spaceAt(x, y, ws, lx, ly)) return -1;
    if (ws == 0 && std::lround(ov_.camera) != 0) return -1;
    return inside(tileArea(), lx, ly) ? static_cast<int>(ws) : -1;
}

// In the overview no button reaches a window: a press arms the window under
// the pointer, a release that picked nothing up is a click. The shell's own
// surfaces over the view (the dock) get theirs as ever. True: the overview's.
bool Interface::overviewButton(uint32_t button, bool pressed) {
    if (!ownsOverview_ || !ov_.open) return false;
    if (pressed) {
        if (button != kBtnLeft || drag_.phase != Drag::Idle || host.pointerFocus()) return true;
        overviewPress(pointerX_, pointerY_);
        return true;
    }
    if (button == kBtnLeft && ov_.pressed) overviewClick(pointerX_, pointerY_);
    return true;
}

// Picked up once the pointer travels, as from its titlebar (the pointer is
// ours until the button comes up).
void Interface::overviewPress(double x, double y) {
    ov_.pressed = true;
    // On a monitor's preview: its window there (roles/output_previews.cpp).
    double lx = 0, ly = 0;
    const uint32_t preview = outPreviewAt(x, y, &lx, &ly);
    ov_.pressWindow = preview ? outShownWindowAt(preview, lx, ly) : overviewWindowAt(x, y);
    if (!ov_.pressWindow || !onMoveRequest(ov_.pressWindow)) return;
    drag_.fromPreview = preview != 0;
    host.pointerGrabBegin();
}

void Interface::overviewClick(double x, double y) {
    const uint64_t pressed = ov_.pressWindow;
    ov_.pressWindow = 0;
    ov_.pressed = false;
    if (drag_.phase == Drag::Armed) drag_ = Drag{};  // a click, not a drag
    if (!ov_.open || drag_.phase != Drag::Idle) return;
    if (outPreviewClick(x, y, pressed)) return;
    if (pressed && pressed == overviewWindowAt(x, y)) {
        // To that window: its workspace, focused, at 1:1.
        auto it = world.windows.find(pressed);
        closeOverview(it != world.windows.end() ? static_cast<int>(it->second.workspace) : -1);
        host.activate(pressed);
        return;
    }
    closeOverview(overviewWorkspaceAt(x, y));
}

// ---- keys, wheel, touchpad ---------------------------------------------------

// Bare keys only (windows take none while it's up): along the strip a
// workspace, across it the next window in view, Return to the picked
// window (else out where it is), Escape out where it is.
bool Interface::overviewKey(uint32_t sym, uint32_t mods) {
    if (!ownsOverview_ || !ov_.open || (mods & (MS_MOD_LOGO | MS_MOD_ALT | MS_MOD_SHIFT | MS_MOD_CTRL))) return false;
    const StripAxis ax = axis();
    if (sym == ax.backKey() || sym == ax.forwardKey()) {
        overviewStep(sym == ax.backKey() ? -1 : 1);
        return true;
    }
    if (sym == ax.crossBackKey() || sym == ax.crossForwardKey()) {
        overviewSelect(sym == ax.crossBackKey() ? -1 : 1);
        return true;
    }
    if (sym == kReturn || sym == kKpEnter) {
        const uint64_t picked = ov_.selected;
        auto it = picked ? world.windows.find(picked) : world.windows.end();
        if (it != world.windows.end() && it->second.mapped() && !it->second.minimized()) {
            closeOverview(static_cast<int>(it->second.workspace));
            host.activate(picked);
        } else {
            closeOverview();
        }
        return true;
    }
    if (sym == kEscape) {
        closeOverview();
        return true;
    }
    return false;
}

// One workspace that way, zoomed out (zooming out first if carrying): never
// past the last, nor, carrying a window, into workspace 0.
void Interface::overviewStep(int dir) {
    const bool carrying = drag_.phase == Drag::Dragging;
    if ((!carrying && !ov_.open) || dir == 0) return;
    if (carrying) dragEnterZoom();
    // From wherever a touchpad scroll was about to settle.
    if (scrollSnapTimer_) {
        host.timerCancel(scrollSnapTimer_);
        scrollTimer(scrollSnapTimer_);
    }
    float &camera = ov_.open ? ov_.camera : drag_.camera;
    const int next = static_cast<int>(std::lround(camera)) + dir;
    if (next < (carrying ? 1 : 0) || next >= static_cast<int>(world.workspaces.count)) return;
    camera = static_cast<float>(next);
    host.camera(camera, kViewZoom);
    // The pick was on the workspace left behind.
    if (ov_.selected) {
        ov_.selected = 0;
        overviewRing();
    }
}

// The windows on the workspace in view in reading order across the strip
// (the order the cross-axis arrows walk them: top to bottom for a row's
// Up/Down, left to right for a column's Left/Right), and the next one in
// `dir` from the picked one (the first or last if none), round the end.
void Interface::overviewSelect(int dir) {
    if (!ov_.open || dir == 0) return;
    const int last = world.workspaces.count ? static_cast<int>(world.workspaces.count) - 1 : 0;
    const uint32_t ws = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(ov_.camera)), 0, last));
    const StripAxis ax = axis();
    struct Seen {
        uint64_t id;
        int across, along;
    };
    std::vector<Seen> seen;
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || w.minimized() || w.output != 0 || pips_.count(id) || w.workspace != ws) continue;
        const int cx = w.rect.x + w.rect.w / 2, cy = w.rect.y + w.rect.h / 2;
        seen.push_back({id, ax.across(cx, cy), ax.along(cx, cy)});
    }
    if (seen.empty()) return;
    std::sort(seen.begin(), seen.end(), [](const Seen &a, const Seen &b) {
        return a.across != b.across ? a.across < b.across : a.along != b.along ? a.along < b.along : a.id < b.id;
    });
    const int n = static_cast<int>(seen.size());
    int i = -1;
    for (int k = 0; k < n; ++k)
        if (seen[k].id == ov_.selected) i = k;
    i = i < 0 ? (dir > 0 ? 0 : n - 1) : ((i + dir) % n + n) % n;
    ov_.selected = seen[i].id;
    overviewRing();
}

// A band in the theme's primary colour just outside the picked window's
// tile, under the window (only the band shows), springing from one window
// to the next; faded out when nothing (or nothing in view) is picked.
void Interface::overviewRing() {
    const Window *w = nullptr;
    if (ov_.open && ov_.selected) {
        auto it = world.windows.find(ov_.selected);
        const int last = world.workspaces.count ? static_cast<int>(world.workspaces.count) - 1 : 0;
        const uint32_t inView = static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(ov_.camera)), 0, last));
        if (it != world.windows.end() && it->second.mapped() && !it->second.minimized() && it->second.output == 0 && it->second.workspace == inView)
            w = &it->second;
    }
    if (!w) {
        ov_.selected = 0;
        if (ov_.ring && ov_.ringShown) host.nodeSet(ov_.ring, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
        ov_.ringShown = false;
        return;
    }
    // Its tile (a decorated window's frame is the tile), else its own box.
    ms_rect r = w->rect;
    if (!w->floating())
        if (auto t = tiles_.find(w->workspace); t != tiles_.end())
            for (auto &[id, tr] : tileRects(t->second))
                if (id == w->id) r = tr;
    if (w->fullscreen() || w->maximized()) r = coverBox(*w);
    const int pad = static_cast<int>(kRingPx);
    const ui::Rgba c = themePalette().primary;
    Node n;
    n.rect(r.x - pad, r.y - pad, r.w + 2 * pad, r.h + 2 * pad)
        .radius(windowRadius() + kRingPx)
        .space(w->workspace)
        .z(restZ(*w) - kRingUnder)
        .color(c.r, c.g, c.b, 1.f);
    if (!ov_.ring) {
        ov_.ring = host.nodeCreate(MS_NODE_RECT);
        host.nodeSet(ov_.ring, Node().shadow(false).rim(false).catchPointer(false).opacity(0.f).instant());
    }
    if (!ov_.ringShown) {
        // Where the window is, then faded in.
        host.nodeSet(ov_.ring, n.instant());
        host.nodeSet(ov_.ring, Node().opacity(1.f).curve(MS_CURVE_WINDOW_FADE));
        ov_.ringShown = true;
    } else {
        host.nodeSet(ov_.ring, n);  // springs over to the next window
    }
}

// Carrying a window, or in the overview: scrolling goes to other workspaces
// (zoomed out) and reaches no window. The wheel steps a workspace a notch;
// the touchpad moves the strip with the fingers along it (sideways for a
// row, up and down for a column) and settles when they lift. Over the dock
// in the overview it's the dock's.
bool Interface::onAxis(double dx, double dy, int32_t v120x, int32_t v120y, uint32_t source) {
#ifdef MYSHELL_HAVE_SKIA
    if (osk_.scroll(pointerX_, pointerY_, dy != 0 ? dy : (v120y ? -double(v120y) * 0.4 : 0.0))) return true;
#endif
    if (overlayAxis(dy, v120y, source)) return true;
    if (shotAxis(dx, dy, v120x, v120y, source)) return true;
    if (notifyAxis(dy, v120y, source)) return true;
    if (skiaBarAxis(dy, v120y, source)) return true;
    if (desktopAxis(dy, v120y, source)) return true;
    const bool carrying = drag_.phase == Drag::Dragging;
    if (!carrying && !(ownsOverview_ && ov_.open)) return false;
    if (!carrying && host.pointerFocus()) return false;
    if (source == MS_AXIS_FINGER || source == MS_AXIS_CONTINUOUS) {
        const double d = axis().scroll(dx, dy);
        if (dx == 0 && dy == 0) {  // the fingers lifted
            gestureActive_ = false;
            if (scrollSnapTimer_) {
                host.timerCancel(scrollSnapTimer_);
                scrollTimer(scrollSnapTimer_);
            } else {
                skiaBarSync();
            }
        } else if (d != 0) {
            gestureActive_ = true;
            if (carrying) dragEnterZoom();
            scrollBy(d * kFingerScroll);
            skiaBarSync();
        }
        return true;
    }
    if (dy != 0) {
        ov_.wheel += v120y ? v120y / 120.0 : dy / 60.0;
        while (ov_.wheel >= 1.0) {
            ov_.wheel -= 1.0;
            overviewStep(1);
        }
        while (ov_.wheel <= -1.0) {
            ov_.wheel += 1.0;
            overviewStep(-1);
        }
    }
    return true;
}

// A swipe across the strip scrubs the overview open (or shut), the zoom
// following the fingers; lifted, it runs on to whichever end it was thrown
// at, or the nearer if the fingers stopped first.
void Interface::overviewSwipeBegin() {
    if (drag_.phase == Drag::Dragging) return;
    if (!ov_.open) openOverview();
    if (!ov_.open) return;
    ov_.swiping = true;
    ov_.swipeP = viewProgress();
    ov_.swipeV = 0.f;
    ov_.swipeTime = std::chrono::steady_clock::now();
    overviewSwipeCamera();
}

// The core goes on with the fingers from here.
void Interface::overviewSwipeCamera() {
    const double per = (kViewZoom - 1.0) / kSwipeTravel;
    host.cameraFollow({swipe_.acc[0], swipe_.acc[1], 0, 0, ov_.camera, ov_.camera, float(per * swipe_.towardX), float(per * swipe_.towardY), kViewZoom, 1.f});
    host.camera(ov_.camera, 1.f + (kViewZoom - 1.f) * ov_.swipeP, true);
}

void Interface::overviewSwipeMove(double d) {
    if (!ov_.swiping) return;
    const float dp = static_cast<float>(d / kSwipeTravel);
    ov_.swipeP = std::clamp(ov_.swipeP + dp, 0.f, 1.f);
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::chrono::duration<float>(now - ov_.swipeTime).count();
    if (dt > 0.0005f) ov_.swipeV = 0.6f * dp / dt + 0.4f * ov_.swipeV;
    ov_.swipeTime = now;
    overviewSwipeCamera();
}

void Interface::overviewSwipeEnd() {
    if (!ov_.swiping) return;
    ov_.swiping = false;
    // Fingers that stopped before lifting threw nothing.
    const float idle = std::chrono::duration<float>(std::chrono::steady_clock::now() - ov_.swipeTime).count();
    const float v = idle > 0.12f ? 0.f : ov_.swipeV;
    const bool open = v > 0.8f ? true : v < -0.8f ? false : ov_.swipeP >= 0.5f;
    if (open) host.camera(ov_.camera, kViewZoom);
    else closeOverview();
}

// ---- the chrome ------------------------------------------------------------

// The desktop's layers live in the camera's space: at 1:1 the screen, zoomed
// out the desktop behind the workspace on screen.
void Interface::overviewLayer(const LayerSurface &l) {
    if (!ownsOverview_ || (l.layer != MS_LAYER_BACKGROUND && l.layer != MS_LAYER_BOTTOM)) return;
    host.item(l.surface, Item().space(MS_SPACE_CAMERA));
}

// A numbered workspace's number on a pill at the top left of its tile area,
// over its windows, fading with the zoom (as the bar shows it beside the
// workspace's windows). Drawn once per number and theme into a picture
// (Skia, on the CPU) at the zoomed-out view's pixel density.
void Interface::overviewLabels(float open) {
    const size_t count = world.workspaces.count;
    while (ov_.labels.size() > count) {
        if (ov_.labels.back().node) host.nodeDestroy(ov_.labels.back().node);
        ov_.labels.pop_back();
    }
    ov_.labels.resize(count);
    if (!host.canNodePixels()) return;
    const ms_rect t = tileArea();
    if (t.w <= 0) return;
    const int64_t stamp = ui::themeStamp();
    for (size_t i = 0; i < count; ++i) {
        Overview::Label &L = ov_.labels[i];
        const uint32_t number = i ? fixedOf(static_cast<uint32_t>(i)) : 0;
        if (!number) {
            if (L.node && L.opacity != 0.f) host.nodeSet(L.node, Node().opacity(0.f).instant());
            L.opacity = 0.f;
            continue;
        }
        if (!L.node) {
            L.node = host.nodeCreate(MS_NODE_SNAPSHOT);
            L.number = 0;
            L.opacity = -1.f;
            // The picture alone: no fill behind its rounded pill.
            host.nodeSet(L.node, Node().z(heights_.window + kLabelLift).color(0.f, 0.f, 0.f, 0.f).shadow(false).rim(false).catchPointer(false).opacity(0.f).instant());
        }
        if (L.number != number || L.themeStamp != stamp) {
            if (!gpu_) gpu_ = new ui::Gpu(host);
            const ui::kit::Palette &P = themePalette();
            const double scale = (world.output.scale > 0 ? world.output.scale : 1.0) * kViewZoom;  // texture px per workspace px
            float lw = 0, lh = 0;
            int pw = 0, ph = 0;
            const std::vector<uint8_t> px = ui::labelPixels(gpu_->ui(600), std::to_string(number), kLabelFont, kLabelH, P.colorOnPrimaryContainer,
                                                            ui::alpha(P.primaryContainer, 0.92f), static_cast<float>(scale), lw, lh, pw, ph);
            if (px.empty()) continue;
            host.nodePixels(L.node, pw, ph, px.data());
            L.number = number;
            L.themeStamp = stamp;
            L.w = static_cast<int>(std::lround(lw));
            L.h = static_cast<int>(std::lround(lh));
            L.opacity = -1.f;  // placed below
        }
        if (L.opacity == open) continue;
        const int inset = static_cast<int>(kLabelInset);
        host.nodeSet(L.node, Node().rect(t.x + inset, t.y + inset, L.w, L.h).space(static_cast<uint32_t>(i)).opacity(open).instant());
        L.opacity = open;
    }
}

// Drawn with the zoom (onCamera): the backdrop behind the shrunk desktop
// while the view is zoomed out at all, and a tint per workspace but 0 in the
// theme's colours (its primary container for the one in view, its highest
// surface for the rest), fading with the zoom. The original's
// updateOverviewChrome(). Runs every frame the camera moves: only what
// changed is sent.
void Interface::overviewChrome() {
    if (!ownsOverview_) return;
    const float open = viewProgress();
    if (open <= 0.f && ov_.chromeOpen <= 0.f && !ov_.open && !ov_.backdropShown) return;
    ov_.chromeOpen = open;
    const int W = world.output.rect.w, H = world.output.rect.h;
    const ui::kit::Palette &P = themePalette();
    if (!ov_.backdrop) {
        // The original's gradient where the core takes pixels, else flat.
        ov_.gradientPicture = host.canNodePixels();
        ov_.gradientW = ov_.gradientH = 0;
        ov_.backdropSent = {};
        ov_.backdrop = host.nodeCreate(ov_.gradientPicture ? MS_NODE_SNAPSHOT : MS_NODE_RECT);
        host.nodeSet(ov_.backdrop, Node().z(kBackdropZ).shadow(false).screen().opacity(0.f).instant());
    }
    if (ov_.gradientPicture && W > 0 && H > 0 && (W != ov_.gradientW || H != ov_.gradientH || !(splash_ == ov_.gradientOf))) {
        // Smooth enough to render at most 1920 wide and stretch, as the original.
        int bw = W, bh = H;
        if (bw > 1920) {
            bh = std::max(1, bh * 1920 / bw);
            bw = 1920;
        }
        const std::vector<uint8_t> px = renderGradient(splash_, bw, bh);
        host.nodePixels(ov_.backdrop, bw, bh, px.data());
        ov_.gradientW = W;
        ov_.gradientH = H;
        ov_.gradientOf = splash_;
    }
    ensureBackdropShadow();
    const bool shown = open > 0.f || ov_.open;  // there before the zoom starts: the core needn't wait for it
    const ms_rect full{0, 0, W, H};
    if (shown != ov_.backdropShown || !(full == ov_.backdropSent)) {
        Node b;
        b.rect(0, 0, W, H).opacity(shown ? 1.f : 0.f).instant();
        // A flat backdrop takes the theme's dimmest surface.
        if (!ov_.gradientPicture) b.color(P.surfaceDim.r, P.surfaceDim.g, P.surfaceDim.b, 1.f);
        host.nodeSet(ov_.backdrop, b);
        for (int i = 0; i < 4; ++i) {
            if (!ov_.shadow[i]) continue;
            const ms_rect &r = ov_.shadowRect[i];
            const float op = (shown && r.w > 0 && r.h > 0) ? 1.f : 0.f;
            host.nodeSet(ov_.shadow[i], Node().rect(r.x, r.y, r.w, r.h).opacity(op).instant());
        }
        ov_.backdropShown = shown;
        ov_.backdropSent = full;
    }
    const size_t count = world.workspaces.count;
    while (ov_.frames.size() > count) {
        host.nodeDestroy(ov_.frames.back());
        ov_.frames.pop_back();
    }
    while (ov_.frames.size() < count) {
        const ms_handle n = host.nodeCreate(MS_NODE_RECT);
        host.nodeSet(n, Node().z(kFrameZ).shadow(false).opacity(0.f).instant());
        ov_.frames.push_back(n);
    }
    ov_.frameSent.resize(count);
    const ms_rect t = tileArea();
    const uint32_t active = world.workspaces.active;
    const ui::Rgba inView = ui::alpha(P.primaryContainer, kTintActive), other = ui::alpha(P.surfaceContainerHighest, kTintOther);
    for (size_t i = 0; i < ov_.frames.size(); ++i) {
        Overview::FrameSent &sent = ov_.frameSent[i];
        // Workspace 0 is the desktop itself, which has no frame of its own.
        if (i == 0) {
            if (sent.opacity != 0.f) host.nodeSet(ov_.frames[i], Node().opacity(0.f).instant());
            sent.opacity = 0.f;
            continue;
        }
        const bool isActive = i == active;
        const ui::Rgba c = isActive ? inView : other;
        if (sent.opacity == open && sent.active == isActive && sent.rect == t && sent.color == c) continue;
        host.nodeSet(ov_.frames[i], Node()
                                        .rect(t.x, t.y, t.w, t.h)
                                        .radius(windowRadius())
                                        .space(static_cast<uint32_t>(i))
                                        .color(c.r, c.g, c.b, c.a)
                                        .opacity(open)
                                        .instant());
        sent = {open, isActive, t, c};
    }
    overviewLabels(open);
    outSymbolsSync();  // the monitors' symbolic (roles/extra_outputs.cpp)
}

// Through a reload: the view's state (the core keeps the camera), the
// chrome's nodes gone (drawn again on the next camera or workspace change).
void Interface::overviewUnload(std::ostream &o) {
    for (ms_handle n : ov_.frames) host.nodeDestroy(n);
    ov_.frames.clear();
    ov_.frameSent.clear();
    for (ms_handle &n : ov_.shadow) {
        if (n) host.nodeDestroy(n);
        n = 0;
    }
    if (ov_.backdrop) host.nodeDestroy(ov_.backdrop);
    ov_.backdrop = 0;
    ov_.backdropShown = false;
    ov_.backdropSent = {};
    for (Overview::Label &L : ov_.labels)
        if (L.node) host.nodeDestroy(L.node);
    ov_.labels.clear();
    if (ov_.ring) host.nodeDestroy(ov_.ring);
    ov_.ring = 0;
    ov_.ringShown = false;
    outSymbolsClear();
    outPreviewsUnload();
    o << "overview\t" << ov_.open << ' ' << ov_.camera << ' ' << cameraPos_ << ' ' << cameraZoom_ << '\n';
}

// ---- the theme ---------------------------------------------------------------

const ui::kit::Palette &Interface::themePalette() const {
    if (const int64_t now = ui::themeStamp(); !themePaletteLoaded_ || now != themePaletteStamp_) {
        themePaletteStamp_ = now;
        ui::Theme t;
        // Without a theme file the kit's own defaults, dark (the session's).
        if (!ui::loadTheme(t)) t.dark = true;
        themePalette_ = ui::kit::Palette::from(t);
        themePaletteLoaded_ = true;
    }
    return themePalette_;
}

}  // namespace stillwater::iface
