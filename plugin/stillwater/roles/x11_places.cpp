// X11 windows know where they are, and go where their app wants them.
//
// An X11 app counts in places on the screen: it asks where its window is, and opens its menus, its panels and its other
// windows at places worked out from that. Wayland tells nobody where a window is, so xwayland-satellite has every window
// at its output's corner (0, 0) and drops what an app asks. Zoom's menus then came up as far from their button as the
// window was from the corner, and its panels wherever new windows go. Here that is put right, with satellite as it is:
//  - Told: each window's X place is set to where it really is (X11Clients::put, past satellite), after every move, and again
//    whenever satellite has put it back into the corner, as it does at each configure (xPlaces; the server tells us).
//  - Pop-ups: satellite still takes the window to be at the corner, so what it passes on is a place on the screen; the
//    core draws it there (host.windowPopupsAt). The same call ends the configure at each change of focus: a click on a
//    menu's button would have moved the window into the corner just before the app asks where it is.
//  - Asked: the place and the size an app asked for as it opened a window (X11Clients::Top::asked) are where one that floats
//    opens (xAskOf: freeDefault, float_containers, and host.windowFloatAt for dialogs and windows of one size).
//  - In full UI mode an X11 app's windows go onto a floating workspace (xFloats; input.conf `x11_floating`, on): tiled,
//    nothing could be where it asked. Not a game (it has a workspace of its own), nor where a rule sends it.
// Not there: an app that moves a window that is already shown. Satellite takes that request and tells nobody.
// Test: scripts/probe/x11_places.sh.
#include "interface.hpp"

#include "glue/x11_clients.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

