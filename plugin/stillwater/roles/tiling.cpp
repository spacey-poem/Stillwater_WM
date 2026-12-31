// Tiled windows and where new windows go (the original's
// workspace_manager.cpp + roles/lanes.hpp), as item rects:
//  - workspace 0 is the desktop and stays empty: a window opening there
//    gets a fresh workspace right after it;
//  - a workspace with no room (its monitor's limit, or the windows'
//    smallest sizes: roles/capacity.cpp) is full for new
//    windows: the window gets a fresh workspace right after it, which
//    becomes active (the core inserts it without moving anything on screen);
//  - empty workspaces go (never 0, never while on screen: the camera moves
//    off first, the removal follows once it has settled); a minimized
//    window doesn't keep one: it leaves its workspace (parked on 0, where
//    nothing is drawn) with a restore point, and comes back to its slot, or
//    to a new workspace where its own was if it was alone there and that
//    has gone (the original's restoreMinimizedWindow), else as a new one;
//  - workspace 0 never holds a tiled window: one that lands there (a move
//    to it, a restore) is placed as a new one;
//  - each workspace tiles its windows in lanes (roles/lanes.hpp); a maximized
//    or full-screen window covers the screen, alone on a workspace near the
//    strip's end, the camera going there and back with it
//    (roles/solo_workspaces.cpp); floating and minimized windows
//    are out of the tiling (floating ones keep the core's placement);
//  - a window tiled while mapped never turns floating: only dialogs and
//    fixed-size windows float, from the start.
// The numbered (fixed) workspaces sit after all of these and are kept out
// of the dynamic insertions: roles/fixed_workspaces.cpp.
// The new window is placed before its first configure, so it draws at its
// tile's size from its first frame.

#include "interface.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr int kMargin = 5;  // between the tiles and the usable area's edge
}  // namespace

// A window a plugin's rule or call floated stays out (glue/ext_glue.cpp), floating or not yet.
bool Interface::tiles(const Window &w) const { return !w.floating() && !w.minimized() && !pips_.count(w.id) && !extKeepsFloating(w.id); }

uint32_t Interface::tiledWorkspaceOf(uint64_t id) const {
    for (auto &[ws, t] : tiles_)
        if (t.contains(id)) return ws;
    return kNoWorkspace;
}

// The window back in the very tile it left (the original's
// restoreMinimizedWindow, not alone): its workspace still there, its tiles
// untouched since (same generation), with room for it still. Placed in the tree
// only; the caller moves and lays it out.
bool Interface::restoreExact(uint64_t id, const RestorePoint &p) {
    if (p.alone || p.gone || p.together || p.before.empty() || p.ws < 1 || p.ws >= world.workspaces.count) return false;
    auto t = tiles_.find(p.ws);
    if (t == tiles_.end() || t->second.generation() != p.generation) return false;
    return tileTree(p.ws).take(id, p.before[0]);
}

