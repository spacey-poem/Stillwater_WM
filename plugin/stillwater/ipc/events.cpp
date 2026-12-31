// The EVENT: lines that report the core's state to the shell (the
// original's broadcastOverviewState / ScrollState / MinimizeLanded):
//  - OVERVIEW_STATE <0|1> <scale>, and OVERVIEW_SETTLED once a close has
//    finished moving (the plugin's overview, roles/overview.cpp; on a core
//    without it, the core's zoomed-out camera);
//  - SCROLL_STATE <offset> <total>: the camera along the workspace strip in
//    px, every frame it moves (onCamera);
//  - MINIMIZE_LANDED <id> once a minimize has flown into the dock
//    (onSettled of its surface).
// A timer stands in when nothing moves (animations off).

#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/base/hero.hpp"
#include "shell_ui/bar/water.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr float kOverviewScale = 0.75f;  // the core's own overview: what the shell assumes too
// Only if the core never reports the end (nothing moved).
constexpr uint32_t kSettleMs = 1500;
}  // namespace

void Interface::stateEvents(const ms_workspaces &ws) {
    // PiP windows fold while the view is zoomed out (the overview's or a
    // carried window's).
    const int zoomed = ws.overview ? 1 : 0;
    if (zoomed != sentZoomed_) {
        if (sentZoomed_ >= 0) {
            pipOverview();
            applyWindowLooks();  // floating windows' glass: live at 1:1, the desktop picture zoomed out
        }
        sentZoomed_ = zoomed;
    }
    overviewEvents();
    if (ws.count != sentCount_) {
        sentCount_ = ws.count;
        scrollState(static_cast<float>(ws.active), true);
    }
}

void Interface::overviewEvents() {
    const int overview = overviewShown() ? 1 : 0;
    if (overview == sentOverview_) return;
    if (sentOverview_ >= 0) {
        std::ostringstream o;
        o << "EVENT:OVERVIEW_STATE " << overview << ' ' << (overview ? (ownsOverview_ ? kViewZoom : kOverviewScale) : 1.f);
        broadcast(o.str());
        if (overviewSettleTimer_) host.timerCancel(overviewSettleTimer_);
        overviewSettleTimer_ = overview ? 0 : host.timerStart(kSettleMs, false);
    }
    sentOverview_ = overview;
}

void Interface::scrollState(float position, bool force) {
    const int along = axis().length(world.output.rect);
    const float step = static_cast<float>(along > 0 ? along : 1);
    const float offset = position * step, total = world.workspaces.count * step;
    // onCamera runs every frame the camera moves; each line wakes the shell
    // to parse it and re-run its bindings. Under half a pixel of change is
    // nothing it could show (a spring's tail): skip it, but always send the
    // settled position so the shell lands exactly.
    if (!force && total == sentScroll_[1] && std::fabs(offset - sentScroll_[0]) < 0.5f) return;
    sentScroll_[0] = offset;
    sentScroll_[1] = total;
    std::ostringstream o;
    o << "EVENT:SCROLL_STATE " << offset << ' ' << total;
    broadcast(o.str());
}

void Interface::onCamera(float position, float zoom, bool settled) {
    cameraPos_ = position;
    const bool wasHeld = viewZoomedOut();
    cameraZoom_ = zoom;
    cameraMoving_ = !settled;
    spatial_.viewMoved();
    if (!restoreHeld_.empty()) restoreHeldCamera();
    soloFlightsView();
    // The bar's model says whether the view is zoomed out (BarModel::overviewHeld): told as it
    // starts and once it has closed.
    if (wasHeld != viewZoomedOut()) skiaBarSync();
    if (settled) scheduleCleanup();  // a workspace left empty on screen can go now
    scrollState(position, settled);
    splitHandlesSync();  // only at rest, at 1:1
    overviewChrome();
    // The overview has finished closing.
    if (settled && overviewSettleTimer_ && zoom > 0.999f) {
        host.timerCancel(overviewSettleTimer_);
        overviewSettleTimer_ = 0;
        broadcast("EVENT:OVERVIEW_SETTLED");
    }
}

