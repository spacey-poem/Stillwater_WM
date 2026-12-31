// The numbered workspaces (Super+1..9, Super+0 = 10), kept out of the
// dynamic ones:
//  - the core keeps one flat list of workspaces; the fixed ones shown are
//    always after home (0) and the dynamic ones, in ascending number (fixedShown_);
//    between them and the game workspace come those of maximized and full-screen
//    windows (soloShown_, roles/solo_workspaces.cpp). So on a row strip they sit to the right, on a
//    column at the bottom, and the keyboard, the swipes and the overview
//    reach them as any other workspace;
//  - a fixed workspace is shown only while it holds a window, or while it is
//    being visited: Super+N on a hidden one puts it, empty, in its place and
//    goes there; left empty it goes again (cleanupWorkspaces, as the dynamic
//    ones do), but never while the camera is on it, and an empty one summoned
//    is kept until it has been visited and left (fixedHeld_);
//  - Super+Shift+N moves the focused window there (showing it if hidden;
//    not into a full one); the window goes, the camera stays. On a window
//    already there it toggles: back out, alone on a new workspace at the
//    dynamic ones' end, the camera with it. An overview or tile drag does the
//    same from the gap before the fixed ones, a lone window's too
//    (dragGapAt);
//  - a dynamic workspace is never inserted among the fixed ones:
//    insertWorkspace() moves it back to the fixed ones' start (the end of the
//    dynamic ones). That covers a new window over a full fixed workspace, a
//    maximize out of a shared one, a restore whose workspace has gone, an
//    overview or tile-drag drop in a gap past the dynamic ones;
//  - a new window opened on a fixed workspace stays there while it has room,
//    as on any other; past it, it opens at the dynamic ones' end;
//  - a minimized window remembers its fixed number and comes back to it,
//    showing it again if it went meanwhile;
//  - a reserved one (Settings > Automation > Assign workspaces,
//    workspace_reserved.json) takes a new window only if a rule assigns it
//    there (or it joins its launch's first window there); any other opens on a
//    fresh workspace at the dynamic ones' end. Drags and Super+Shift+N still
//    put any window there (reservedAgainst, placeNewWindow);
//  - the game workspace (number 11, Super+-) is the last of them, kept for games
//    alone (roles/game_workspace.cpp); Super+` goes home (workspace 0). Past it only the agent's (12, Super+=,
//    roles/agent_workspace.cpp).
//  - a number can live on an extra monitor instead (roles/output_workspaces.cpp):
//    it is then never on the strip while that monitor is there.
// The bars show the number in the workspace's well (BarGroup::fixed);
// GET_WINDOWS carries it as each workspace's "fixed".
// Stashed across a reload ("ws-fixed"), and per account across a user switch.

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

uint32_t Interface::wsCount() const {
    syncWorkspaceUids();
    return static_cast<uint32_t>(wsUids_.size());
}

uint32_t Interface::firstFixed() const {
    const uint32_t n = wsCount(), k = static_cast<uint32_t>(fixedShown_.size()) + soloShown_;
    // Home is never a fixed one.
    return k < n ? n - k : std::min<uint32_t>(1, n);
}

uint32_t Interface::fixedOf(uint32_t ws) const {
    const uint32_t first = firstFixed();
    if (ws < first || ws == 0 || isSolo(ws)) return 0;
    const size_t i = ws - first - (ws >= firstSolo() ? soloShown_ : 0);
    return i < fixedShown_.size() ? fixedShown_[i] : 0;
}

uint32_t Interface::fixedIndex(uint32_t n) const {
    auto it = std::find(fixedShown_.begin(), fixedShown_.end(), n);
    if (it == fixedShown_.end()) return kNoWorkspace;
    return firstFixed() + static_cast<uint32_t>(it - fixedShown_.begin()) + (n > kFixedCount ? soloShown_ : 0);
}

uint32_t Interface::ensureFixed(uint32_t n) {
    if (n < 1 || (n > kFixedCount && n != kGameFixed && !(n == kAgentFixed && webAgentLive()))) return kNoWorkspace;
    if (fixedMonitor(n)) return kNoWorkspace;  // that number is a monitor (roles/output_workspaces.cpp)
    if (uint32_t at = fixedIndex(n); at != kNoWorkspace) return at;
    auto pos = std::lower_bound(fixedShown_.begin(), fixedShown_.end(), n);
    const size_t i = static_cast<size_t>(pos - fixedShown_.begin());
    const uint32_t at = firstFixed() + static_cast<uint32_t>(i) + (n > kFixedCount ? soloShown_ : 0);
    if (!insertWorkspaceAt(at)) return kNoWorkspace;
    fixedShown_.insert(fixedShown_.begin() + static_cast<long>(i), n);
    if (n <= kFixedCount && freeMode() && freeNumber(n)) tiles_[at].setFloats(true);  // as it was left
    windowsChanged();  // the bars and GET_WINDOWS show it at once
    return at;
}