void Interface::tilingWindow(uint32_t what, const Window &w) {
    // A window that has been tiled while mapped stays tiled: nothing but
    // a dialog (floating from the start) or a fixed-size window (floated
    // as it maps) floats. Whatever lifts one out later (a client's move or
    // resize request, a stray binding) is undone: back into its slot. Not one a plugin floated,
    // nor a dialog whose parent came after it was shown (xdg-foreign: Electron, the portals).
    if (what != MS_REMOVED && tiledMapped_.count(w.id) && w.floating() && w.mapped() && !w.parent && !pips_.count(w.id) &&
        !extKeepsFloating(w.id)) {
        host.setFloating(w.id, false);
        return;  // its MS_CHANGED lays it out again
    }
    if (what == MS_REMOVED) {
        wsAssignedChecked_.erase(w.id);
        tiledMapped_.erase(w.id);
        maximized_.erase(w.id);
        maximizeOrigins_.erase(w.id);
        restorePoints_.erase(w.id);
        soloMoves_.erase(w.id);
        freeRects_.erase(w.id);
        freeNatural_.erase(w.id);
    }
    else if (w.mapped() && tiles(w)) tiledMapped_.insert(w.id);
    dialogNote(what, w);  // a dialog's owner (roles/dialogs.cpp); a moved window's dialogs follow
    // An extra monitor's window (or its dialog): its own tree (roles/extra_outputs.cpp).
    if (outputWindow(what, w)) return;
    if (what == MS_REMOVED) {
        const uint32_t ws = tiledWorkspaceOf(w.id);
        if (ws == kNoWorkspace) return;
        tiles_[ws].remove(w.id);
        layoutWorkspace(ws);
        return;
    }
    const uint32_t was = tiledWorkspaceOf(w.id);
    if (what == MS_ADDED && was != kNoWorkspace) {
        layoutWorkspace(was);  // kept across a reload
        return;
    }
    if (what == MS_ADDED && !w.mapped() && tiles(w)) {
        placeNewWindow(w);
        return;
    }
    if (!tiles(w)) {
        if (was != kNoWorkspace) {
            if (w.minimized() && was > 0) {
                // Its way back: where it was in the tree, and the tree as
                // it leaves it (the original's WorkspaceRestorePoint).
                const RestorePoint p = leaveTiles(was, w.id);
                restorePoints_[w.id] = p;
            }
            tiles_[was].remove(w.id);
            layoutWorkspace(was);
            if (w.parent) tiledMapped_.erase(w.id);  // a dialog now: it may float
        }
        if (!w.minimized()) {
            freeRects_.erase(w.id);
            freeNatural_.erase(w.id);
        }
        // Floated with its launch card still out: the card goes (else it
        // lands the window back in the tile it left).
        if (w.floating()) splashAbandon(w.id);
        // A dialog: on its owner's workspace (its parent's, its app's window's), before it
        // is shown; one tiled before its parent was known goes back over it (roles/dialogs.cpp).
        placeDialog(what, w, was);
        // Back to the core's own placement (a floating window's spot);
        // a PiP window's is its role's; a minimizing one's is its flight's
        // until it lands (window_motion.cpp). One a plugin floated keeps the
        // place its rule or set-geometry gave it (once out of the tiles).
        if (!pips_.count(w.id) && !inMotion(w.id) && !(extKeepsFloating(w.id) && was == kNoWorkspace))
            host.item(w.surface, Item().reset(MS_ITEM_RECT | MS_ITEM_CONFIGURE));
        return;
    }
    if (soloChanged(w)) return;
    // Back from the tray, or on workspace 0 (the home workspace never
    // tiles anything): placed by its restore point, else as a new window.
    if (w.mapped() && (w.workspace == 0 || (was == kNoWorkspace && restorePoints_.count(w.id)))) {
        if (was != kNoWorkspace) {
            tiles_[was].remove(w.id);
            layoutWorkspace(was);
        }
        placeRestored(w);
        return;
    }
    if (was != w.workspace) {
        if (was != kNoWorkspace) {
            tiles_[was].remove(w.id);
            layoutWorkspace(was);
        }
        tileTree(w.workspace).addWindow(w.id);
    }
    if (!w.appId.empty() && !wsAssignedChecked_.count(w.id) && !agentBars(w.id)) {
        wsAssignedChecked_.insert(w.id);
        if (gameTakes(w)) {
            if (tiledWorkspaceOf(w.id) != fixedIndex(kGameFixed)) gameMoveIn(w, tiledWorkspaceOf(w.id) == world.workspaces.active);
            return;
        }
        if (const auto *rule = matchWorkspaceAssignment(w)) {
            const bool holds = !(rule->firstOnly && hasOtherAssignedMatch(*rule, w.id));
            if (holds && isSolo(tiledWorkspaceOf(w.id))) {  // its number once it is an ordinary window
                soloOrigin(w.id, fixedIndex(rule->workspace), rule->workspace);
            } else if (holds) {
                if (const OutputInfo *o = fixedMonitor(rule->workspace); o && moveToOutput(w.id, o->id)) return;
                const uint32_t cur = tiledWorkspaceOf(w.id);
                const uint32_t at = ensureFixed(rule->workspace);
                if (at != kNoWorkspace && at != cur &&
                    roomOn(at, w.id)) {
                    const bool wasActive = cur == world.workspaces.active;
                    if (cur != kNoWorkspace) {
                        tiles_[cur].remove(w.id);
                        layoutWorkspace(cur);
                    }
                    tileTree(at).addWindow(w.id);
                    host.moveToWorkspace(w.id, at);
                    layoutWorkspace(at, w.id);
                    if (wasActive) host.activateWorkspace(at);
                    return;
                }
            }
        }
    }
    // Put on another workspace by hand (or an older version left it there).
    if (w.mapped() && covers(w) && !isSolo(tiledWorkspaceOf(w.id)) && !(gameTakes(w) && w.workspace == fixedIndex(kGameFixed)) && !agentBars(w.id)) {
        soloMoveIn(w, w.focused() || w.workspace == world.workspaces.active);
        return;
    }
    if (freeNatural_.count(w.id) && w.mapped()) freeSyncNatural(w);
    layoutWorkspace(w.workspace);
}

