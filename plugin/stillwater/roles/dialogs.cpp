// Dialogs and the app they belong to. A dialog (any floating window: an xdg child, a fixed-size
// window the core floats at its first commit, a picker) opens on the workspace of the window it
// belongs to, its owner, before it is shown, so it never appears where you are and then jumps.
// The view goes along only if you're in that app (its window has the focus); otherwise it waits
// over its window until you go there.
//
// The owner, the first that holds:
//   1. its xdg parent (xdg_toplevel.set_parent, xdg-foreign);
//   2. a window of its own process (an X11/Wine dialog satellite passes on without a parent,
//      a GTK/Qt dialog that names none): pids are the core's SO_PEERCRED, or for X11 windows the
//      X client's own (glue/x11_glue.cpp); of its own app id if that process shows several apps
//      (a browser and its PWAs);
//   3. a window of the process that started it, nearest first, within the same launch scope
//      (a helper's dialog; a zenity from a terminal's script), never across into another launch;
//   4. a window of its launch scope with the same app id.
// Several windows of that app: the one used last. Without an owner, a new one is its launch's
// (roles/launches.cpp: an installer's first window goes where its launch says).
// A dialog of its parent or its own process follows its owner to another workspace (and back
// there if moved alone), is minimized with it and comes back with it (one brought back alone
// brings its owner back too), and isn't listed in the bar on its own; a lesser guess places it
// only once.

#include "interface.hpp"

#include "services/launcher.hpp"

#include <fstream>
#include <unistd.h>

