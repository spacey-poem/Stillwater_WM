// Three-finger touchpad swipes (the original's Seat::onSwipe*), the plugin's
// so they can be turned off or turned round. A 3-finger swipe is always
// taken (never half-forwarded to the client); others go to the client.
//  - It picks an axis once it has travelled 10 px, and gets all it
//    travelled so far: along the workspace strip (down the column, across
//    the top bar's row) or across it.
//  - Across: toward the overview (up for top bar, down for bottom bar,
//    right for left bar, left for right bar)
//    opens it, the zoom following the fingers, back closes it
//    (roles/overview.cpp's overviewSwipe*: lifted, it runs on to the end it
//    was thrown at, else the nearer); away from it
//    the shell's launcher follows (EVENT:APPS_SWIPE begin/move/end, the
//    sidebar's sideways px, negative opens). Not over a fullscreen window.
//  - Along: switching workspaces, the camera following the fingers (in
//    the overview, zoomed out); off with kWorkspaceSwipe.
//  - Over a fullscreen window none of that: the swipe is still taken (the
//    app never sees it), and one swipe down (kFullscreenExitPx) takes the
//    window out of fullscreen, once per swipe. The app is asked as for
//    XF86FullScreen; one that ignores unset_fullscreen stays as it is.
//  - The end and a cancel are one: libinput reports a plain lift as
//    cancelled often enough that it can't mean "never mind". The overview
//    runs on to whichever way the fingers last headed (a flick back
//    cancels it at once); the camera always settles on a workspace.

#include "interface.hpp"
#include "shell_ui/launcher/start_panel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace stillwater::iface {

namespace {
constexpr double kAxisLockPx = 10.0;
constexpr double kOverviewTravelPx = 400.0;  // finger px from shut to open (sensitivity applied)
constexpr double kLauncherTravelPx = 300.0;  // finger px from shut to open (sensitivity applied)
float launcherProgress(float start, double travel) {
    return std::clamp(start - static_cast<float>(travel / kLauncherTravelPx), 0.f, 1.f);
}
constexpr bool kWorkspaceSwipe = true;       // along the strip: workspaces
constexpr double kFullscreenExitPx = 150.0;  // down this far (sensitivity applied) leaves fullscreen

std::string appsSwipe(const char *phase, double px) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "EVENT:APPS_SWIPE %s %.2f", phase, px);
    return buf;
}
}  // namespace

double Interface::swipeSensitivity() const {
    auto it = settings_.input.find("touchpad_swipe");
    const double speed = it == settings_.input.end() ? 1.0 : std::strtod(it->second.c_str(), nullptr);
    return 1.6 * 2.0 * speed;  // the Settings app's swipe speed, as the original
}

bool Interface::onGesture(const ms_gesture &g) {
    kbdActivity();
    if (g.kind == MS_GESTURE_EDGE) return barTouchDrag(g);
    if (g.kind == MS_GESTURE_PINCH) return shotPinch(g);
    if (g.kind != MS_GESTURE_SWIPE) return false;
    if (g.phase == MS_GESTURE_BEGIN) {
        if (g.fingers != 3 && g.fingers != 4) return false;  // four fingers act as three
        swipe_ = Swipe{};
        swipe_.active = true;
        swipe_.fullscreen = fullscreenShown() && !overviewShown();
        swipe_.startWs = std::clamp(static_cast<int>(std::lround(cameraPos_)), 0, world.workspaces.count ? static_cast<int>(world.workspaces.count) - 1 : 0);
        gestureActive_ = true;
        skiaBarSync();
        return true;
    }
    if (!swipe_.active) return false;
    if (swipe_.fullscreen) {
        if (g.phase == MS_GESTURE_UPDATE) fullscreenSwipeUpdate(g.dx, g.dy);
        else {
            swipe_ = Swipe{};
            gestureActive_ = false;
            skiaBarSync();
        }
        return true;
    }
    if (g.phase == MS_GESTURE_UPDATE) swipeUpdate(g.dx, g.dy);
    else swipeEnd();
    return true;
}

void Interface::fullscreenSwipeUpdate(double dx, double dy) {
    swipe_.acc[0] += dx;
    swipe_.acc[1] += dy;
    if (swipe_.exited) return;
    const double down = swipe_.acc[1];
    if (down <= std::abs(swipe_.acc[0]) || down * swipeSensitivity() < kFullscreenExitPx) return;
    swipe_.exited = true;
    // The focused one if it's fullscreen, else every fullscreen window on screen.
    if (const Window *f = world.focused(); f && f->fullscreen() && (f->workspace == world.workspaces.active || pipMatches(*f))) {
        host.setFullscreen(f->id, false);
        return;
    }
    for (auto &[id, w] : world.windows)
        if (w.mapped() && w.fullscreen() && (w.workspace == world.workspaces.active || pipMatches(w))) host.setFullscreen(id, false);
}