// Back from the tray (the original's restoreMinimizedWindow): into its
// very tile if nothing there has changed since; alone, into its workspace
// if that's still there and empty, else a new one where it was; otherwise
// placed as a new window.
void Interface::placeRestored(const Window &w) {
    if (agentRestored(w)) return;
    uint32_t target = kNoWorkspace;
    // Maximized or full screen: back among those (on the workspace it left, if the view is still on it).
    if (covers(w) && !gameTakes(w) && !agentBars(w.id)) {
        if (auto it = restorePoints_.find(w.id); it != restorePoints_.end()) {
            const RestorePoint p = it->second;
            restorePoints_.erase(it);
            if (!p.gone && isSolo(p.ws) && tiles_[p.ws].empty()) target = p.ws;
            else if (!p.gone && !isSolo(p.ws) && !maximizeOrigins_.count(w.id)) maximizeOrigins_[w.id] = p;  // it became so in the tray
        }
        if (target == kNoWorkspace) target = insertSolo();
        if (target != kNoWorkspace) {
            tileTree(target).addWindow(w.id);
            maximized_.insert(w.id);
        }
    } else if (maximizeOrigins_.count(w.id)) {  // no more so since: where it was before
        restorePoints_.erase(w.id);
        target = soloBack(w.id);
    }
    const uint32_t count = wsCount();
    if (auto it = restorePoints_.find(w.id); it != restorePoints_.end()) {
        const RestorePoint p = it->second;
        restorePoints_.erase(it);
        if (!p.alone && restoreExact(w.id, p)) {
            target = p.ws;  // already in its tree
        } else if (const OutputInfo *o = fixedMonitor(p.fixed); o && moveToOutput(w.id, o->id)) {
            // Its number is a monitor. The core's restore has just taken the strip to where it
            // was parked: back.
            host.activateWorkspace(world.workspaces.active);
            host.activate(w.id);
            return;
        } else if (p.fixed) {
            // Back to its numbered workspace, shown again if it went
            // (roles/fixed_workspaces.cpp); full, placed as a new window.
            // A game back on the game workspace is the newest: the others there go out.
            if (p.fixed == kGameFixed) gameEvict(w);
            const uint32_t at = ensureFixed(p.fixed);
            if (at != kNoWorkspace && roomOn(at, w.id)) {
                tileTree(at).addWindow(w.id);
                target = at;
            }
        } else if ((p.together || (!p.gone && floatsOn(p.ws))) && p.ws >= 1 && p.ws < count && roomOn(p.ws, w.id)) {
            tileTree(p.ws).addWindow(w.id);
            target = p.ws;
        } else if (p.alone && !p.gone && p.ws >= 1 && p.ws < count && !isSolo(p.ws) && tiles_[p.ws].empty()) {
            tileTree(p.ws).addWindow(w.id);
            target = p.ws;  // its workspace, kept (it stayed on screen)
        } else if (uint32_t at = p.ws; p.gone && p.ws >= 1 && p.ws <= count && insertWorkspace(at)) {
            // Its workspace gone: a new one in its place (before the fixed
            // ones). The others that were there come back into it, not each
            // to one of their own.
            tiles_[at].setFloats(p.floats && freeMode());
            rejoin(w.id, p, at);
            tileTree(at).addWindow(w.id);
            target = at;
        }
    }
    if (target == kNoWorkspace) {
        // As a new window: the active workspace while it has room (not
        // a reserved one it isn't assigned to), else a fresh one right after
        // it (past a fixed one: at the dynamic ones' end).
        const uint32_t active = world.workspaces.active;
        uint32_t at = active + 1;
        bool inserted = false;
        if (xFloats(w)) target = xWorkspace(w, active, inserted);
        else if (active >= 1 && active < count && roomOn(active, w.id) &&
            !reservedAgainst(active, assignedFixedOf(w)))
            target = active;
        else if (insertWorkspace(at)) target = at;
        else if (count > 1) target = 1;
        else return;
        tileTree(target).addWindow(w.id);
    }
    if (target != w.workspace) host.moveToWorkspace(w.id, target);
    layoutWorkspace(target, w.id);
    // There at once (not gliding in from where it was parked): the restore
    // grows it out of its tray tile into this box.
    if (auto b = layoutBoxes_.find(w.id); b != layoutBoxes_.end())
        host.item(w.surface, Item().rect(b->second.x, b->second.y, b->second.w, b->second.h).instant());
    // Always: the core's own restore has just gone to where it was parked
    // (0), which the world here doesn't show yet.
    host.activateWorkspace(target);
}