namespace stillwater::iface {

bool isWindowServer(uint32_t pid);  // glue/x11_glue.cpp

namespace {
constexpr int kMaxTries = 12;  // events a window is looked for at
constexpr int kMostPuts = 40;  // of one window in a second: whoever fights over it wins then
int px(double v) { return int(std::lround(v)); }
}  // namespace

X11Clients &Interface::xServer() {
    if (!x11_) {
        const char *display = std::getenv("DISPLAY");  // the core set it for satellite
        x11_ = std::make_unique<X11Clients>(display ? display : "");
    }
    return *x11_;
}

// satellite runs X at the outputs' largest scale.
double Interface::xScale() const {
    double s = 1;
    for (const OutputInfo &o : world.outputs) s = std::max(s, o.scale);
    return s;
}

// Where satellite has an output's corner, until it has shown it.
std::pair<int, int> Interface::xHome(uint32_t output) const {
    int x = 0, y = 0, lx = 0, ly = 0;
    for (const OutputInfo &o : world.outputs) {
        lx = std::min(lx, o.rect.x), ly = std::min(ly, o.rect.y);
        if (o.id == output) x = o.rect.x, y = o.rect.y;
    }
    return {x - lx, y - ly};
}

// What is left of the main monitor begins there (the on-screen keyboard at its left or top).
std::pair<int, int> Interface::xCorner(uint32_t output) const {
#ifdef MYSHELL_HAVE_SKIA
    if (!output) return osk_.corner();
#endif
    return {0, 0};
}

// Mark of a window on its X window: this core's (ids begin anew with the next one).
uint64_t Interface::xMark(uint64_t id) const { return uint64_t(host.corePid()) << 32 | (id & 0xffffffffu); }

void Interface::xKnow(uint32_t what, const Window &w) {
    if (what == MS_REMOVED) {
        xTops_.erase(w.id);
        xTopTries_.erase(w.id);
        xAsks_.erase(w.id);
        return;
    }
    if (!host.canPlaceX11() || xTops_.count(w.id) || w.appId.empty() || !(xPids_.count(w.id) || isWindowServer(w.pid))) return;
    int &tries = xTopTries_[w.id];
    if (tries >= kMaxTries) return;
    ++tries;
    std::set<uint32_t> taken;
    for (const auto &[id, t] : xTops_) taken.insert(t.xid);
    const double s = xScale();
    const int matchW = w.mapped() ? px(w.rect.w * s) : 0;
    const int matchH = w.mapped() ? px(w.rect.h * s) : 0;
    const uint32_t xid = xServer().topFor(w.appId, w.title, xMark(w.id), taken, matchW, matchH);
    const X11Clients::Top *t = xid ? x11_->top(xid) : nullptr;
    if (!t) return;
    XTop &kt = xTops_[w.id];
    kt.xid = xid;
    kt.lastW = t->w, kt.lastH = t->h, kt.sizeInit = true;
    if (what == MS_ADDED && w.mapped()) return;  // already open before this plugin load (reload replay)
    XAsk a;
    a.w = px(t->askW / s), a.h = px(t->askH / s);
    if (t->asked) {
        const auto [hx, hy] = xHome(0);
        const auto [cx, cy] = xCorner(0);
        const int x = px((t->asked->first - hx) / s), y = px((t->asked->second - hy) / s);
        const ms_rect whole = world.outputs.empty() ? world.output.rect : world.outputs.front().rect;
        if (x > -a.w && y > -a.h && x < whole.w && y < whole.h) a.placed = true, a.x = x - cx, a.y = y - cy;  // (else on another monitor)
    }
    xAsks_[w.id] = a;
    if (a.placed && w.floating()) xFloatAt(w);
    else if (!w.floating() && what != MS_ADDED) {
        // xKnow missed on MS_ADDED: if this window is on a floating workspace and still awaiting its initial size/place, apply what the app asked.
        const uint32_t ws = tiledWorkspaceOf(w.id);
        if (ws != kNoWorkspace && floatsOn(ws) && (!w.mapped() || freeNatural_.count(w.id))) {
            if (freeNatural_.erase(w.id) || freeRects_.count(w.id)) {
                freeRects_[w.id] = xAsks_[w.id].put = freeDefault(tiles_[ws], w.id);
                xAsks_[w.id].bar = decorated(w);
                layoutWorkspace(ws);
            }
        }
    }
    host.debug("x11: window " + std::to_string(w.id) + " (" + w.appId + ") is " + std::to_string(xid) + ", asked for " + std::to_string(a.w) + "x" +
               std::to_string(a.h) + (a.placed ? " at " + std::to_string(a.x) + ", " + std::to_string(a.y) : ""));
}

// Where and how large (its content) window `id` opens if that is up to its app, wholly on the screen. h, w: 0 if it didn't say.
std::optional<ms_rect> Interface::xAskOf(uint64_t id, bool place) const {
    const auto it = xAsks_.find(id);
    if (it == xAsks_.end() || (place && !it->second.placed)) return std::nullopt;
    const XAsk &a = it->second;
    const ms_rect u = tileArea();
    ms_rect r{a.x, a.y, std::min(a.w, u.w), std::min(a.h, u.h)};
    r.x = std::clamp(r.x, u.x, u.x + u.w - r.w);
    r.y = std::clamp(r.y, u.y, u.y + u.h - r.h);
    return r;
}

// A dialog, or a window of one size: the core places those.
void Interface::xFloatAt(const Window &w) {
    if (const auto r = xAskOf(w.id, true); r && !w.output && !pips_.count(w.id)) host.windowFloatAt(w.id, r->x, r->y);
}

// The word that a window has a title bar of ours comes after it was placed: again then, with room for that, if it is where
// it was put.
void Interface::xBarCame(const Window &w) {
    const auto it = xAsks_.find(w.id);
    if (it == xAsks_.end() || it->second.bar == decorated(w)) return;
    XAsk &a = it->second;
    a.bar = decorated(w);
    if (w.floating()) {
        const int least = tileArea().y - decorationOuter({0, 0, 0, 0}).y;  // the bar on the screen too
        if (const auto r = xAskOf(w.id, true); r && a.bar && !w.output && !pips_.count(w.id) && r->y < least) host.windowFloatAt(w.id, r->x, least);
        return;
    }
    const uint32_t ws = tiledWorkspaceOf(w.id);
    const auto f = freeRects_.find(w.id);
    if (ws == kNoWorkspace || !floatsOn(ws) || f == freeRects_.end()) return;
    const ms_rect &r = f->second, &p = a.put;
    if (r.x != p.x || r.y != p.y || r.w != p.w || r.h != p.h) return;  // moved since
    f->second = a.put = freeDefault(tiles_[ws], w.id);
    layoutWorkspace(ws);
}

// Where it is, in its workspace or on its output. A workspace that isn't in view: as if it were.
std::optional<ms_rect> Interface::xSpot(const Window &w) {
    if (!w.mapped() || w.minimized()) return std::nullopt;
    if ((drag_.phase != Drag::Idle && drag_.win == w.id) || freeGrab_.win == w.id || pipMove_ == w.id || pipResize_ == w.id) return std::nullopt;  // when it has landed
    return pips_.count(w.id) ? pipRectNow(w) : w.rect;
}

// After every hook, and whenever the X server said something.
void Interface::xPlaces() {
    if (xTops_.empty()) return;
    x11_->pump();
    if (const int fd = x11_->fd(); fd != xWatchFd_) {
        if (xWatch_) host.fdUnwatch(xWatch_);
        xWatch_ = fd >= 0 ? host.fdWatch(fd) : 0;
        xWatchFd_ = fd;
    }
    const double s = xScale();
    const auto now = std::chrono::steady_clock::now();
    for (auto it = xTops_.begin(); it != xTops_.end();) {
        XTop &k = it->second;
        const uint64_t id = it->first;
        const X11Clients::Top *t = x11_->top(k.xid);
        const auto w = world.windows.find(id);
        if (!t || w == world.windows.end()) {  // satellite or Xwayland went
            if (w != world.windows.end() && k.told) host.windowPopupsAt(id, false, 0, 0);
            xTopTries_[id] = 0;
            it = xTops_.erase(it);
            continue;
        }
        ++it;
        xBarCame(w->second);
        // An app resizing its own window (or raising WM_NORMAL_HINTS PMinSize) on a floating workspace: follow its new size.
        const Window &win = w->second;
        const uint32_t ws = tiledWorkspaceOf(id);
        auto f = freeRects_.find(id);
        const bool canResize = ws != kNoWorkspace && floatsOn(ws) && f != freeRects_.end() && !win.minimized() && !covers(win) && !win.floating() &&
                               !pips_.count(id) && freeGrab_.win != id && drag_.win != id && !inMotion(id) && now >= k.resizeHold;
        if (!k.sizeInit) {
            if (now >= k.resizeHold) k.lastW = t->w, k.lastH = t->h, k.sizeInit = true;
        } else if (canResize) {
            const ms_rect a = tileArea();
            const ms_rect cur = decorated(win) ? decorationContent(f->second) : f->second;
            int wantW = 0, wantH = 0;
            const char *why = nullptr;
            if (t->w != k.lastW || t->h != k.lastH) {
                k.lastW = t->w, k.lastH = t->h;
                const int lw = px(t->w / s), lh = px(t->h / s);
                if (lw > 1 && lh > 1 && (std::abs(lw - cur.w) > 2 || std::abs(lh - cur.h) > 2)) {
                    wantW = lw, wantH = lh, why = "configure";
                }
            }
            if (!wantW && (t->minW > 1 || t->minH > 1)) {
                const int mlw = px(t->minW / s), mlh = px(t->minH / s);
                if (mlw > cur.w + 2 || mlh > cur.h + 2) {
                    wantW = std::max(cur.w, mlw), wantH = std::max(cur.h, mlh), why = "min_size";
                }
            }
            if (why && a.w > 0 && a.h > 0) {
                ms_rect want{cur.x, cur.y, wantW, wantH};
                ms_rect outer = decorated(win) ? decorationOuter(want) : want;
                outer.w = std::min(a.w, std::max(1, outer.w));
                outer.h = std::min(a.h, std::max(1, outer.h));
                outer.x = std::clamp(f->second.x, a.x, a.x + std::max(0, a.w - outer.w));
                outer.y = std::clamp(f->second.y, a.y, a.y + std::max(0, a.h - outer.h));
                k.lastW = px((decorated(win) ? decorationContent(outer).w : outer.w) * s);
                k.lastH = px((decorated(win) ? decorationContent(outer).h : outer.h) * s);
                if (outer.x != f->second.x || outer.y != f->second.y || outer.w != f->second.w || outer.h != f->second.h) {
                    freeNatural_.erase(id);
                    f->second = outer;
                    k.resizeHold = now + std::chrono::milliseconds(300);
                    host.info("x11: window " + std::to_string(id) + " (" + win.appId + ") resized by " + why + " to " + std::to_string(wantW) + "x" + std::to_string(wantH));
                    layoutWorkspace(ws);
                }
            }
        }
        const auto spot = xSpot(w->second);
        if (!spot) continue;
        const auto [cx, cy] = xCorner(w->second.output);
        const int x = spot->x + cx, y = spot->y + cy;
        const auto [gx, gy] = t->homeKnown ? std::pair{t->homeX, t->homeY} : xHome(w->second.output);
        const int tx = gx + px(x * s), ty = gy + px(y * s);
        if (!k.told || k.x != x || k.y != y) {
            host.windowPopupsAt(id, true, x, y);
            k.told = true, k.x = x, k.y = y;
        }
        if (t->x == tx && t->y == ty) continue;
        if (now - k.since > std::chrono::seconds(1)) k.since = now, k.puts = 0;
        if (++k.puts > kMostPuts) continue;
        x11_->put(k.xid, tx, ty, xMark(id));
    }
}

bool Interface::xFdReady(ms_handle watch) {
    if (!watch || watch != xWatch_) return false;
    quiet_ = true;
    return true;  // xPlaces, as this hook ends
}

// Full UI mode: this window's workspace is to be one whose windows float.
bool Interface::xFloats(const Window &w) const {
    const auto on = settings_.input.find("x11_floating");
    return freeMode() && (on == settings_.input.end() || on->second != "0") && (xPids_.count(w.id) || isWindowServer(w.pid));
}

// The workspace a new one of these goes to, `target` being where any other would: that one if it floats, or is empty and
// may; else where its app floats already; else a new one after it. `inserted`: that.
uint32_t Interface::xWorkspace(const Window &w, uint32_t target, bool &inserted) {
    const uint32_t count = wsCount();
    auto takes = [&](uint32_t ws) { return ws >= 1 && ws < count && floatsOn(ws) && roomOn(ws, w.id) && !reservedAgainst(ws, 0); };
    if (takes(target)) return target;
    if (target >= 1 && target < count && arrangeable(target) && !fixedOf(target) && tileTree(target).empty()) {
        tiles_[target].setFloats(true);
        return target;
    }
    for (const uint64_t id : focusOrder_) {
        const auto o = world.windows.find(id);
        if (o == world.windows.end() || id == w.id || o->second.output || (o->second.pid != w.pid && o->second.appId != w.appId)) continue;
        if (const uint32_t ws = tiledWorkspaceOf(id); ws != kNoWorkspace && takes(ws)) return ws;
    }
    uint32_t at = target + 1;
    if (!insertWorkspace(at)) return target;
    tiles_[at].setFloats(true);
    inserted = true;
    return at;
}

// msg plugin x11
std::string Interface::xMsg() const {
    std::ostringstream s;
    for (const auto &[id, k] : xTops_) {
        const auto w = world.windows.find(id);
        const X11Clients::Top *t = x11_ ? x11_->top(k.xid) : nullptr;
        if (w == world.windows.end() || !t) continue;
        const ms_rect r = w->second.rect;
        s << id << ' ' << w->second.appId << " ws " << w->second.workspace << " box " << r.x << ' ' << r.y << ' ' << r.w << ' ' << r.h << " x11 " << k.xid << " at " << t->x << ' ' << t->y << " home " << t->homeX << ' ' << t->homeY << (t->homeKnown ? "" : "?");
        if (const auto a = xAsks_.find(id); a != xAsks_.end()) {
            s << " asked " << a->second.w << 'x' << a->second.h;
            if (a->second.placed) s << " at " << a->second.x << ' ' << a->second.y;
        }
        s << (floatsOn(tiledWorkspaceOf(id)) ? " floats" : "") << " title " << w->second.title << '\n';
    }
    return s.str();
}

}  // namespace stillwater::iface
