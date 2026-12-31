// A numbered workspace that lives on an extra monitor: the monitor's one
// desktop (roles/extra_outputs.cpp) answers to a number, as the strip's
// numbered workspaces do (roles/fixed_workspaces.cpp).
//  - Which: workspace_monitors.json, connector -> number, one number a monitor
//    and one monitor a number (Settings > Display > Arrangement,
//    SET_WORKSPACE_MONITOR, `msg plugin fixed monitor <connector> <n>`);
//  - Super+N goes there: the keyboard to its last used window (none if it is
//    empty), the pointer to its centre, the overview shut. Super+another
//    number, or Super+`, comes back: the strip on that workspace, the keyboard
//    to the window used last there, and the pointer, if it was on another
//    monitor, to the main one's centre. A numbered workspace's key brings both
//    back from a monitor without a number too;
//  - Super+Shift+N sends the focused window there if there is room (its tile
//    limit), the focus staying; from there, the same key brings it back out,
//    alone on a new workspace, the view with it. Super+Shift+another number
//    sends it to that one;
//  - a new window opens there while it has the focus: its window has the
//    keyboard, or nothing has and the pointer is on it. App rules for the number
//    open there whatever has the focus; a reserved number takes only those. Full,
//    it opens on the strip. A minimized window comes back to it. Monitors with no
//    number get no new windows;
//  - closing its focused window leaves the focus there;
//  - the number isn't on the strip while the monitor is there: windows it
//    held when the number was given (or the monitor plugged in) go over, what
//    doesn't fit onto a new dynamic workspace (settleNumbered). Unplugged, or
//    made the main one, the number is the strip's again, its windows on it.
// By direction, any monitor, numbered or not (Ctrl+Alt+Super, or an action in Settings > Keyboard):
// +arrows or hjkl: the keyboard and the pointer to the next monitor that way; +Shift: the focused
// window too, up to that monitor's limit (full: nothing). Onto the main one it goes into the
// workspace in view, or a new one after it when that is full.
// Changing the strip's workspace any other way (a swipe, the bar) takes the
// keyboard off an extra monitor as well (stripSwitched).

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr uint32_t kSwitchMs = 30;  // past a restore's detour over the home workspace
}

// ---- which ---------------------------------------------------------------------

const OutputInfo *Interface::fixedMonitor(uint32_t n) const {
    if (!n) return nullptr;
    for (auto &o : world.outputs)
        if (!o.primary)
            if (auto it = monitorWorkspaces_.find(o.name); it != monitorWorkspaces_.end() && it->second == n) return &o;
    return nullptr;
}

uint32_t Interface::outputFixed(uint32_t id) const {
    const OutputInfo *o = id ? world.extraOutput(id) : nullptr;
    if (!o) return 0;
    auto it = monitorWorkspaces_.find(o->name);
    return it == monitorWorkspaces_.end() ? 0 : it->second;
}

bool Interface::setMonitorNumber(const std::string &name, uint32_t n) {
    if (!stillwater::util::setMonitorWorkspace(monitorWorkspaces_, name, n)) return false;
    stillwater::util::saveMonitorWorkspaces(accountConfigPath("workspace_monitors.json"), monitorWorkspaces_);
    broadcast("EVENT:WORKSPACE_MONITORS " + stillwater::util::encodeMonitorWorkspacesJson(monitorWorkspaces_));
    scheduleCleanup();  // settleNumbered()
    return true;
}

std::string Interface::monitorNumbersStatus() const {
    std::ostringstream s;
    for (auto &[name, n] : monitorWorkspaces_) s << " monitor " << name << '=' << n << (fixedMonitor(n) ? "" : " (away)");
    return s.str();
}

// ---- the focus -------------------------------------------------------------------

uint32_t Interface::extraOutputOf(const Window &w) const {
    if (const uint32_t o = outputOf(w.id)) return o;
    return w.output && world.extraOutput(w.output) ? w.output : 0;
}

uint32_t Interface::stripWorkspaceOf(const Window &w, bool current) const {
    if (!w.mapped() || w.minimized() || pips_.count(w.id) || extraOutputOf(w) != 0) return kNoWorkspace;
    const uint32_t tiled = tiledWorkspaceOf(w.id);
    if (tiled != kNoWorkspace) return tiled;
    return w.floating() && current ? w.workspace : kNoWorkspace;
}

uint32_t Interface::lastUsedStripWorkspace() const {
    const bool current = wsCount() == world.workspaces.count;
    auto isDynamic = [this](uint32_t ws) { return ws != kNoWorkspace && ws != 0 && fixedOf(ws) == 0; };
    for (uint64_t id : focusOrder_)
        if (auto it = world.windows.find(id); it != world.windows.end())
            if (const uint32_t ws = stripWorkspaceOf(it->second, current); isDynamic(ws)) return ws;
    for (auto &[id, w] : world.windows)
        if (const uint32_t ws = stripWorkspaceOf(w, current); isDynamic(ws)) return ws;
    return 0;
}