// Restore points follow the workspaces: an insert at `at` moves those from
// it on along; a removal of `at` marks its own gone (a new one goes in
// there) and moves those after it back.
void Interface::shiftRestorePoints(uint32_t at, bool inserted) {
    for (auto *points : {&restorePoints_, &maximizeOrigins_, &agentFrom_})
    for (auto &[id, p] : *points) {
        if (inserted) {
            if (p.ws >= at) ++p.ws;
        } else if (p.ws > at) {
            --p.ws;
        } else if (p.ws == at) {
            p.gone = true;
        }
    }
}

void Interface::placeNewWindow(const Window &w) {
    if (comebackPlace(w)) return;  // it was open on a core before this one: where it was
    const uint32_t count = world.workspaces.count;
    uint32_t target = world.workspaces.active;
    // Its launch's placement (roles/launches.cpp; its first window only): new = always a fresh one;
    // otherwise here, up to the workspace's room.
    const LaunchMatch launch = takeLaunch(w);
    const Placement placement = launch.placement;
    bool quiet = launch.quiet;
    if (agentPlaceNew(w, quiet)) return;
    // A game: the game workspace, alone there but for its own process's windows (roles/game_workspace.cpp).
    if (gameTakes(w)) {
        wsAssignedChecked_.insert(w.id);
        gameEvict(w);
        if (const uint32_t at = ensureFixed(kGameFixed); at != kNoWorkspace) {
            tileTree(at).addWindow(w.id);
            host.moveToWorkspace(w.id, at);  // always: inserts before it moved its index along
            host.info("game workspace: new window " + std::to_string(w.id) + " (" + w.appId + "), " + gamePlaceReason(w));
            if (!quiet) {
                if (const ms_handle t = host.timerStart(kFollowNewMs, false)) followNew_[t] = w.id;
                else host.activateWorkspace(at);
            }
            layoutWorkspace(at, w.id);
            return;
        }
    }
    uint32_t firstOnlyBlockedWs = 0;
    uint32_t assignedFixed = 0;
    if (!w.appId.empty()) {
        wsAssignedChecked_.insert(w.id);
        if (const auto *rule = matchWorkspaceAssignment(w)) {
            if (rule->firstOnly && hasOtherAssignedMatch(*rule, w.id)) firstOnlyBlockedWs = rule->workspace;
            else assignedFixed = rule->workspace;
        }
    }
    // A later window of the same launch (a splash's main window, a launcher's game): with its
    // first window, if there's room there, without moving the view.
    bool joined = false;
    if (!firstOnlyBlockedWs && launch.with) {
        uint32_t ws = tiledWorkspaceOf(launch.with);
        // Its first window floats (an installer's or a splash's dialog): where that is.
        if (auto f = world.windows.find(launch.with); ws == kNoWorkspace && f != world.windows.end() && f->second.floating() && !f->second.output)
            ws = f->second.workspace;
        if (ws != kNoWorkspace && ws >= 1 && ws < count && roomOn(ws, w.id))
            target = ws, quiet = true, joined = true;
    }
    bool forceMove = false;
    if (assignedFixed >= 1 && assignedFixed <= kFixedCount && !joined) {
        const bool wasShown = fixedIndex(assignedFixed) != kNoWorkspace;
        const uint32_t at = ensureFixed(assignedFixed);
        if (at != kNoWorkspace) {
            target = at;
            joined = roomOn(at, w.id);
            forceMove = !wasShown;
        }
    }
    // A plugin's rule names the workspace (never the home one): there, without switching to it.
    bool ruled = false;
    if (uint32_t ws = 0; extTakeRuleWorkspace(w.id, ws) && count > 1 && !assignedFixed) {
        ruled = true;
        target = std::clamp<uint32_t>(ws, 1, count - 1);
        quiet = true;
        joined = false;
    }
    // Onto a numbered monitor: its number is the rule's, or it has the focus (roles/output_workspaces.cpp).
    if (!joined && !ruled && (assignedFixed || placement != Placement::New))
        if (const OutputInfo *o = outputForNew(launch, assignedFixed, firstOnlyBlockedWs); o && moveToOutput(w.id, o->id)) {
            if (quiet) outQuiet_.insert(w.id);
            return;
        }
    // A fixed workspace (roles/fixed_workspaces.cpp) takes new windows while
    // it has room too; past that, the fresh one goes at the dynamic ones' end
    // (insertWorkspace), before the fixed ones.
    // A reserved one takes only the windows a rule assigns there (or one joining its launch's
    // first window there): any other is full to it.
    auto full = [&](uint32_t ws) {
        if (firstOnlyBlockedWs && fixedOf(ws) == firstOnlyBlockedWs) return true;
        if (reservedAgainst(ws, assignedFixed)) return true;
        return placement == Placement::New || !roomOn(ws, w.id);
    };
    // Maximized or full screen from the start: among those, to come back to where it would have opened.
    if (covers(w)) {
        const uint32_t home = target;
        const bool room = home != 0 && (joined || !full(home)) && (!xFloats(w) || floatsOn(home));
        if (const uint32_t at = insertSolo(); at != kNoWorkspace) {
            if (room) soloOrigin(w.id, home, fixedOf(home));
            maximized_.insert(w.id);
            tileTree(at).addWindow(w.id);
            soloSend(w, at);
            // One that joins its launch's first window in view is seen too.
            if (!quiet || (joined && !launch.quiet && home == world.workspaces.active)) {
                if (const ms_handle t = host.timerStart(kFollowNewMs, false)) followNew_[t] = w.id;
                else host.activateWorkspace(at);
            }
            layoutWorkspace(at, w.id);
            scheduleCleanup();
            return;
        }
    }
    bool inserted = false;
    const bool x11 = !joined && !assignedFixed && !ruled && placement != Placement::New && xFloats(w);  // floats somewhere (roles/x11_places.cpp)
    // The active workspace's index once any insert is in (one before it moves it along).
    uint32_t activeNow = world.workspaces.active;
    if (x11) {
        target = xWorkspace(w, target, inserted);
        if (inserted && target <= activeNow) ++activeNow;
    } else if (target == 0 || (!joined && full(target))) {
        // A fresh workspace right after (the desktop's, or the full one's;
        // past a fixed one: after the dynamic ones).
        if (uint32_t at = target + 1; insertWorkspace(at)) {
            target = at, inserted = true;
            if (at <= activeNow) ++activeNow;
            if (xFloats(w)) tiles_[at].setFloats(true);
        } else if (target == 0 && count > 1) target = 1;
    }
    tileTree(target).addWindow(w.id);
    // After an insert at or before the window's workspace (a full fixed one:
    // the fresh one goes before it) the core has moved it along with its
    // workspace, which the world here doesn't show yet: always sent.
    if (inserted || forceMove || target != w.workspace) host.moveToWorkspace(w.id, target);
    // The view follows after a short grace, not at this first commit: a dialog
    // that names its parent just after it (xdg-foreign: portals, pickers)
    // floats over that parent instead, and the view never makes the trip to
    // a workspace it leaves at once.
    if (target != activeNow && !quiet) {
        if (const ms_handle t = host.timerStart(kFollowNewMs, false)) followNew_[t] = w.id;
        else host.activateWorkspace(target);
    }
    layoutWorkspace(target, w.id);
}