void Interface::swipeUpdate(double dx, double dy) {
    if (fullscreenShown()) return;
    const StripAxis ax = axis();
    const bool row = ax.row;
    const bool bottom = bottomBarLayout();
    const bool left = sideBarEdge() == 1;
    // Toward opening the overview (away from the launcher): across the strip,
    // up for a top bar, down for a bottom bar, right for a left bar, left for a right bar.
    auto toward = [row, bottom, left](double x, double y) {
        if (row) return bottom ? y : -y;
        return left ? x : -x;
    };
    const double sens = swipeSensitivity();
    swipe_.acc[0] += dx;
    swipe_.acc[1] += dy;
    swipe_.towardX = toward(1, 0) * sens, swipe_.towardY = toward(0, 1) * sens;
    if (!swipe_.locked) {
        if (std::hypot(swipe_.acc[0], swipe_.acc[1]) < kAxisLockPx) return;
        swipe_.locked = true;
        const bool vertical = std::abs(swipe_.acc[1]) >= std::abs(swipe_.acc[0]);
        swipe_.along = row ? !vertical : vertical;
        const bool fullscreen = fullscreenShown();
        const double t = toward(swipe_.acc[0], swipe_.acc[1]);
        const bool overview = overviewShown();
        const bool plugin = ext_ && ext_->barPopout() == "launcher";
        const bool launcherOpen = plugin || (skiaStart_ && skiaStart_->isOpen());
        if (!swipe_.along && !fullscreen && (overview || (t > 0 && !launcherOpen))) {
            swipe_.overview = true;
            swipe_.start = overview ? 1.f : 0.f;
            swipe_.travel = t * sens;
            swipe_.heading = t;
            if (ownsOverview_) {
                overviewSwipeBegin();
                overviewSwipeMove(t * sens);
            } else {
                host.overviewScrub(swipe_.start + static_cast<float>(swipe_.travel / kOverviewTravelPx), false);
            }
            return;
        }
        if (!swipe_.along && !overview && !fullscreen) {
            swipe_.launcher = true;
            swipe_.travel = t * sens;
            // One the bar's plugin draws opens or closes at once: its sheet has no way to follow the fingers.
            if (plugin || (!launcherOpen && barPluginDraws("launcher"))) {
                swipe_.pluginLauncher = true;
                if (plugin == (t > 0)) barPluginPopout("start", false);
                return;
            }
            if (skiaStart_) {
                swipe_.start = launcherOpen ? 1.f : 0.f;
                swipe_.heading = t;
                if (!launcherOpen) skiaOpenStartBySwipe();
                skiaStart_->scrub(launcherProgress(swipe_.start, swipe_.travel));
            } else broadcast(appsSwipe("begin", t * sens));
            return;
        }
        if (fullscreen) return;
        // Along the strip (or a cross swipe nothing takes): its part along.
        dx = swipe_.acc[0];
        dy = swipe_.acc[1];
    }
    if (swipe_.overview) {
        const double d = toward(dx, dy);
        swipe_.travel += d * sens;
        if (d != 0) swipe_.heading = d;
        if (ownsOverview_) overviewSwipeMove(d * sens);
        else host.overviewScrub(swipe_.start + static_cast<float>(swipe_.travel / kOverviewTravelPx), false);
        return;
    }
    if (swipe_.pluginLauncher) return;
    if (swipe_.launcher) {
        const double d = toward(dx, dy);
        swipe_.travel += d * sens;
        if (skiaStart_) {
            if (d != 0) swipe_.heading = d;
            skiaStart_->scrub(launcherProgress(swipe_.start, swipe_.travel));
            skiaBarSync();
        } else broadcast(appsSwipe("move", toward(dx, dy) * sens));
        return;
    }
    if (!kWorkspaceSwipe || fullscreenShown()) return;
    // The content follows the fingers (SCROLL's free camera, settled at the end).
    swipe_.scrolled = true;
    scrollBy(-ax.along(dx, dy) * sens);
}

void Interface::swipeEnd() {
    gestureActive_ = false;
    const Swipe s = swipe_;
    swipe_ = Swipe{};
    if (s.overview) {
        if (ownsOverview_) overviewSwipeEnd();
        else host.overviewScrub(s.heading > 0 ? 1.f : 0.f, true);
        skiaBarSync();
        return;
    }
    if (s.pluginLauncher) return;
    if (s.launcher) {
        if (!skiaStart_) {
            broadcast(appsSwipe("end", 0.0));
            skiaBarSync();
            return;
        }
        // The Skia launcher settles from where the fingers left it: past halfway, or
        // flicked on toward opening (heading < 0), it opens; else it shuts.
        const float p = launcherProgress(s.start, s.travel);
        const bool open = p >= 0.5f || (p > 0.15f && s.heading < 0);
        skiaStart_->scrubEnd(open);
        skiaBarSync();
        return;
    }
    // On a workspace now, not left between two.
    if (s.scrolled) {
        scrollSnap();
    }
    skiaBarSync();
}

}  // namespace stillwater::iface