// Before a frame: the sheets emerging from their bars step their springs and declare the shape
// (they ask for each next frame themselves). One that came to rest is told as the core's settled().
void Interface::onFrame(uint64_t nowUs) {
#ifdef MYSHELL_HAVE_SKIA
    barSlideFrame();  // first: what comes out of the bar goes with it
    for (ms_handle h : ui::hero::frameAll(nowUs)) onSettled(h);
    if (water_)
        for (const auto &[h, state] : water_->takeLanded()) waterLanded(h, state);
    // A window minimizing into the bar as a drop: its tile shows as the drop drains in (the dock
    // is told on contact, not once it has drained).
    for (auto &[id, m] : motions_)
        if (m.sheet && m.kind == WinMotion::Minimize && m.phase == WinMotion::Run && m.sheet->breakJoined()) minimizeLanded(id, m.icon != 0);
#else
    (void)nowUs;
#endif
}

void Interface::onSettled(ms_handle item) {
#ifdef MYSHELL_HAVE_SKIA
    if (ui::hero::parked(item)) return;
#endif
    if (shotSettled(item) || notifySettled(item) || skiaSettled(item) || heroSettled(item) || dragSettled(item)) return;
    if (appMorphSettled(item)) return;
    // A window's run landing (a minimize also tells the shell below).
    motionSettled(item);
    splitHandlesSync();  // a flight over: the gaps are where the handles go
    for (auto &[id, w] : world.windows) {
        if (w.surface != item) continue;
        pipSettled(w);
        for (auto it = landTimers_.begin(); it != landTimers_.end(); ++it)
            if (it->second == id) {
                host.timerCancel(it->first);
                landTimers_.erase(it);
                if (w.minimized()) broadcast("EVENT:MINIMIZE_LANDED " + std::to_string(id)), skiaTileLanded(id);
                break;
            }
        return;
    }
}

// A minimize's box is on its tray tile: the dock shows the tile (once; the
// timer is the fallback for a minimize without a run).
void Interface::minimizeLanded(uint64_t id, bool iconComing) {
    for (auto it = landTimers_.begin(); it != landTimers_.end(); ++it)
        if (it->second == id) {
            host.timerCancel(it->first);
            landTimers_.erase(it);
            if (minimized_.count(id)) broadcast("EVENT:MINIMIZE_LANDED " + std::to_string(id)), skiaTileLanded(id, iconComing);
            return;
        }
}

void Interface::minimizeEvents(uint32_t what, const Window &w) {
    if (what == MS_REMOVED || !w.minimized()) {
        minimized_.erase(w.id);
        return;
    }
    if (!minimized_.insert(w.id).second) return;
    landTimers_[host.timerStart(kSettleMs, false)] = w.id;
}

bool Interface::eventTimer(ms_handle t) {
    if (t == overviewSettleTimer_) {
        overviewSettleTimer_ = 0;
        broadcast("EVENT:OVERVIEW_SETTLED");
        return true;
    }
    auto it = landTimers_.find(t);
    if (it == landTimers_.end()) return false;
    if (minimized_.count(it->second)) broadcast("EVENT:MINIMIZE_LANDED " + std::to_string(it->second)), skiaTileLanded(it->second);
    landTimers_.erase(it);
    return true;
}

}  // namespace stillwater::iface