// A new window's grace is over: the view goes to it, if it is still a tiled
// window on a workspace of the strip (not a dialog by now, nor gone).
bool Interface::followNewTimer(ms_handle t) {
    auto it = followNew_.find(t);
    if (it == followNew_.end()) return false;
    const uint64_t id = it->second;
    followNew_.erase(it);
    auto w = world.windows.find(id);
    if (w == world.windows.end() || !tiles(w->second) || w->second.output) return true;
    const uint32_t ws = tiledWorkspaceOf(id);
    if (ws != kNoWorkspace && ws > 0 && ws != world.workspaces.active) host.activateWorkspace(ws);
    return true;
}

// Every tile's rect on the workspace, in its space. `moved`: a window the
// world still has on another workspace (just moved; the event comes later).
// The usable area the tiles fill (w 0: no output yet).
ms_rect Interface::tileArea() const {
    const ms_rect u = world.output.usable;
    if (u.w <= 2 * kMargin || u.h <= 2 * kMargin) return {};
    return {u.x + kMargin, u.y + kMargin, std::max(1, u.w - 2 * kMargin), std::max(1, u.h - 2 * kMargin)};
}

TileRects Interface::tileRects(const TileTree &t) const {
    if (t.floats()) return tileArea().w > 0 ? freeRectsOf(t) : TileRects{};
    const tiling::Space s = mainSpace();
    return s.area.w > 0 ? t.lanes().layout(s) : TileRects{};
}