namespace stillwater::iface {

namespace {
constexpr int kMaxTries = 4;      // lookups that found no owner while it isn't shown yet
constexpr int kMaxAncestors = 12;
constexpr uint32_t kFocusBackMs = 120;  // after the last of a family is back from the tray

uint32_t parentPid(uint32_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    if (!std::getline(f, s)) return 0;
    const size_t close = s.rfind(')');  // the name may hold spaces and parentheses
    if (close == std::string::npos || close + 4 >= s.size()) return 0;
    // ") S 1234 ...": the state, then the parent's pid
    return static_cast<uint32_t>(std::strtoul(s.c_str() + close + 4, nullptr, 10));
}
}  // namespace

const char *Interface::ownerByName(OwnerBy by) {
    switch (by) {
    case OwnerBy::Parent: return "parent";
    case OwnerBy::Process: return "process";
    case OwnerBy::Ancestor: return "ancestor";
    case OwnerBy::Scope: return "scope";
    case OwnerBy::Launch: return "launch";
    default: return "none";
    }
}

bool Interface::pidUsable(uint32_t pid) const { return pid > 1 && pid != host.corePid() && !isWindowServer(pid); }

// Whether a process's main windows (its dialogs aside, and `except`) are of one app. A browser
// draws its own windows and every PWA's: there a pid says which program, the app id which app.
bool Interface::processOneApp(uint32_t pid, uint64_t except) const {
    const std::string *app = nullptr;
    for (const auto &[id, c] : world.windows) {
        if (id == except || c.pid != pid || !c.mapped() || c.parent || dialogOwner(id)) continue;
        if (app && *app != c.appId) return false;
        app = &c.appId;
    }
    return true;
}

// You're in that app: the focused window is the owner, or of the owner's or the dialog's process
// (of their app id, if that process shows several apps).
bool Interface::appFocused(const Window &owner, const Window &dialog) const {
    for (const auto &[id, f] : world.windows) {
        if (!f.focused() || id == dialog.id) continue;
        if (id == owner.id) return true;
        if (!pidUsable(f.pid) || (f.pid != owner.pid && f.pid != dialog.pid)) continue;
        if (f.appId == owner.appId || f.appId == dialog.appId || processOneApp(f.pid, dialog.id)) return true;
    }
    return false;
}

uint64_t Interface::findDialogOwner(const Window &w, OwnerBy &by) {
    by = OwnerBy::None;
    if (w.parent && world.windows.count(w.parent)) {
        by = OwnerBy::Parent;
        return w.parent;
    }
    // The candidates matching `ok`: the one used last, else the oldest.
    auto pick = [&](auto ok) -> uint64_t {
        auto good = [&](uint64_t id) {
            auto it = world.windows.find(id);
            return it != world.windows.end() && id != w.id && it->second.mapped() && !it->second.minimized() && ok(it->second);
        };
        for (uint64_t id : focusOrder_)
            if (good(id)) return id;
        for (const auto &[id, c] : world.windows)
            if (good(id)) return id;
        return 0;
    };
    if (!pidUsable(w.pid)) return 0;
    // Its own process: a window of its app id first. A process that shows several apps (a
    // browser draws every PWA's windows and its own) gives a stranger's window only if it shows
    // one app alone.
    const bool oneApp = processOneApp(w.pid, w.id);
    if (const uint64_t o = pick([&](const Window &c) { return c.pid == w.pid && (c.appId == w.appId || oneApp); })) {
        by = OwnerBy::Process;
        return o;
    }
    const std::string scope = svc::launcher::appScopeOf(w.pid);
    uint32_t p = w.pid;
    for (int i = 0; i < kMaxAncestors; ++i) {
        p = parentPid(p);
        if (!pidUsable(p) || svc::launcher::appScopeOf(p) != scope) break;
        if (const uint64_t o = pick([&](const Window &c) { return c.pid == p; })) {
            by = OwnerBy::Ancestor;
            return o;
        }
    }
    if (!scope.empty() && !w.appId.empty())
        if (const uint64_t o = pick([&](const Window &c) { return c.appId == w.appId && pidUsable(c.pid) && svc::launcher::appScopeOf(c.pid) == scope; })) {
            by = OwnerBy::Scope;
            return o;
        }
    return 0;
}

bool Interface::ridesOwner(uint64_t id) const {
    auto it = dialogs_.find(id);
    return it != dialogs_.end() && it->second.owner && world.windows.count(it->second.owner) &&
           (it->second.by == OwnerBy::Parent || it->second.by == OwnerBy::Process);
}

// Up the chain to the window that is listed (a few steps at most; never round a loop).
const Window &Interface::rideRoot(const Window &w) const {
    const Window *root = &w;
    for (int i = 0; i < 8 && ridesOwner(root->id); ++i) {
        auto o = world.windows.find(dialogOwner(root->id));
        if (o == world.windows.end() || o->first == w.id) return w;
        root = &o->second;
    }
    return ridesOwner(root->id) ? w : *root;
}

// Minimized or back since its last event: its dialogs go along. A dialog brought back by itself
// (the switcher, the palette) while its owner is down brings the owner back, and with it the rest.
// The family's window used last, noted as it goes down, gets the focus once all are back (the
// dialog the app waits on, not the window under it).
void Interface::dialogsMinimize(const Window &w) {
    const bool down = w.minimized();
    if (down == (windowsDown_.count(w.id) > 0)) return;
    if (down) windowsDown_.insert(w.id);
    else windowsDown_.erase(w.id);
    const bool wentWith = dialogsDownWith_.count(w.id) > 0;  // went down with its owner
    if (!down) dialogsDownWith_.erase(w.id);
    if (down && !wentWith) {
        // Minimized itself: its family (its dialogs, theirs...) and the one of them used last.
        std::set<uint64_t> family{w.id};
        for (bool grew = true; grew;) {
            grew = false;
            for (const auto &[id, d] : dialogs_)
                if (family.count(d.owner) && ridesOwner(id) && family.insert(id).second) grew = true;
        }
        for (uint64_t id : focusOrder_)
            if (family.count(id)) {
                familyFocus_[w.id] = id;
                break;
            }
    }
    if (!down && wentWith)
        if (auto d = dialogs_.find(w.id); d != dialogs_.end())
            if (auto o = world.windows.find(d->second.owner); o != world.windows.end() && o->second.minimized()) {
                host.info("dialog: window " + std::to_string(w.id) + " back alone: its window " + std::to_string(o->first) + " too");
                host.setMinimized(o->first, false);
            }
    for (const auto &[id, d] : dialogs_) {
        if (d.owner != w.id || !ridesOwner(id)) continue;
        auto c = world.windows.find(id);
        if (c == world.windows.end() || !c->second.mapped()) continue;
        if (down && !c->second.minimized()) {
            dialogsDownWith_.insert(id);
            host.setMinimized(id, true);
        } else if (!down && dialogsDownWith_.count(id) && c->second.minimized()) {
            host.setMinimized(id, false);  // its event takes it off the list
        }
    }
    // Back: the focus once the family has settled (a chain comes back an event at a time).
    if (!down && (wentWith || familyFocus_.count(w.id) || !dialogsBack_.empty())) {
        dialogsBack_.insert(w.id);
        if (dialogFocus_) host.timerCancel(dialogFocus_);
        dialogFocus_ = host.timerStart(kFocusBackMs, false);
    }
}

bool Interface::dialogFocusTimer(ms_handle t) {
    if (!t || t != dialogFocus_) return false;
    dialogFocus_ = 0;
    std::set<uint64_t> back;
    back.swap(dialogsBack_);
    for (uint64_t root : back) {
        auto f = familyFocus_.find(root);
        if (f == familyFocus_.end()) continue;
        const uint64_t id = f->second;
        familyFocus_.erase(f);
        auto w = world.windows.find(id);
        if (w == world.windows.end() || w->second.minimized() || !w->second.mapped() || w->second.focused()) continue;
        host.activate(id);
    }
    return true;
}

uint64_t Interface::dialogOwner(uint64_t id) const {
    auto it = dialogs_.find(id);
    return it == dialogs_.end() ? 0 : it->second.owner;
}

// Every window event, before the tiling and the extra outputs place it: a floating window's
// owner (looked up while it isn't shown, or again when its parent changes); a window that moved
// takes its dialogs along.
void Interface::dialogNote(uint32_t what, const Window &w) {
    if (what == MS_REMOVED) {
        dialogs_.erase(w.id);
        windowsDown_.erase(w.id);
        dialogsDownWith_.erase(w.id);
        familyFocus_.erase(w.id);
        for (auto &[id, d] : dialogs_)
            if (d.owner == w.id) d.owner = 0, d.by = OwnerBy::None;
        return;
    }
    if (w.floating() && !w.minimized() && !pips_.count(w.id) && !extKeepsFloating(w.id)) {
        auto it = dialogs_.find(w.id);
        const bool parentChanged = it != dialogs_.end() && w.parent && it->second.parent != w.parent;
        const bool looking = it == dialogs_.end() || (!it->second.owner && !w.mapped() && it->second.tries < kMaxTries);
        if (parentChanged || looking) {
            Dialog &d = dialogs_[w.id];
            d.parent = w.parent;
            d.owner = findDialogOwner(w, d.by);
            if (!d.owner) ++d.tries;
            else
                host.info("dialog: window " + std::to_string(w.id) + " (" + w.appId + ") belongs to window " + std::to_string(d.owner) +
                          " (" + ownerByName(d.by) + ")");
        }
    }
    // The core takes a hidden window's xdg dialogs along; those known only by their process, here.
    if (ridesOwner(w.id) && !w.captureHidden())
        if (auto o = world.windows.find(dialogOwner(w.id)); o != world.windows.end() && o->second.captureHidden() && dialogs_[w.id].hideAsked != o->first) {
            dialogs_[w.id].hideAsked = o->first;  // once: shown again by the person, it stays so
            host.captureHide(w.id, true);
        }
    dialogsMinimize(w);
    // Its dialogs (of its own, or of its process) go where it went.
    if (w.minimized() || w.output) return;
    for (const auto &[id, d] : dialogs_) {
        if (d.owner != w.id || (d.by != OwnerBy::Parent && d.by != OwnerBy::Process)) continue;
        auto c = world.windows.find(id);
        if (c == world.windows.end() || c->second.minimized() || c->second.output || c->second.workspace == w.workspace) continue;
        host.moveToWorkspace(id, w.workspace);
        scheduleCleanup();
    }
}

// A floating window's event (the tiling's): onto its owner's workspace. `wasTiled`: the
// workspace whose tiles it has just left (a dialog whose parent came after it was shown, tiled
// meanwhile, perhaps on a workspace made for it), kNoWorkspace if it wasn't tiled.
void Interface::placeDialog(uint32_t what, const Window &w, uint32_t wasTiled) {
    if (w.minimized() || w.output || !w.floating() || pips_.count(w.id) || extKeepsFloating(w.id)) return;
    auto it = dialogs_.find(w.id);
    if (it == dialogs_.end()) return;
    Dialog &d = it->second;
    const bool fresh = what == MS_ADDED && !w.mapped();
    // A game that floats (a fixed size: the core floated it at its first commit): the game
    // workspace, as a tiled one (roles/game_workspace.cpp). No owner to hold it over.
    if (fresh && gameTakes(w)) {
        d.owner = 0, d.by = OwnerBy::None, d.tries = kMaxTries;
        gameMoveIn(w, !takeLaunch(w).quiet);
        return;
    }
    if (!d.owner && fresh && d.tries >= 1) {
        // None of its app's windows is up: a launch's (an installer's first window) goes where
        // its launch says; on the home workspace, onto one of the strip.
        const LaunchMatch m = takeLaunch(w);
        if (m.with) {
            d.owner = m.with;
            d.by = OwnerBy::Launch;
        } else {
            const uint32_t active = world.workspaces.active;
            // The workspace shown: the core's (not a reserved one it isn't assigned to).
            if (m.placement != Placement::New && active != 0 && !reservedAgainst(active, assignedFixedOf(w))) return;
            uint32_t at = active + 1;
            if (!insertWorkspace(at)) return;
            host.moveToWorkspace(w.id, at);
            if (!m.quiet) host.activateWorkspace(at);
            return;
        }
    }
    if (!d.owner) return;
    // Held over its owner (its parent's, its process's); a lesser guess only as it opens.
    const bool holds = d.by == OwnerBy::Parent || d.by == OwnerBy::Process;
    if (!holds && !fresh) return;
    auto o = world.windows.find(d.owner);
    if (o == world.windows.end() || o->second.minimized() || o->second.output || o->second.workspace == w.workspace) return;
    const uint32_t to = o->second.workspace;
    // The view goes along if you're in that app, or if it had followed this window away to a
    // workspace of its own while it was tiled.
    const bool shown = world.workspaces.active == w.workspace;
    const bool follow = shown && (wasTiled != kNoWorkspace || appFocused(o->second, w));
    host.moveToWorkspace(w.id, to);
    if (follow) host.activateWorkspace(to);
    else if (shown) host.info("dialog: window " + std::to_string(w.id) + " waits on workspace " + std::to_string(to) + " over its window");
    scheduleCleanup();
}

}  // namespace stillwater::iface
