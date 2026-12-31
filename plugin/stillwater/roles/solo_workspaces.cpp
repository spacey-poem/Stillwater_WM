// The workspaces of maximized and full-screen windows: one each, near the strip's end:
//    home | dynamic ... | numbered ... | maximized and full screen ... | the game workspace
//  - They are `soloShown_` workspaces between the numbered ones and the game workspace (roles/fixed_workspaces.cpp
//    has the arithmetic: firstFixed, fixedOf, fixedIndex, isSolo). The newest is the last of them.
//  - A tiled window that is maximized or goes full screen moves there from wherever it was, alone on its workspace
//    or not, the view with it; one that opens so opens there. Going from one to the other it stays. Not: a game on
//    the game workspace, a floating window, a PiP, one on an extra monitor (it covers that monitor).
//  - Nothing else goes there (roomOn, dragTarget).
//  - Back to an ordinary window it leaves, and the view follows it (soloBack):
//      nothing there moved       into the very tile it had;
//      others rearranged, gone   onto that workspace, placed as a new window would be;
//      another window added, or no room    onto a workspace of its own beside it.
//    Alone there, its workspace went meanwhile: a new one in its place (a numbered one: shown again). Windows that
//    were there together (RestorePoint::with) are none "added": two maximized one after the other, or one of them
//    minimized, come back to one workspace in any order.
//  - One that opened maximized comes back to where it would have opened.
//  - On the way there and back it is on the screen itself, over the other windows, on the camera's own curve: straight
//    from its tile to its place while the strip goes by under it (soloFly). Nothing here says where it starts or how it
//    gets from one space to the other: whatever changes its space or workspace stays where it is seen, the core's one
//    rule for it (Wm::keep_spot), so only where it is to be is ever said. One that is out of sight doesn't fly: it is
//    there when the camera comes.
//  - Super+Shift+N on one says where it is to come back to; it stays where it is.
//  - Left empty, it goes; the view to the window used last (cleanupWorkspaces).

#include "interface.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace stillwater::iface {

namespace {
constexpr uint32_t kFlightMs = 1200;  // the springs have long landed (docs/modes.md)

bool has(const std::vector<uint64_t> &v, uint64_t id) { return std::find(v.begin(), v.end(), id) != v.end(); }
}  // namespace

uint32_t Interface::firstSolo() const {
    const auto last = std::count_if(fixedShown_.begin(), fixedShown_.end(), [](uint32_t n) { return n > kFixedCount; });  // the game's, the agent's
    return firstFixed() + static_cast<uint32_t>(fixedShown_.size() - last);
}

bool Interface::isSolo(uint32_t ws) const {
    const uint32_t first = firstSolo();
    return ws != kNoWorkspace && ws >= first && ws < first + soloShown_;
}

uint32_t Interface::insertSolo() {
    const uint32_t at = firstSolo() + soloShown_;
    if (at == 0 || !insertWorkspaceAt(at)) return kNoWorkspace;
    ++soloShown_;
    windowsChanged();
    return at;
}

uint32_t Interface::insertFor(const Window &w) {
    if (covers(w) && tiles(w)) return insertSolo();
    uint32_t at = firstFixed();
    if (!insertWorkspace(at)) return kNoWorkspace;
    if (xFloats(w)) tiles_[at].setFloats(true);
    return at;
}

// The windows that belong together on `ws`: those there, and those that left it and may come back.
std::vector<uint64_t> Interface::familyOf(uint32_t ws, uint64_t but) const {
    std::vector<uint64_t> out;
    if (auto t = tiles_.find(ws); t != tiles_.end()) out = t->second.windows();
    for (auto *points : {&restorePoints_, &maximizeOrigins_, &agentFrom_})
        for (auto &[id, p] : *points)
            if (!p.gone && p.ws == ws) {
                out.push_back(id);
                out.insert(out.end(), p.with.begin(), p.with.end());
            }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    std::erase(out, but);
    return out;
}

// Out of `ws`'s tiles, with its way back.
RestorePoint Interface::leaveTiles(uint32_t ws, uint64_t id) {
    RestorePoint p;
    p.ws = ws;
    p.fixed = fixedOf(ws);
    p.alone = tiles_[ws].count() == 1;
    p.with = familyOf(ws, id);
    p.floats = tiles_[ws].floats();
    tiles_[ws].remove(id, &p.before);
    p.generation = tiles_[ws].generation();
    return p;
}