uint64_t Interface::lastUsedOn(uint32_t output, uint32_t ws, uint64_t but) const {
    // The world's workspace numbers lag an insert just made; a floating window's is all there is.
    const bool current = wsCount() == world.workspaces.count;
    auto there = [&](const Window &w) {
        if (w.id == but) return false;
        if (output) return w.mapped() && !w.minimized() && !pips_.count(w.id) && extraOutputOf(w) == output;
        return stripWorkspaceOf(w, current) == ws;
    };
    for (uint64_t id : focusOrder_)
        if (auto it = world.windows.find(id); it != world.windows.end() && there(it->second)) return id;
    for (auto &[id, w] : world.windows)
        if (there(w)) return id;
    return 0;
}

void Interface::focusOutput(uint32_t id, uint64_t but) {
    host.activate(lastUsedOn(id, 0, but));  // 0: no window has the keyboard
}

void Interface::focusStrip(uint32_t ws) {
    host.activate(lastUsedOn(0, ws));
}

void Interface::pointerToMain() {
    if (!pointerOutput()) return;
    host.pointerWarp(world.output.rect.w / 2.0, world.output.rect.h / 2.0);
}

void Interface::showOutput(const OutputInfo &o) {
    if (drag_.phase != Drag::Idle) return;
    const uint32_t id = o.id;
    const ms_rect r = o.rect;
    if (overviewShown()) closeOverview();
    focusOutput(id);
    host.pointerWarp(r.x + r.w / 2.0, r.y + r.h / 2.0);
}

void Interface::enterStrip(uint32_t ws) {
    if (world.outputs.size() < 2 || drag_.phase != Drag::Idle) return;
    // The core's own pick may be a window on an extra monitor (it shows on every workspace).
    focusStrip(ws);
    pointerToMain();
}

// The strip went to another workspace by any other way (a swipe, the bar, a launch): the keyboard
// off the extra monitors. Looked at a moment later: restoring a window passes by the home one.
void Interface::stripSwitched(uint32_t active) {
    const uint64_t uid = active < wsUids_.size() ? wsUids_[active] : 0;
    if (world.outputs.size() < 2) {
        stripUid_ = uid;
        return;
    }
    if (uid != stripUid_ && !stripSwitchTimer_) stripSwitchTimer_ = host.timerStart(kSwitchMs, false);
}

bool Interface::stripSwitchTimer(ms_handle t) {
    if (!t || t != stripSwitchTimer_) return false;
    stripSwitchTimer_ = 0;
    const uint32_t active = world.workspaces.active;
    const uint64_t uid = active < wsUids_.size() ? wsUids_[active] : 0;
    const bool went = stripUid_ && uid && uid != stripUid_ && !stripMovedItself_;
    stripUid_ = uid;
    stripMovedItself_ = false;
    if (!went || overviewShown() || drag_.phase != Drag::Idle) return true;
    if (const Window *f = world.focused(); f && extraOutputOf(*f)) focusStrip(active);
    return true;
}

// ---- windows ---------------------------------------------------------------------

void Interface::outputToWorkspace(uint64_t id, uint32_t at) {
    auto it = world.windows.find(id);
    if (it == world.windows.end()) return;
    const Window &w = it->second;
    releaseFromOutput(id, at);
    host.moveToWorkspace(id, at);
    if (tiles(w)) {
        tileTree(at).addWindow(id);
        layoutWorkspace(at, id);
    } else {
        host.item(w.surface, Item().reset(MS_ITEM_RECT | MS_ITEM_CONFIGURE));  // where the core floats it
    }
}

bool Interface::placeOnOutput(uint64_t id, const OutputInfo &o) {
    const Window &w = world.windows.at(id);
    if (tiles(w)) return moveToOutput(id, o.id);
    const int cw = std::min(w.rect.w, o.rect.w), ch = std::min(w.rect.h, o.rect.h);
    if (w.workspace != 0) host.moveToWorkspace(id, 0);
    host.item(w.surface, Item().space(MS_SPACE_OUTPUT(o.id)).rect((o.rect.w - cw) / 2, (o.rect.h - ch) / 2, cw, ch).instant());
    scheduleCleanup();
    return true;
}

// The core gives a floating window the main monitor's size for full screen: on another one its own.
void Interface::floatFullOnOutput(const Window &w, const OutputInfo &o) {
    const auto was = outFull_.find(w.id);
    if (w.fullscreen() == (was != outFull_.end())) return;
    ms_rect r{0, 0, o.rect.w, o.rect.h};
    if (w.fullscreen()) {
        const int cw = std::min(w.rect.w, o.rect.w), ch = std::min(w.rect.h, o.rect.h);
        outFull_[w.id] = {(o.rect.w - cw) / 2, (o.rect.h - ch) / 2, cw, ch};
    } else {
        r = was->second;
        outFull_.erase(was);
    }
    host.item(w.surface, Item().space(MS_SPACE_OUTPUT(o.id)).rect(r.x, r.y, r.w, r.h).configure(r.w, r.h));
}

