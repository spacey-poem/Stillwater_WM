// Floating containers: one floating window (and its dialogs) on the PiP layer, shown on the bar
// as one icon of its own between the running windows and the minimized tray.
//  - Not a real workspace: the window keeps the PiP layer's behaviour (roles/pip.cpp): fixed to
//    the screen over whatever workspace is up, exactly its own size (clicks around it reach the
//    windows below), folded away while the overview is open, never in the overview or Alt+Tab.
//  - Which windows: plugin apps whose manifest asks for the PiP layer (the scratchpad), by
//    themselves; any floating window of its own the person puts in (the window menu's "Float in
//    container", `msg plugin containers in <id>`), until they take it out again. Browser and
//    player video PiP stays on the plain layer unless put in.
//  - The bar's icon ("flt:<id>"): a hidden container is shown and focused, a shown one focused,
//    a focused one hidden (minimized). Minimized, it is not in the tray: its icon brings it back.
//    Closed, its icon goes; an empty section's dividers ease shut.
//  - Also small windows that ask to be always on top (onTopCheck; input.conf float_on_top): X11's
//    only, as they open. Wayland has no such request, and xwayland-satellite drops X11's.
// Off with input.conf float_containers=0 (Settings > Keyboard > Typing): PiP apps are listed as
// running windows again and nothing can be put in.

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>