// `p`'s workspace had gone and is there again, at `at`: the others that were there come back into it, not each to
// one of their own. (Called right after the insert, which moved their index one along.)
void Interface::rejoin(uint64_t id, const RestorePoint &p, uint32_t at) {
    for (auto *points : {&restorePoints_, &maximizeOrigins_, &agentFrom_})
        for (auto &[other, o] : *points)
            if (o.gone && !o.fixed && o.ws == p.ws + 1 && (has(o.with, id) || has(p.with, other))) {
                o.ws = at;
                o.gone = false;
                o.together = true;
            }
}

// The tiles there now are those `before` had without `id`, each where it was (to a pixel of rounding).
bool Interface::sameWithout(const TileTree &t, Lanes before, uint64_t id) const {
    if (!before.contains(id)) return false;
    const tiling::Space s = mainSpace();
    if (s.area.w <= 0) return false;
    before.remove(id, s);
    if (before.count() != t.count()) return false;
    const TileRects was = before.layout(s);
    for (auto &[win, r] : t.lanes().layout(s)) {
        const auto o = std::find_if(was.begin(), was.end(), [w = win](const auto &e) { return e.first == w; });
        if (o == was.end()) return false;
        const ms_rect &b = o->second;
        if (std::max({std::abs(b.x - r.x), std::abs(b.y - r.y), std::abs(b.w - r.w), std::abs(b.h - r.h)}) > 1) return false;
    }
    return true;
}

// Into the tiles of the workspace it came from (it is in no tree now): that workspace, or one of its own.
// kNoWorkspace: no more workspaces.
uint32_t Interface::soloBack(uint64_t id) {
    uint32_t at = kNoWorkspace;
    if (auto it = maximizeOrigins_.find(id); it != maximizeOrigins_.end()) {
        const RestorePoint p = it->second;
        maximizeOrigins_.erase(it);
        if (p.fixed) at = ensureFixed(p.fixed);
        else if (!p.gone) at = p.ws >= 1 && p.ws < firstFixed() ? p.ws : kNoWorkspace;
        else if (uint32_t in = std::max<uint32_t>(1, p.ws); insertWorkspace(in)) {
            at = in;
            tiles_[at].setFloats(p.floats && freeMode());
            rejoin(id, p, at);
        }
        if (at != kNoWorkspace) {
            TileTree &t = tileTree(at);
            if (t.floats()) {  // it takes nobody's place: where it was (freeRects_)
                t.addWindow(id);
                return at;
            }
            const std::vector<uint64_t> there = t.windows();
            const bool added = std::any_of(there.begin(), there.end(), [&](uint64_t o) { return !has(p.with, o); });
            if (!added) {
                if (!p.before.empty() && sameWithout(t, p.before[0], id) && t.take(id, p.before[0])) return at;
                if (roomOn(at, id)) {
                    t.addWindow(id);
                    return at;
                }
            }
        }
    }
    // One of its own: beside the one it came from, else at the dynamic ones' end.
    at = at == kNoWorkspace ? firstFixed() : at + 1;
    if (!insertWorkspace(at)) return kNoWorkspace;
    if (const auto w = world.windows.find(id); w != world.windows.end() && xFloats(w->second)) tiles_[at].setFloats(true);
    tileTree(at).addWindow(id);
    return at;
}

// It is on its way to `to`: what the core said before it heard names the workspace it left (soloSettle).
void Interface::soloSend(const Window &w, uint32_t to) {
    soloMoves_[w.id] = {w.workspace, workspaceUid(to), std::chrono::steady_clock::now() + std::chrono::seconds(1)};
    host.moveToWorkspace(w.id, to);
}

// An event of a moved window from before the core had moved it would take it out of its new tiles: the world here says
// where it is going until the core does. (The interface in a process of its own; for a second at most.)
void Interface::soloSettle(uint32_t what, const Window &w) {
    const auto it = soloMoves_.find(w.id);
    if (it == soloMoves_.end()) return;
    const auto [was, uid, until] = it->second;
    syncWorkspaceUids();
    const auto at = std::find(wsUids_.begin(), wsUids_.end(), uid);
    if (what == MS_REMOVED || w.minimized() || w.output || w.workspace != was || at == wsUids_.end() || std::chrono::steady_clock::now() > until) {
        soloMoves_.erase(it);
        return;
    }
    if (const auto m = world.windows.find(w.id); m != world.windows.end()) m->second.workspace = static_cast<uint32_t>(at - wsUids_.begin());
}