// A program (a game's own "monitor" setting) asked for full screen on another monitor.
bool Interface::onFullscreenMonitor(uint64_t id, uint32_t output) {
    const auto it = world.windows.find(id);
    if (it == world.windows.end() || drag_.phase != Drag::Idle) return false;
    const Window &w = it->second;
    if (w.minimized() || pips_.count(id) || extraOutputOf(w) == output) return false;
    const bool here = w.focused() || !w.mapped();
    if (output) {
        const OutputInfo *o = world.extraOutput(output);
        if (!o || (tiles(w) && !placeOnOutput(id, *o))) return false;
        if (!tiles(w)) {
            if (w.workspace != 0) host.moveToWorkspace(id, 0);
            floatFullOnOutput(w, *o);
            scheduleCleanup();
        }
        if (here) host.pointerWarp(o->rect.x + o->rect.w / 2.0, o->rect.y + o->rect.h / 2.0);
        return true;
    }
    const uint32_t at = tiles(w) ? insertSolo() : insertFor(w);
    if (at == kNoWorkspace) return false;
    outputToWorkspace(id, at);
    if (here) {
        host.activateWorkspace(at);
        host.activate(id);
        pointerToMain();
    }
    scheduleCleanup();
    return true;
}

bool Interface::moveToNumberedOutput(uint64_t id, const OutputInfo &o) {
    const Window &w = world.windows.at(id);
    const uint32_t from = extraOutputOf(w), to = o.id;
    if (from == to) {
        // Already there: the toggle, as a numbered workspace's.
        const uint32_t at = insertFor(w);
        if (at == kNoWorkspace) return false;
        outputToWorkspace(id, at);
        host.activateWorkspace(at);
        host.activate(id);
        pointerToMain();
        scheduleCleanup();
        return true;
    }
    const uint32_t active = world.workspaces.active;
    if (!placeOnOutput(id, o)) return false;
    // The window goes, the focus stays.
    if (w.focused()) host.activate(lastUsedOn(from, active, id));
    return true;
}

// ---- by direction ------------------------------------------------------------------

uint32_t Interface::currentOutput() const {
    if (const Window *f = world.focused()) return extraOutputOf(*f);
    const OutputInfo *o = pointerOutput();
    return o ? o->id : 0;
}

// The nearest monitor wholly past this one's edge that way; one level with it before one off to
// the side, then the one whose middle is closest.
const OutputInfo *Interface::outputBeside(uint32_t from, int dx, int dy) const {
    const OutputInfo *cur = nullptr, *best = nullptr;
    for (auto &o : world.outputs)
        if (from ? o.id == from : o.primary) cur = &o;
    if (!cur) return nullptr;
    const ms_rect c = cur->rect;
    long bestScore = 0;
    for (auto &o : world.outputs) {
        if (&o == cur) continue;
        const ms_rect r = o.rect;
        const int gap = dx > 0 ? r.x - (c.x + c.w) : dx < 0 ? c.x - (r.x + r.w) : dy > 0 ? r.y - (c.y + c.h) : c.y - (r.y + r.h);
        if (gap < -1) continue;  // (a pixel: fractional scales' rounding)
        const int aside = dx ? std::max({0, r.y - (c.y + c.h) + 1, c.y - (r.y + r.h) + 1}) : std::max({0, r.x - (c.x + c.w) + 1, c.x - (r.x + r.w) + 1});
        const int off = dx ? std::abs(2 * r.y + r.h - 2 * c.y - c.h) : std::abs(2 * r.x + r.w - 2 * c.x - c.w);
        const long score = (aside ? 1000000000L : 0) + (std::max(0, gap) + long(aside)) * 10000L + off;
        if (!best || score < bestScore) best = &o, bestScore = score;
    }
    return best;
}

void Interface::focusMonitor(int dx, int dy) {
    const OutputInfo *o = outputBeside(currentOutput(), dx, dy);
    if (!o || drag_.phase != Drag::Idle) return;
    if (o->primary) enterStrip(world.workspaces.active);
    else showOutput(*o);
}