void Interface::showFixed(uint32_t n) {
    if (const OutputInfo *o = fixedMonitor(n)) return showOutput(*o);
    // Another summoned empty one left before the camera got there: it may go.
    if (fixedHeld_ && fixedHeld_ != n) fixedHeld_ = 0;
    uint32_t at = fixedIndex(n);
    if (at == kNoWorkspace) {
        at = ensureFixed(n);
        if (at == kNoWorkspace) return;
        fixedHeld_ = n;
        fixedHeldSeen_ = false;
    }
    // In the plugin's overview: its camera goes there, still zoomed out
    // (Enter or a click goes in, as after an arrow key).
    if (ownsOverview_ && ov_.open && drag_.phase == Drag::Idle) {
        ov_.camera = static_cast<float>(at);
        host.camera(ov_.camera, kViewZoom);
        pointerToMain();
        return;
    }
    host.activateWorkspace(at);
    enterStrip(at);
    scheduleCleanup();
}

bool Interface::moveToFixed(uint64_t id, uint32_t n) {
    auto it = world.windows.find(id);
    if (it == world.windows.end() || !it->second.mapped() || it->second.minimized() || pips_.count(id) || agentBars(id)) return false;
    const Window &w = it->second;
    if (const OutputInfo *o = fixedMonitor(n)) return moveToNumberedOutput(id, *o);
    const uint32_t from = extraOutputOf(w);
    uint32_t at = fixedIndex(n);
    // Maximized or full screen it stays with those: the number is where it comes back to.
    if (!from && isSolo(tiledWorkspaceOf(id))) {
        if (at != kNoWorkspace && !roomOn(at, id)) return false;
        soloOrigin(id, at, n);
        return true;
    }
    if (at != kNoWorkspace) {
        if (!from && w.workspace == at) {
            // Already there: the toggle. Out, alone on a new workspace at the
            // dynamic ones' end; the view follows it, so the fixed one, left
            // empty, goes.
            insertWorkspaceWithWindow(firstFixed(), id);
            scheduleCleanup();
            return true;
        }
        if (tiles(w) && !roomOn(at, id)) return false;
    } else {
        at = ensureFixed(n);
        if (at == kNoWorkspace) return false;
    }
    if (from) {  // off an extra monitor: the focus stays there
        outputToWorkspace(id, at);
        focusOutput(from, id);  // the world still has it there
        scheduleCleanup();
        return true;
    }
    // Its tiles follow on the window's event (tilingWindow); the workspace it
    // leaves goes once empty.
    host.moveToWorkspace(id, at);
    scheduleCleanup();
    return true;
}

bool Interface::fixedKey(uint32_t sym, uint32_t mods) {
    if (!(mods & MS_MOD_MAIN) || (mods & (MS_MOD_CTRL | MS_MOD_ALT))) return false;
    uint32_t n = 0;
    if (sym >= '1' && sym <= '9') n = sym - '0';
    else if (sym == '0') n = 10;
    else if (sym == '`' || sym == '-' || sym == '=') {
        // Super+`: home; Super+-: the game workspace, while a game is there, Super+=: the agent's (never
        // summoned empty, and nothing is moved there by hand: games go by themselves).
        if (mods & MS_MOD_SHIFT) return false;
        if (sym == '`') showHome();
        else if (const uint32_t last = sym == '-' ? kGameFixed : kAgentFixed; fixedIndex(last) != kNoWorkspace) showFixed(last);
        return true;
    }
    else return false;
    if (mods & MS_MOD_SHIFT) {
        if (const Window *w = world.focused()) moveToFixed(w->id, n);
    } else {
        showFixed(n);
    }
    return true;  // never the core's index binding
}

// An empty fixed workspace that stays for now: the camera on it, or summoned
// and not yet reached.
bool Interface::fixedKeepEmpty(uint32_t ws) {
    const uint32_t n = fixedOf(ws);
    // The game workspace goes as soon as its game has (the view back to the strip, not left on
    // an empty workspace); it is never summoned empty.
    if (!n || n > kFixedCount || fixedMonitor(n)) return false;
    // Active, or the overview's camera on it.
    if (ws == world.workspaces.active || std::fabs(cameraPos_ - static_cast<float>(ws)) < 0.5f) {
        if (n == fixedHeld_) fixedHeldSeen_ = true;
        return true;
    }
    if (n == fixedHeld_) {
        if (!fixedHeldSeen_) return true;
        fixedHeld_ = 0;
    }
    return false;
}