// The workspace's draggable dividers, in its space (the tiles' area).
std::vector<tiling::Handle> Interface::tileHandles(uint32_t ws) const {
    auto t = tiles_.find(ws);
    const tiling::Space s = mainSpace();
    if (t == tiles_.end() || s.area.w <= 0 || t->second.floats()) return {};
    return t->second.lanes().handles(s);
}

void Interface::layoutWorkspace(uint32_t ws, uint64_t moved) {
    auto t = tiles_.find(ws);
    if (t == tiles_.end()) return;
    // No output yet (a reload's replay sends the windows first): its event
    // lays everything out.
    const ms_rect area = tileArea();
    if (area.w <= 0) return;
    if (t->second.floats()) freePlace(t->second);
    for (auto &[id, r] : tileRects(t->second)) {
        auto wit = world.windows.find(id);
        if (wit == world.windows.end()) continue;  // a reload's replay still arriving
        const Window &w = wit->second;
        if (w.workspace != ws && id != moved) continue;
        ms_rect box = r;
        // Fullscreen and maximized (pseudo-fullscreen) cover the screen.
        if (w.fullscreen() || w.maximized()) box = coverBox(w);
        if (decorated(w)) box = decorationContent(box);  // the frame around it is the plugin's
        layoutBoxes_[id] = box;
        // A tile drag, a minimize or a restore draws its window itself
        // (zoomed about the card or the tray tile): it takes the box from
        // layoutBoxes_ and lands there.
        if (splashFollow(id, box)) continue;  // growing out of its launch card (window_motion.cpp)
        if (restoreFollow(id, box)) continue;  // coming out of the bar (window_motion.cpp)
        if (soloFollow(id, box)) continue;  // on its way with the camera (solo_workspaces.cpp)
        if (inMotion(id)) continue;
        if (id == freeGrab_.win) {  // in the hand
            freeApply(w, freeRects_[id]);
            continue;
        }
        Item item;
        const bool natural = t->second.floats() && freeNatural_.count(id) && !w.fullscreen() && !w.maximized() && id != freeGrab_.win;
        item.rect(box.x, box.y, box.w, box.h).configure(natural ? 0 : box.w, natural ? 0 : box.h);
        if (layoutInstant_) item.instant();
        host.item(w.surface, item);
    }
    if (ws == world.workspaces.active) splitHandlesSync();  // the dividers sit in the new gaps
}

void Interface::layoutAll() {
    for (auto &[ws, t] : tiles_) layoutWorkspace(ws);
}

// After a reload's replay: tiles whose windows are gone go, the rest are
// laid out again.
void Interface::pruneTiles() {
    for (auto &[ws, t] : tiles_) {
        for (uint64_t id : t.windows())
            if (!world.windows.count(id)) t.remove(id);
        layoutWorkspace(ws);
    }
}