bool Interface::moveToMonitor(int dx, int dy) {
    const Window *f = world.focused();
    if (!f || !f->mapped() || f->minimized() || pips_.count(f->id) || agentBars(f->id) || drag_.phase != Drag::Idle) return false;
    const uint64_t id = f->id;
    const OutputInfo *o = outputBeside(extraOutputOf(*f), dx, dy);
    if (!o) return false;
    if (!o->primary) {
        const ms_rect r = o->rect;
        if (!placeOnOutput(id, *o)) return false;  // full: its own limit
        if (overviewShown()) closeOverview();
        host.activate(id);
        host.pointerWarp(r.x + r.w / 2.0, r.y + r.h / 2.0);
        return true;
    }
    // The main one: the workspace in view if it has room, else a new one after it.
    uint32_t at = world.workspaces.active;
    if (covers(*f) && tiles(*f)) {
        at = insertSolo();
        if (at == kNoWorkspace) return false;
    } else if (at == 0 || fixedOf(at) > kFixedCount || isSolo(at) || (tiles(*f) && !roomOn(at, id))) {
        ++at;
        if (!insertWorkspace(at)) return false;
    }
    if (overviewShown()) closeOverview();
    outputToWorkspace(id, at);
    host.activateWorkspace(at);
    host.activate(id);
    pointerToMain();
    scheduleCleanup();
    return true;
}

bool Interface::monitorKey(uint32_t sym, uint32_t mods) {
    if (world.outputs.size() < 2 || !(mods & MS_MOD_MAIN) || !(mods & MS_MOD_CTRL) || !(mods & MS_MOD_ALT)) return false;
    int dx = 0, dy = 0;
    switch (sym) {
    case 0xff51: case 'h': case 'H': dx = -1; break;
    case 0xff52: case 'k': case 'K': dy = -1; break;
    case 0xff53: case 'l': case 'L': dx = 1; break;
    case 0xff54: case 'j': case 'J': dy = 1; break;
    default: return false;
    }
    if (mods & MS_MOD_SHIFT) moveToMonitor(dx, dy);
    else focusMonitor(dx, dy);
    return true;  // none that way: nothing, not the core's workspace step
}

const OutputInfo *Interface::outputForNew(const LaunchMatch &launch, uint32_t assigned, uint32_t blocked) const {
    if (assigned) return fixedMonitor(assigned);
    uint32_t id = 0;
    // A later window of a launch: with its first.
    if (auto f = launch.with ? world.windows.find(launch.with) : world.windows.end(); f != world.windows.end()) id = extraOutputOf(f->second);
    if (!outputFixed(id)) {
        if (const Window *f = world.focused()) id = extraOutputOf(*f);
        else if (const OutputInfo *o = pointerOutput()) id = o->id;
    }
    const uint32_t n = outputFixed(id);
    if (!n || n == blocked || (workspaceReserved_ & stillwater::util::reservedBit(n))) return nullptr;
    if (auto t = outTiles_.find(id); t != outTiles_.end() && holdsMaximized(t->second)) return nullptr;
    return world.extraOutput(id);
}

// One opened there for an offscreen launch: the core gives a window that maps the focus; back it goes.
void Interface::outQuietMapped(uint32_t what, const Window &w) {
    if (outQuiet_.empty() || (what != MS_REMOVED && !w.mapped()) || !outQuiet_.erase(w.id) || what == MS_REMOVED || !w.focused()) return;
    if (!focusOrder_.empty() && focusOrder_.front() != w.id) host.activate(focusOrder_.front());
}

void Interface::settleNumbered() {
    const std::vector<uint32_t> shown = fixedShown_;
    for (uint32_t n : shown) {
        const OutputInfo *o = fixedMonitor(n);
        if (!o) continue;
        const uint32_t id = o->id;
        uint32_t at = fixedIndex(n), over = kNoWorkspace;
        std::vector<uint64_t> wins = tiles_[at].windows();
        if (wsCount() == world.workspaces.count)
            for (auto &[wid, w] : world.windows)
                if (w.floating() && w.mapped() && !w.minimized() && w.workspace == at && !extraOutputOf(w) && !pips_.count(wid) && !ridesOwner(wid)) wins.push_back(wid);
        for (uint64_t wid : wins) {
            auto it = world.windows.find(wid);
            if (it == world.windows.end()) continue;
            const bool focused = it->second.focused();
            if (moveToNumberedOutput(wid, *o)) {
                if (focused) host.activate(wid);
                continue;
            }
            // Full: what is left, together on new workspaces at the dynamic ones' end.
            if (over == kNoWorkspace || !roomOn(over, wid)) {
                uint32_t ins = firstFixed();
                if (!insertWorkspace(ins)) break;
                over = ins;
            }
            const uint32_t was = tiledWorkspaceOf(wid);
            if (was != kNoWorkspace) tiles_[was].remove(wid);
            tileTree(over).addWindow(wid);
            host.moveToWorkspace(wid, over);
            layoutWorkspace(over, wid);
        }
        host.info("workspace " + std::to_string(n) + " is on output " + std::to_string(id) + " now");
    }
}

}  // namespace stillwater::iface