// The workspace at `ws` has just gone from the core (the plugin's uids not
// yet spliced).
void Interface::fixedRemoved(uint32_t ws) {
    const uint32_t first = firstFixed();
    if (ws < first || ws == 0) return;
    if (isSolo(ws)) {
        --soloShown_;
        return;
    }
    const size_t i = ws - first - (ws >= firstSolo() ? soloShown_ : 0);
    if (i >= fixedShown_.size()) return;
    if (fixedShown_[i] == fixedHeld_) fixedHeld_ = 0;
    fixedShown_.erase(fixedShown_.begin() + static_cast<long>(i));
}

std::string Interface::fixedStatus() const {
    std::ostringstream o;
    o << "workspaces " << wsCount() << " first fixed " << firstFixed() << " shown";
    if (fixedShown_.empty()) o << " none";
    for (uint32_t n : fixedShown_) o << ' ' << n << '@' << fixedIndex(n);
    if (soloShown_) o << " solo " << soloShown_ << '@' << firstSolo();
    if (fixedHeld_) o << " held " << fixedHeld_ << (fixedHeldSeen_ ? " (visited)" : "");
    o << monitorNumbersStatus();
    return o.str();
}

void Interface::loadWorkspaceAssignments() {
    monitorWorkspaces_ = stillwater::util::loadMonitorWorkspaces(accountConfigPath("workspace_monitors.json"));
    workspaceAssignments_ = stillwater::util::loadWorkspaceAssignments(accountConfigPath("workspace_assignments.json"));
    workspaceReserved_ = stillwater::util::loadReservedWorkspaces(accountConfigPath("workspace_reserved.json"));
}

bool Interface::saveWorkspaceReserved() {
    return stillwater::util::saveReservedWorkspaces(accountConfigPath("workspace_reserved.json"), workspaceReserved_);
}

uint32_t Interface::assignedFixedOf(const Window &w) {
    if (agentTakes(w)) return kAgentFixed;
    if (gameTakes(w)) return kGameFixed;
    const auto *rule = matchWorkspaceAssignment(w);
    if (!rule || (rule->firstOnly && hasOtherAssignedMatch(*rule, w.id))) return 0;
    return rule->workspace;
}

bool Interface::reservedAgainst(uint32_t ws, uint32_t assigned) const {
    const uint32_t n = fixedOf(ws);
    if (n > kFixedCount) return assigned != n;  // the game workspace: games only; the agent's: its own
    return n && (workspaceReserved_ & stillwater::util::reservedBit(n)) && n != assigned;
}

bool Interface::saveWorkspaceAssignments() {
    return stillwater::util::saveWorkspaceAssignments(accountConfigPath("workspace_assignments.json"), workspaceAssignments_);
}

const stillwater::util::WorkspaceAssignment *Interface::matchWorkspaceAssignment(const Window &w) const {
    if (w.appId.empty() || workspaceAssignments_.empty()) return nullptr;
    std::string catalogKey;
    if (auto cat = apps_ ? apps_->get() : nullptr) {
        if (const svc::AppEntry *e = cat->findLoose(w.appId)) catalogKey = e->key();
    }
    for (const auto &r : workspaceAssignments_) {
        if (stillwater::util::assignmentMatchesWindow(r, w.appId, w.title, catalogKey)) return &r;
    }
    return nullptr;
}

bool Interface::hasOtherAssignedMatch(const stillwater::util::WorkspaceAssignment &rule, uint64_t selfId) const {
    auto cat = apps_ ? apps_->get() : nullptr;
    for (const auto &[id, other] : world.windows) {
        if (id == selfId) continue;
        if (!other.mapped() && !other.minimized() && tiledWorkspaceOf(id) == kNoWorkspace) continue;
        if (other.parent || dialogs_.count(id) || pips_.count(id)) continue;
        std::string catalogKey;
        if (cat && !other.appId.empty()) {
            if (const svc::AppEntry *e = cat->findLoose(other.appId)) catalogKey = e->key();
        }
        if (stillwater::util::assignmentMatchesWindow(rule, other.appId, other.title, catalogKey)) return true;
    }
    return false;
}

}  // namespace stillwater::iface