// ---- the way there and back ----

// Seen on the main screen at 1:1, not opening, in the tray or in the hand. (Its workspace mostly in view, or it is flying.)
bool Interface::soloMayFly(const Window &w) const {
    const uint32_t ws = tiledWorkspaceOf(w.id);
    if (ws == kNoWorkspace || (!soloFlights_.count(w.id) && std::fabs(cameraPos_ - float(ws)) > 0.5f)) return false;
    return seenMapped_.count(w.id) && !seenMinimized_.count(w.id) && !w.minimized() && !w.output && !inMotion(w.id) && !ov_.open &&
           !viewAimedOut() && !viewZoomedOut() && freeGrab_.win != w.id && layoutBoxes_.count(w.id);
}

// Onto the screen itself, before anything moves it to another workspace, and to its box (layoutBoxes_, laid out just
// now) as the camera's workspace has it. One turned round on its way goes on from where it is.
void Interface::soloFly(const Window &w) {
    // The view goes with this one: what is on its way to elsewhere goes there now, not once it has covered the screen.
    std::vector<uint64_t> others;
    for (auto &[id, f] : soloFlights_)
        if (tiledWorkspaceOf(id) != tiledWorkspaceOf(w.id)) others.push_back(id);
    for (uint64_t id : others) soloLand(id);
    SoloFlight &f = soloFlights_[w.id];
    if (f.timer) host.timerCancel(f.timer);
    f = {host.timerStart(kFlightMs, false), false, false};
    const ms_rect to = windowBox(w);
    host.item(w.surface, Item().screen().rect(to.x, to.y, to.w, to.h).configure(to.w, to.h).z(restZ(w)).curve(MS_CURVE_WORKSPACE));
    applyWindowLook(w);
    applyDecoration(w);
}

// Laid out again while it's on its way.
bool Interface::soloFollow(uint64_t id, const ms_rect &box) {
    const auto f = soloFlights_.find(id);
    const auto w = world.windows.find(id);
    if (f == soloFlights_.end() || w == world.windows.end()) return false;
    f->second.settled = false;
    host.item(w->second.surface, Item().rect(box.x, box.y, box.w, box.h).configure(box.w, box.h).curve(MS_CURVE_WORKSPACE));
    return true;
}

// In its workspace again, at the height it rests at: there already, or it goes on to it from where it is.
void Interface::soloLand(uint64_t id) {
    const auto f = soloFlights_.find(id);
    if (f == soloFlights_.end()) return;
    if (f->second.timer) host.timerCancel(f->second.timer);
    soloFlights_.erase(f);
    const auto it = world.windows.find(id);
    if (it == world.windows.end()) return;
    const Window &w = it->second;
    const ms_rect b = windowBox(w);
    host.item(w.surface, Item().reset(MS_ITEM_SPACE).rect(b.x, b.y, b.w, b.h).configure(b.w, b.h).z(restZ(w)).curve(MS_CURVE_WORKSPACE));
    applyWindowLook(w);
    applyDecoration(w);
}

void Interface::soloLandAll() {
    while (!soloFlights_.empty()) soloLand(soloFlights_.begin()->first);
}

// The view moved or was turned elsewhere.
void Interface::soloFlightsView() {
    std::vector<uint64_t> landed;
    for (auto &[id, f] : soloFlights_) {
        const uint32_t ws = tiledWorkspaceOf(id);
        const bool active = ws == world.workspaces.active;
        f.there = f.there || active;
        const bool camera = !cameraMoving_ && std::fabs(cameraPos_ - float(ws)) < 1e-3f;
        if ((f.there && !active) || viewAimedOut() || (f.settled && camera)) landed.push_back(id);
    }
    for (uint64_t id : landed) soloLand(id);
}

bool Interface::soloFlightSettled(ms_handle item) {
    for (auto &[id, f] : soloFlights_) {
        const auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.surface != item) continue;
        f.settled = true;
        soloFlightsView();
        return true;
    }
    return false;
}