void Interface::saveTiles(std::ostream &o) const {
    for (auto &[ws, t] : tiles_) {
        if (t.empty()) continue;
        o << "tiles\t" << ws << '\t';
        t.save(o);
        o << '\n';
    }
    for (auto &[ws, t] : tiles_)
        if (t.floats()) o << "free-ws\t" << ws << '\n';
    for (auto &[id, r] : freeRects_) o << "free\t" << id << ' ' << r.x << ' ' << r.y << ' ' << r.w << ' ' << r.h << '\n';
    // The ways back (minimized, maximized out of a shared workspace) and
    // the tray tiles they fly from: lost, a reload would restore every
    // window as a new one.
    auto point = [&](const char *kind, uint64_t id, const RestorePoint &p) {
        o << kind << '\t' << id << ' ' << p.ws << ' ' << p.alone << ' ' << p.gone << ' ' << p.together << ' ' << p.generation << ' '
          << "0 0 " << p.fixed;  // (the dwindle tree's path once: its split's axis, its length)
        if (!p.before.empty()) o << std::setprecision(12), p.before[0].save(o);
        if (!p.with.empty()) {
            o << " W " << p.with.size();
            for (uint64_t w : p.with) o << ' ' << w;
        }
        if (p.floats) o << " F";
        o << '\n';
    };
    for (auto &[id, p] : restorePoints_) point("restore", id, p);
    for (auto &[id, p] : maximizeOrigins_) point("max-origin", id, p);
    for (uint64_t id : maximized_) o << "maximized\t" << id << '\n';
    for (auto &[id, t] : minTiles_)
        o << "min-tile\t" << id << ' ' << t.rect.x << ' ' << t.rect.y << ' ' << t.rect.w << ' ' << t.rect.h << ' ' << t.radius << ' ' << t.iconPx
          << ' ' << t.fill[0] << ' ' << t.fill[1] << ' ' << t.fill[2] << ' ' << t.fill[3] << '\n';
}

void Interface::loadTiles(std::istream &line) {
    uint32_t ws = 0;
    if (!(line >> ws)) return;
    TileTree d;
    if (d.load(line)) tiles_[ws] = std::move(d);
}

void Interface::loadRestorePoint(const std::string &kind, std::istream &line) {
    uint64_t id = 0;
    if (!(line >> id) || !id) return;
    if (kind == "maximized") {
        maximized_.insert(id);
        return;
    }
    if (kind == "min-tile") {
        MinTile t;
        if (line >> t.rect.x >> t.rect.y >> t.rect.w >> t.rect.h >> t.radius >> t.iconPx >> t.fill[0] >> t.fill[1] >> t.fill[2] >> t.fill[3])
            minTiles_[id] = t;
        return;
    }
    RestorePoint p;
    size_t axis = 0, n = 0;
    if (!(line >> p.ws >> p.alone >> p.gone >> p.together >> p.generation >> axis >> n) || n > 64) return;
    for (size_t i = 0; i < n; ++i) {
        bool b = false;
        if (!(line >> b)) return;
    }
    if (!(line >> p.fixed)) p.fixed = 0;  // a stash from before the fixed workspaces
    for (char k = 0; line >> k;) {
        Lanes before;
        size_t others = 0;
        if (k == 'N' && before.load(line)) p.before = {before};
        else if (k == 'W' && line >> others && others <= 256)
            for (uint64_t w; others && line >> w; --others) p.with.push_back(w);
        else if (k == 'F') p.floats = true;
        else break;
    }
    (kind == "restore" ? restorePoints_ : maximizeOrigins_)[id] = p;
}

}  // namespace stillwater::iface

