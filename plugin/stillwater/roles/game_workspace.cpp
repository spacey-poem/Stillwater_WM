// The game workspace: a workspace kept for one game, the strip's last (after the numbered ones
// and the maximized windows'),
// reached with Super+- and shown only while a game is on it. Super+` goes home (workspace 0).
//  - Which windows: a window of its own (no xdg parent, not a PiP) that gamePlaceReason calls a
//    game: the person's list, Steam/Proton, gamescope, GameMode, a Game desktop entry; never a
//    store or launcher (policy/game_keys.cpp). Keyboard holds and pointer locks don't move windows.
//  - It is number kGameFixed among the fixed ones (roles/fixed_workspaces.cpp): shown and gone,
//    stashed, a minimized game back to it, as they are; but never kept empty: once its game is
//    gone it goes, the view to its neighbour, as a dynamic one. The bars draw a gamepad.
//  - The newest game wins: when one comes (a new window, a game brought back from the tray, a
//    window whose app id arrives late or joins the list), the windows of other processes there go
//    out to a fresh workspace at the dynamic ones' end (an older game, its launcher, a window
//    dragged in). Windows of the game's own process stay; dialogs ride their owners.
//  - Nothing else opens there (reservedAgainst), and there is no Super+Shift+-: games go there
//    by themselves. A drag can still put a window there; the next game puts it out.
//  - Game mode, while the focused window is such a game: the core sends each key to the plugin
//    and then to the game (ms_key_modes.game: no core bindings but VT switching, no sentence
//    gestures, a shortcut-inhibiting game too), and the plugin takes only the workspace keys
//    (Super+1..0, Super+`, Super+-, Super+=) and the hardware controls (volume, brightness, media).
// Off with input.conf game_workspace=0 (Settings > Keyboard > Typing, the games card).

#include "interface.hpp"

#include <vector>

namespace stillwater::iface {

bool Interface::gameWorkspaceOn() const {
    auto it = settings_.input.find("game_workspace");
    return it == settings_.input.end() || it->second != "0";
}

bool Interface::gameTakes(const Window &w) {
    if (!gameWorkspaceOn() || w.parent || w.output || pips_.count(w.id) || agentBars(w.id)) return false;
    return !gamePlaceReason(w).empty();
}

void Interface::gameEvict(const Window &game) {
    const uint32_t at = fixedIndex(kGameFixed);
    if (at == kNoWorkspace) return;
    std::vector<uint64_t> out;
    for (const auto &[id, o] : world.windows) {
        if (id == game.id || o.minimized() || o.output || pips_.count(id)) continue;
        const bool there = tiledWorkspaceOf(id) == at || (o.floating() && o.workspace == at);
        if (!there || (game.pid && o.pid == game.pid) || ridesOwner(id)) continue;
        out.push_back(id);
    }
    if (out.empty()) return;
    // One fresh workspace at the dynamic ones' end, another once it is full.
    uint32_t to = kNoWorkspace;
    for (uint64_t id : out) {
        const Window &o = world.windows.at(id);
        const bool tiled = tiledWorkspaceOf(id) != kNoWorkspace;
        if (tiled && covers(o)) {  // to the maximized ones
            soloMoveIn(o, false, true);
            continue;
        }
        if (to == kNoWorkspace || (tiled && !roomOn(to, id))) {
            uint32_t ins = firstFixed();
            if (!insertWorkspace(ins)) return;
            to = ins;
        }
        if (const uint32_t was = tiledWorkspaceOf(id); was != kNoWorkspace) {
            tiles_[was].remove(id);
            layoutWorkspace(was);
            tileTree(to).addWindow(id);
        }
        host.moveToWorkspace(id, to);
        host.info("game workspace: window " + std::to_string(id) + " (" + o.appId + ") out for window " +
                  std::to_string(game.id) + " (" + game.appId + ")");
    }
    if (to != kNoWorkspace) layoutWorkspace(to);
    scheduleCleanup();
}

void Interface::gameMoveIn(const Window &w, bool follow) {
    gameEvict(w);
    const uint32_t at = ensureFixed(kGameFixed);
    if (at == kNoWorkspace) return;
    const uint32_t cur = tiledWorkspaceOf(w.id);
    if (cur != at && tiles(w)) {
        if (cur != kNoWorkspace) {
            tiles_[cur].remove(w.id);
            layoutWorkspace(cur);
        }
        tileTree(at).addWindow(w.id);
    }
    host.moveToWorkspace(w.id, at);
    if (tiles(w)) layoutWorkspace(at, w.id);
    if (follow) {
        host.activateWorkspace(at);
        if (w.mapped()) host.activate(w.id);  // it had the focus: it keeps it there
    }
    host.info("game workspace: window " + std::to_string(w.id) + " (" + w.appId + "), " + gamePlaceReason(w));
    scheduleCleanup();
}

void Interface::gameCheckAll() {
    if (!gameWorkspaceOn()) return;
    std::vector<uint64_t> ids;
    for (const auto &[id, w] : world.windows)
        if (w.mapped() && !w.minimized() && !ridesOwner(id) && gameTakes(w) && w.workspace != fixedIndex(kGameFixed)) ids.push_back(id);
    for (uint64_t id : ids) {
        auto it = world.windows.find(id);
        if (it != world.windows.end()) gameMoveIn(it->second, it->second.focused());
    }
}

bool Interface::gameModeKey(uint32_t sym, uint32_t mods, bool &taken) {
    if (!gameMode_) return false;
    const bool super = (mods & MS_MOD_MAIN) && !(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_SHIFT));
    if (super && ((sym >= '0' && sym <= '9') || sym == '`' || sym == '-' || sym == '=')) taken = fixedKey(sym, mods);
    else taken = mediaKey(sym);  // volume, brightness, media: controls, not shortcuts
    return true;
}

void Interface::showHome() {
    fixedHeld_ = 0;
    // Go to the last used app's non-numbered workspace on the strip, or home (0) if none.
    const uint32_t target = lastUsedStripWorkspace();
    if (ownsOverview_ && ov_.open && drag_.phase == Drag::Idle) {
        ov_.camera = static_cast<float>(target);
        host.camera(ov_.camera, kViewZoom);
        pointerToMain();
        return;
    }
    host.activateWorkspace(target);
    enterStrip(target);
    scheduleCleanup();
}

}  // namespace stillwater::iface