bool Interface::soloFlightTimer(ms_handle t) {
    for (auto &[id, f] : soloFlights_)
        if (t && f.timer == t) {
            f.timer = 0;
            soloLand(id);
            return true;
        }
    return false;
}

bool Interface::soloMoveIn(const Window &w, bool follow, bool out) {
    const uint32_t was = tiledWorkspaceOf(w.id);
    const bool flies = follow && soloMayFly(w);
    if (was == kNoWorkspace) return false;
    if (isSolo(was)) {
        layoutWorkspace(was);
        return true;
    }
    if (!out && ((was == fixedIndex(kGameFixed) && gameTakes(w)) || (was == fixedIndex(kAgentFixed) && agentBars(w.id)))) {  // it has a workspace for that
        maximizeOrigins_.erase(w.id);
        layoutWorkspace(was);
        if (follow) host.activateWorkspace(was);
        return true;
    }
    const uint32_t at = insertSolo();
    if (at == kNoWorkspace) {
        layoutWorkspace(was);
        if (follow) host.activateWorkspace(was);
        return true;
    }
    const uint32_t from = tiledWorkspaceOf(w.id);  // (the insert may have moved it along)
    const RestorePoint p = leaveTiles(from, w.id);
    if (from > 0 && p.fixed <= kFixedCount) maximizeOrigins_[w.id] = p;
    else maximizeOrigins_.erase(w.id);
    layoutWorkspace(from);
    tileTree(at).addWindow(w.id);
    soloSend(w, at);
    layoutWorkspace(at, w.id);
    if (flies) soloFly(w);
    if (follow) {
        host.activateWorkspace(at);
        host.activate(w.id);
    }
    scheduleCleanup();
    return true;
}

void Interface::soloMoveOut(const Window &w) {
    const uint32_t from = tiledWorkspaceOf(w.id);
    if (from == kNoWorkspace) return;
    // Its number is a monitor now (roles/output_workspaces.cpp).
    if (const auto o = maximizeOrigins_.find(w.id); o != maximizeOrigins_.end())
        if (const OutputInfo *m = fixedMonitor(o->second.fixed); m && moveToOutput(w.id, m->id)) {
            host.activate(w.id);
            return;
        }
    const bool flies = soloMayFly(w);
    tiles_[from].remove(w.id);
    const uint32_t to = soloBack(w.id);
    if (to == kNoWorkspace) {  // (32 of them: it stays)
        for (uint32_t ws = firstSolo(); ws < firstSolo() + soloShown_; ++ws)
            if (tiles_[ws].empty() && ws == w.workspace) tileTree(ws).addWindow(w.id), layoutWorkspace(ws);
        return;
    }
    soloSend(w, to);
    layoutWorkspace(to, w.id);
    if (flies) soloFly(w);
    host.activateWorkspace(to);
    host.activate(w.id);
    scheduleCleanup();
}

// Maximized or full screen, or neither, since the last event. True when it has been placed.
bool Interface::soloChanged(const Window &w) {
    const bool was = maximized_.count(w.id) > 0, now = covers(w);
    if (!w.mapped() || was == now) return false;
    const uint32_t ws = tiledWorkspaceOf(w.id);
    if (now) {
        maximized_.insert(w.id);
        // A window gone full screen by itself out of sight doesn't take the view.
        return ws != kNoWorkspace && soloMoveIn(w, w.maximized() || w.focused() || ws == world.workspaces.active);
    }
    maximized_.erase(w.id);
    if (ws == kNoWorkspace) return false;  // back from the tray: placeRestored takes its way back
    if (!isSolo(ws)) {
        maximizeOrigins_.erase(w.id);
        return false;
    }
    soloMoveOut(w);
    return true;
}

// Where a window that opens maximized, or is sent to a number while it is, is to come back to.
void Interface::soloOrigin(uint64_t id, uint32_t ws, uint32_t fixed) {
    RestorePoint p;
    p.fixed = fixed;
    p.gone = ws == kNoWorkspace;
    p.ws = p.gone ? 0 : ws;
    if (!p.gone) p.with = familyOf(ws, id);
    maximizeOrigins_[id] = p;
}

}  // namespace stillwater::iface