namespace stillwater::iface {

namespace {
constexpr uint32_t kScrollSnapMs = 250;  // quiet this long: the scroll settles on a workspace
}

// SCROLL <px>: the camera follows freely, then settles on the nearest
// workspace once the scrolling stops.
void Interface::scrollBy(double px) {
    const int along = axis().length(world.output.rect);
    const float step = static_cast<float>(along > 0 ? along : 1);
    const float last = static_cast<float>(world.workspaces.count ? world.workspaces.count - 1 : 0);
    // Zoomed out (the overview, a carried window's view) the strip scrolls
    // at that zoom, at the fingers' pace; a carried window never onto 0.
    const bool view = ownsOverview_ ? viewAimedOut() : drag_.zoomed;
    const float zoom = view ? kViewZoom : world.workspaces.overview && cameraZoom_ < 0.999f ? cameraZoom_ : 1.f;
    float floor = drag_.phase == Drag::Dragging ? std::min(1.f, last) : 0.f;
    float ceil = last;

    if (scrollTarget_ < 0.f) scrollTarget_ = cameraPos_;

    if (swipe_.active) {
        if (swipe_.startWs < 0) {
            swipe_.startWs = std::clamp(static_cast<int>(std::lround(scrollTarget_)), 0, static_cast<int>(last));
        }
        const float candidate = scrollTarget_ + static_cast<float>(px) / (step * zoom);
        const float offset = candidate - static_cast<float>(swipe_.startWs);
        constexpr float kLockThreshold = 0.04f;
        if (swipe_.dirLock == 0) {
            if (offset >= kLockThreshold && swipe_.startWs + 1 <= static_cast<int>(last)) {
                swipe_.dirLock = 1;
            } else if (offset <= -kLockThreshold && swipe_.startWs - 1 >= 0) {
                swipe_.dirLock = -1;
            }
        }
        if (swipe_.dirLock > 0) {
            floor = static_cast<float>(swipe_.startWs);
            ceil = static_cast<float>(std::min(static_cast<int>(last), swipe_.startWs + 1));
        } else if (swipe_.dirLock < 0) {
            floor = static_cast<float>(std::max(0, swipe_.startWs - 1));
            ceil = static_cast<float>(swipe_.startWs);
        } else {
            floor = static_cast<float>(std::max(0, swipe_.startWs - 1));
            ceil = static_cast<float>(std::min(static_cast<int>(last), swipe_.startWs + 1));
        }
        scrollTarget_ = std::clamp(candidate, floor, ceil);
    } else {
        scrollTarget_ = std::clamp(scrollTarget_ + static_cast<float>(px) / (step * zoom), floor, ceil);
    }
    scrollZoom_ = zoom;
    if (swipe_.active) {
        // The core goes on with the fingers, within the same ends.
        const StripAxis ax = axis();
        const double per = -swipeSensitivity() / (step * zoom);
        host.cameraFollow({swipe_.acc[0], swipe_.acc[1], float(per * ax.along(1, 0)), float(per * ax.along(0, 1)), floor, ceil, 0, 0, zoom, zoom});
    }
    host.camera(scrollTarget_, zoom, true);
    if (scrollSnapTimer_) {
        host.timerCancel(scrollSnapTimer_);
        scrollSnapTimer_ = 0;
    }
    if (!swipe_.active) {
        scrollSnapTimer_ = host.timerStart(kScrollSnapMs, false);
    }
}

void Interface::scrollSnap() {
    if (scrollSnapTimer_) {
        host.timerCancel(scrollSnapTimer_);
        scrollSnapTimer_ = 0;
    }
    if (scrollTarget_ < 0.f) return;
    const uint32_t ws = static_cast<uint32_t>(std::lround(scrollTarget_));
    scrollTarget_ = -1.f;
    if (ov_.open) ov_.camera = static_cast<float>(ws);
    else if (drag_.zoomed) drag_.camera = static_cast<float>(ws);
    host.camera(static_cast<float>(ws), scrollZoom_);
    host.activateWorkspace(ws);
    scrollZoom_ = 1.f;
    gestureActive_ = false;
    skiaBarSync();
}

bool Interface::scrollTimer(ms_handle t) {
    if (t != scrollSnapTimer_ || !t) return false;
    scrollSnap();
    return true;
}

}  // namespace stillwater::iface
