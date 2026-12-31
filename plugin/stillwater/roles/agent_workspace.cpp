// The agent's workspace: while the web agent works, its window has a workspace to itself, the strip's very last (after the game one), reached
// from the bar, with Super+= or by swiping. On a shared one another window's tile would take from its width under the agent's hands.
//  - Number kAgentFixed among the fixed ones (roles/fixed_workspaces.cpp); the bars draw the agent's icon. There only while an agent has a
//    window (ensureFixed refuses it otherwise), and it goes with it.
//  - Its windows (agentTakes) go there as they open; one that was open already is taken out of its place, which is kept (agentFrom_), and is
//    back in it at the end: its tile if the others there haven't moved, else beside them. One of an extra monitor goes back there.
//  - It is in one window at a time. Going on to another (glue/web_agent_windows.cpp), the one it leaves goes back as at the end (agentLeave).
//  - Nothing else gets there: no new window, drag, key or request (roomOn, reservedAgainst, agentBars). Nor does its window leave: not
//    dragged, sent away, floated or put in a container. It can be minimized and closed. What got past all that is put right by the tick.

#include "interface.hpp"
#include "glue/web_agent_session.hpp"

namespace stillwater::iface {

bool Interface::agentBars(uint64_t win, uint32_t ws) const {
    if (agentKept_.count(win)) return true;
    return ws != kNoWorkspace && fixedOf(ws) == kAgentFixed;
}

// A new window of the agent's: there from the start.
bool Interface::agentPlaceNew(const Window &w, bool quiet) {
    if (!agentTakes(w)) return false;
    const uint32_t at = ensureFixed(kAgentFixed);
    if (at == kNoWorkspace) return false;
    wsAssignedChecked_.insert(w.id);
    agentKept_[w.id] = true;
    tileTree(at).addWindow(w.id);
    soloSend(w, at);
    host.info("agent workspace: new window " + std::to_string(w.id) + " (" + w.appId + ")");
    if (!quiet && !(webAgent_ && webAgent_->background)) {
        if (const ms_handle t = host.timerStart(kFollowNewMs, false)) followNew_[t] = w.id;
        else host.activateWorkspace(at);
    }
    layoutWorkspace(at, w.id);
    return true;
}

void Interface::agentMoveIn(const Window &w, bool follow) {
    const uint32_t at = ensureFixed(kAgentFixed);
    if (at == kNoWorkspace) return;
    const uint64_t id = w.id;
    const bool first = !agentKept_.count(id), tiled = tiles(w);
    const bool seen = !w.output && w.workspace == world.workspaces.active && (follow || w.focused()) && !(webAgent_ && webAgent_->background);
    if (first) agentKept_[id] = tiled;
    if (w.output) {
        if (first) agentOut_[id] = w.output;
        outputToWorkspace(id, at);
    } else {
        if (const uint32_t from = tiledWorkspaceOf(id); from != kNoWorkspace) {
            const RestorePoint p = leaveTiles(from, id);
            if (first && from > 0 && !isSolo(from)) agentFrom_[id] = p;
            layoutWorkspace(from);
        } else if (first && w.workspace > 0) {  // it floats
            RestorePoint p;
            p.ws = w.workspace, p.fixed = fixedOf(w.workspace);
            agentFrom_[id] = p;
        }
        if (tiled) tileTree(at).addWindow(id);
        soloSend(w, at);
        layoutWorkspace(at, id);
    }
    if (seen) {
        host.activateWorkspace(at);
        if (w.mapped()) host.activate(id);
    }
    host.info("agent workspace: window " + std::to_string(id) + " (" + w.appId + ")");
    scheduleCleanup();
}

// Those that should be there and aren't: one that was open before, one known late, one that something moved.
// `follow`: the view goes along with one the person has in view.
void Interface::agentGather(const std::vector<uint64_t> &its, bool follow) {
    if (drag_.phase != Drag::Idle) return;
    std::set<uint64_t> all(its.begin(), its.end());
    std::erase_if(agentKept_, [&](const auto &k) { return !world.windows.count(k.first); });
    for (const auto &[id, was] : agentKept_) all.insert(id);
    for (uint64_t id : all) {
        const auto it = world.windows.find(id);
        if (it == world.windows.end()) continue;
        const Window &w = it->second;
        if (!w.mapped() || w.minimized() || w.parent || inMotion(id) || pips_.count(id)) continue;
        if (const auto k = agentKept_.find(id); k != agentKept_.end() && k->second && w.floating()) {
            host.setFloating(id, false);
            continue;
        }
        const uint32_t home = fixedIndex(kAgentFixed), on = tiledWorkspaceOf(id);
        if (w.output || home == kNoWorkspace || (on != kNoWorkspace ? on : w.workspace) != home) agentMoveIn(w, follow);
    }
}

// One of them back where it was. `follow`: the view goes along.
void Interface::agentBack(uint64_t id, bool follow) {
    agentKept_.erase(id);
    const auto from = agentFrom_.extract(id);
    const auto out = agentOut_.extract(id);
    const auto it = world.windows.find(id);
    if (it == world.windows.end()) return;
    const Window &w = it->second;
    if (w.minimized()) {  // it comes back from the tray as it would have before
        restorePoints_.erase(id);
        if (!from.empty()) restorePoints_[id] = from.mapped();
        return;
    }
    if (!out.empty() && world.extraOutput(out.mapped()) && placeOnOutput(id, *world.extraOutput(out.mapped()))) return;
    if (const uint32_t on = tiledWorkspaceOf(id); on != kNoWorkspace) tiles_[on].remove(id);
    uint32_t to = kNoWorkspace;
    if (!tiles(w)) {
        if (!from.empty() && !from.mapped().gone && from.mapped().ws >= 1 && from.mapped().ws < firstFixed()) to = from.mapped().ws;
        else if (uint32_t at = firstFixed(); insertWorkspace(at)) to = at;
    } else if (covers(w)) {
        if (!from.empty() && !maximizeOrigins_.count(id)) maximizeOrigins_[id] = from.mapped();
        to = insertSolo();
        if (to != kNoWorkspace) maximized_.insert(id), tileTree(to).addWindow(id);
    } else {
        maximizeOrigins_.erase(id);
        if (!from.empty()) maximizeOrigins_[id] = from.mapped();
        to = soloBack(id);
    }
    if (to == kNoWorkspace) return;
    soloSend(w, to);
    layoutWorkspace(to, id);
    if (follow) {
        host.activateWorkspace(to);
        host.activate(id);
    }
    host.info("agent workspace: window " + std::to_string(id) + " back on " + std::to_string(to));
}

// The end: each back where it was. `closing`: they are about to close, and may stay till then.
void Interface::agentScatter(bool closing) {
    const uint32_t home = fixedIndex(kAgentFixed);
    const bool seen = home != kNoWorkspace && world.workspaces.active == home;
    if (closing) agentKept_.clear();
    while (!agentKept_.empty()) agentBack(agentKept_.begin()->first, seen);
    agentFrom_.clear(), agentOut_.clear();
    if (home != kNoWorkspace) scheduleCleanup();
}

// It went on to `win`: that one alone stays.
void Interface::agentLeave(uint64_t win) {
    std::vector<uint64_t> gone;
    for (const auto &[id, was] : agentKept_)
        if (id != win) gone.push_back(id);
    for (uint64_t id : gone) agentBack(id, false);
    if (!gone.empty()) scheduleCleanup();
}

// Out of the tray for the agent: on its workspace at once, the view and the keyboard where the person has them (placeRestored).
bool Interface::agentRestored(const Window &w) {
    if (agentCalled_ != w.id) return false;
    agentCalled_ = 0;
    const uint32_t at = webAgentLive() ? ensureFixed(kAgentFixed) : kNoWorkspace;
    if (at == kNoWorkspace) return false;
    agentKept_[w.id] = tiles(w);
    if (const auto p = restorePoints_.extract(w.id); !p.empty()) agentFrom_[w.id] = p.mapped();
    if (tiles(w)) tileTree(at).addWindow(w.id);
    soloSend(w, at);
    layoutWorkspace(at, w.id);
    if (const auto b = layoutBoxes_.find(w.id); b != layoutBoxes_.end()) host.item(w.surface, ::stillwater::Item().rect(b->second.x, b->second.y, b->second.w, b->second.h).instant());
    host.activateWorkspace(world.workspaces.active);  // the core's restore has just gone elsewhere
    if (const auto f = world.windows.find(agentFocus_); f != world.windows.end() && f->second.mapped() && f->first != w.id) host.activate(f->first);
    return true;
}

}  // namespace stillwater::iface