namespace stillwater::iface {

// A new dynamic workspace: never among the fixed ones (roles/fixed_workspaces.cpp).
bool Interface::insertWorkspace(uint32_t &at) {
    at = std::min(at, firstFixed());
    if (!insertWorkspaceAt(at)) return false;
    if (startsFloating()) tiles_[at].setFloats(true);
    return true;
}

// A new empty workspace at `at`, the plugin's trees moved along with the core's.
bool Interface::insertWorkspaceAt(uint32_t at) {
    // Into the drag's open slot (taken as open all the way): the core lands
    // the new workspace there and clears it.
    const float slot = drag_.slot && drag_.slot == at ? 1.f : 0.f;
    if (wsCount() >= kMaxWorkspaces) return false;  // (the core has the same limit)
    host.workspaceInsert(at);
    workspaceUidsSplice(at, true);
    if (slot > 0.f) drag_.slot = drag_.slotShut = 0;
    // The core's camera move with it (Wm::insert_workspace), mirrored for
    // onScreen() until the next camera() report.
    cameraPos_ += cameraPos_ >= static_cast<float>(at) - 0.5f ? 1.f - slot / 2.f : slot / 2.f;
    std::map<uint32_t, TileTree> moved;
    for (auto &[ws, t] : tiles_) moved[ws >= at ? ws + 1 : ws] = std::move(t);
    tiles_ = std::move(moved);
    shiftRestorePoints(at, true);
    return true;
}

// Anything on it but minimized windows (those are parked on 0; one still
// flying into the tray flies in screen space, roles/window_motion.cpp, so
// the camera can leave at once).
bool Interface::workspaceOccupied(uint32_t ws) const {
    for (auto &[id, w] : world.windows)
        if (w.workspace == ws && !w.minimized()) return true;
    return false;
}

// Empty workspaces out (not 0; an on-screen one once the camera is off it).
void Interface::cleanupWorkspaces() {
    if (cameraMoving_ || drag_.phase != Drag::Idle) return;
    settleNumbered();
    // Minimized windows off their workspaces, onto the home workspace (once
    // their flight into the tray has landed: it's drawn in their space).
    std::set<uint64_t> home;  // moved there now; the world hears of it next loop
    for (auto &[id, w] : world.windows)
        if (w.minimized() && w.workspace > 0 && !inMotion(id)) {
            host.moveToWorkspace(id, 0);
            home.insert(id);
        }
    for (int64_t i = static_cast<int64_t>(world.workspaces.count) - 1; i >= 1; --i) {
        const uint32_t ws = static_cast<uint32_t>(i);
        if (workspaceOccupied(ws) || !tiles_[ws].empty()) continue;
        if (fixedKeepEmpty(ws)) continue;  // a numbered one being visited
        if (ws == world.workspaces.active) {
            // Gone once the camera has left it: it moves now (the camera
            // callback that says so comes a frame later).
            stripMovedItself_ = true;
            // To the window used last, as Alt+Tab has it: the first of them on the strip (not on another monitor, minimized
            // or in a PiP). None: what is beside it.
            uint32_t to = ws - 1;
            for (uint64_t id : focusOrder_)
                if (auto w = world.windows.find(id); w != world.windows.end())
                    if (const uint32_t at = stripWorkspaceOf(w->second, wsCount() == world.workspaces.count); at != kNoWorkspace && at != ws) {
                        to = at;
                        break;
                    }
            host.activateWorkspace(to);
            cameraMoving_ = true;
            continue;
        }
        // Still on screen (the camera not yet off it): removing it now would
        // shift the camera a whole workspace in one frame.
        if (std::fabs(cameraPos_ - static_cast<float>(ws)) < 0.999f) continue;
        // The core takes no workspace away that still has a window, a minimized one on its way home too.
        if (wsCount() <= 1 || ws >= wsCount() ||
            std::ranges::any_of(world.windows, [&](const auto &e) { return e.second.workspace == ws && !home.count(e.first); }))
            continue;
        host.workspaceRemove(ws);
        fixedRemoved(ws);
        workspaceUidsSplice(ws, false);
        // The core's camera moves with those after it (Wm::remove_workspace), as in insertWorkspaceAt().
        if (cameraPos_ > static_cast<float>(ws) + 0.5f) cameraPos_ -= 1.f;
        std::map<uint32_t, TileTree> moved;
        for (auto &[k, t] : tiles_)
            if (k != ws) moved[k > ws ? k - 1 : k] = std::move(t);
        tiles_ = std::move(moved);
        shiftRestorePoints(ws, false);
    }
}

void Interface::scheduleCleanup() {
    if (!cleanupTimer_) cleanupTimer_ = host.timerStart(0, false);
}

bool Interface::cleanupTimer(ms_handle t) {
    if (t != cleanupTimer_ || !t) return false;
    cleanupTimer_ = 0;
    cleanupWorkspaces();
    return true;
}

// INSERT_WORKSPACE_WITH_WINDOW <index> <id>: the window alone on a new
// workspace at that position (an overview drop between workspaces).
void Interface::insertWorkspaceWithWindow(uint32_t at, uint64_t id) {
    auto it = world.windows.find(id);
    if (it == world.windows.end() || at == 0 || agentBars(id) || !insertWorkspace(at)) return;  // past the dynamic ones: at their end
    const uint32_t was = tiledWorkspaceOf(id);
    if (was != kNoWorkspace) {
        tiles_[was].remove(id);
        layoutWorkspace(was);
    }
    tileTree(at).addWindow(id);
    host.moveToWorkspace(id, at);
    layoutWorkspace(at, id);
    host.activateWorkspace(at);
}

}  // namespace stillwater::iface