namespace stillwater::iface {

bool Interface::floatContainersOn() const {
    auto it = settings_.input.find("float_containers");
    return it == settings_.input.end() || it->second != "0";
}

bool Interface::inContainer(uint64_t id) const {
    if (!floatContainersOn() || !pips_.count(id)) return false;
    return pipApps_.count(id) > 0 || floatUser_.count(id) > 0;
}

bool Interface::canFloatContain(const Window &w) const {
    if (!floatContainersOn() || !w.mapped() || w.parent || w.output || w.fullscreen()) return false;
    if (pipVideoFor(w)) return false;  // a player's controls ride their video
    return w.floating() || pips_.count(w.id);
}

// The apps whose always-on-top window the person took out of its container: it isn't put in again
// until they put one in themselves. One app id a line.
bool Interface::onTopApp(const std::string &appId) {
    if (!onTopNot_) {
        onTopNot_.emplace();
        std::ifstream in(accountConfigPath("on-top-out.conf"));
        for (std::string line; std::getline(in, line);)
            if (!line.empty()) onTopNot_->insert(line);
    }
    return !onTopNot_->count(appId);
}

void Interface::onTopAppSet(const std::string &appId, bool on) {
    if (appId.empty() || onTopApp(appId) == on) return;
    if (on) onTopNot_->erase(appId);
    else onTopNot_->insert(appId);
    std::ofstream out(accountConfigPath("on-top-out.conf"), std::ios::trunc);
    for (const std::string &a : *onTopNot_) out << a << '\n';
}

// A small window that opens asking for always-on-top (a call's floating video, a mini player, a
// timer) goes into a container, once. Not: anything over a quarter of the screen, full screen, a
// game, a dialog or splash, an app the person took out before. Its pop-ups come along (Zoom's
// share controls are one: satellite hangs them on the focused window).
void Interface::onTopCheck(const Window &w) {
    constexpr int kTries = 6, kMargin = 24, kStep = 32;
    if (onTopSeen_.count(w.id) || !xPids_.count(w.id)) return;  // X11 windows only (glue/x11_glue.cpp)
    const auto s = settings_.input.find("float_on_top");
    const bool on = floatContainersOn() && (s == settings_.input.end() || s->second != "0");
    if (!on || floatUser_.count(w.id) || w.parent || w.output || w.fullscreen() || !onTopApp(w.appId)) {
        onTopSeen_[w.id] = false;
        return;
    }
    X11Clients::Asks a;
    if (!x11_ || !x11_->asksOf(w.appId, w.title, a)) {  // its title may still be on the way
        if (++onTopTries_[w.id] >= kTries) onTopSeen_[w.id] = false;
        return;
    }
    const ms_rect screen = world.output.rect, u = world.output.usable;
    const double scale = xScale();
    const int bw = int(std::lround(a.w / scale)), bh = int(std::lround(a.h / scale));
    const bool small = bw > 1 && bh > 1 && bw <= u.w && bh <= u.h && int64_t(bw) * bh * 4 <= int64_t(screen.w) * screen.h;
    const bool put = a.above && !a.fullscreen && !a.modal && a.companion && !a.ofAWindow && small && gamePlaceReason(w).empty();
    onTopSeen_[w.id] = put;
    if (!put) return;
    // Where it asked to be (roles/x11_places.cpp: its pop-ups come along right), else top left.
    int n = 0;
    for (const auto &[id, in] : onTopSeen_) n += in && id != w.id && floatUser_.count(id);
    const int off = kMargin + (n % 6) * kStep;
    floatUser_.insert(w.id);
    onTopNatural_.insert(w.id);
    const auto asked = xTops_.count(w.id) ? xAskOf(w.id, true) : std::nullopt;
    const int initW = w.mapped() && w.rect.w > 1 ? w.rect.w : bw;
    const int initH = w.mapped() && w.rect.h > 1 ? w.rect.h : bh;
    pipRects_[w.id] = {asked ? asked->x : u.x + std::min(off, u.w - initW), asked ? asked->y : u.y + std::min(off, u.h - initH), initW, initH};
    host.info("on top: window " + std::to_string(w.id) + " (" + w.appId + ") in a floating container");
}

bool Interface::containerIn(uint64_t id) {
    auto it = world.windows.find(id);
    if (it == world.windows.end() || inContainer(id) || agentBars(id) || !canFloatContain(it->second)) return false;
    const Window &w = it->second;
    const ms_rect s = world.output.rect;
    ms_rect b = pipRects_.count(id) ? pipRects_[id] : w.rect;
    b.w = std::clamp(b.w, 1, std::max(1, s.w)), b.h = std::clamp(b.h, 1, std::max(1, s.h));
    // Where it is if that is on the screen, else the screen's middle (a strip workspace's rect
    // can sit beside the screen in the layout).
    if (b.x < 0 || b.y < 0 || b.x + b.w > s.w || b.y + b.h > s.h) b.x = (s.w - b.w) / 2, b.y = (s.h - b.h) / 2;
    floatUser_.insert(id);
    onTopAppSet(w.appId, true);
    pipRects_[id] = b;
    pipWindow(MS_CHANGED, w);
    skiaBarSync();
    return true;
}

bool Interface::containerOut(uint64_t id) {
    if (!floatUser_.erase(id)) return false;
    onTopNatural_.erase(id);
    auto it = world.windows.find(id);
    if (it == world.windows.end()) return true;
    if (auto s = onTopSeen_.find(id); s != onTopSeen_.end() && s->second) onTopAppSet(it->second.appId, false);
    pipWindow(MS_CHANGED, it->second);  // no longer PiP: its item reset, back in the layout
    pipRects_.erase(id);
    if (it->second.minimized()) host.setMinimized(id, false);
    host.moveToWorkspace(id, world.workspaces.active);
    host.setFloating(id, true);
    host.activate(id);
    skiaBarSync();
    return true;
}

bool Interface::containerToggle(uint64_t id) {
    auto it = world.windows.find(id);
    if (it == world.windows.end() || !inContainer(id)) return false;
    const Window &w = it->second;
    if (w.minimized()) {
        host.setMinimized(id, false);
        host.activate(id);
    } else if (!w.focused()) {
        host.activate(id);
    } else {
        host.setMinimized(id, true);
    }
    return true;
}

std::string Interface::containersMsg(std::string_view args) {
    while (!args.empty() && args.front() == ' ') args.remove_prefix(1);
    if (!args.empty()) {
        const size_t sp = args.find(' ');
        const std::string_view verb = args.substr(0, sp), rest = sp == std::string_view::npos ? std::string_view{} : args.substr(sp + 1);
        uint64_t id = 0;
        if (rest == "focused") {
            for (auto &[wid, w] : world.windows)
                if (w.focused()) id = wid;
        } else {
            std::from_chars(rest.data(), rest.data() + rest.size(), id);
        }
        bool ok = false;
        if (verb == "toggle") ok = containerToggle(id);
        else if (verb == "in") ok = containerIn(id);
        else if (verb == "out") ok = containerOut(id);
        else return "usage: containers [toggle|in|out <id|focused>]\n";
        return ok ? "ok\n" : "refused\n";
    }
    if (!floatContainersOn()) return "floating containers are off\n";
    std::string o;
    for (uint64_t id : pips_) {
        if (!inContainer(id)) continue;
        auto w = world.windows.find(id);
        if (w == world.windows.end()) continue;
        o += std::to_string(id) + (pipApps_.count(id) ? " app " : " user ") + w->second.appId +
             (w->second.minimized() ? " hidden" : w->second.focused() ? " focused" : " shown") + "\n";
    }
    return o.empty() ? "no floating containers\n" : o;
}

}  // namespace stillwater::iface
