// The Alt+Tab window switcher (the original's Server::switcherStep and
// friends, shortcuts.cpp + seat.cpp's key half).
//
// Windows are ranked most recently focused first (focusOrder_, fed from
// the world's focus flag); never-focused ones follow in id order. While
// Alt is held each Tab really activates the pick (the camera goes to its
// workspace, the focus frame shows it) but the order stays frozen;
// letting go of Alt commits the pick as the most recent, Escape puts the
// starting window back. The first Tab lands on the last used window.
//
// Tab 1 is the last used window wherever it is; after that the walk
// finishes that window's workspace, then the one we started on, then the
// rest by recency, one workspace at a time instead of zig-zagging.
//
// The shell's SwitcherPopout shows EVENT:SWITCHER {index, items} on every
// step and closes on EVENT:SWITCHER_END.
//
// Over a fullscreen window Alt+Tab doesn't switch away: it takes the
// window out of fullscreen (the original runs its ✕ badge up first; the
// core has no badge), and the next Alt+Tab is an ordinary one.
//
// Not carried: the per-workspace focus memory the original restores on
// Escape. The core remembers a workspace's window from its own focus
// history, so a workspace passed through while cycling keeps the window
// visited there as its last.

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <sstream>
#include <unordered_map>

namespace stillwater::iface {

namespace {
constexpr uint32_t kTab = 0xff09, kIsoLeftTab = 0xfe20, kEscape = 0xff1b;
constexpr uint32_t kAltL = 0xffe9, kAltR = 0xffea;
constexpr uint32_t kLeft = 0xff51, kRight = 0xff53;
}  // namespace

// Every window event: the MRU order, and windows leaving an open switcher.
void Interface::switcherWindow(uint32_t what, const Window &w) {
    if (what == MS_REMOVED) {
        switcherForget(w.id);
        return;
    }
    // Frozen while cycling: each step focuses one, and that must not
    // reshuffle the order being walked.
    if (w.focused() && !switcher_.active) switcherPromote(w.id);
}

void Interface::switcherPromote(uint64_t id) {
    auto it = std::find(focusOrder_.begin(), focusOrder_.end(), id);
    if (it == focusOrder_.begin() && it != focusOrder_.end()) return;
    if (it != focusOrder_.end()) std::rotate(focusOrder_.begin(), it, it + 1);
    else focusOrder_.insert(focusOrder_.begin(), id);
}

void Interface::switcherForget(uint64_t id) {
    focusOrder_.erase(std::remove(focusOrder_.begin(), focusOrder_.end(), id), focusOrder_.end());
    if (!switcher_.active) return;
    auto &list = switcher_.list;
    auto it = std::find(list.begin(), list.end(), id);
    if (it == list.end()) return;
    const int pos = static_cast<int>(it - list.begin());
    list.erase(it);
    if (switcher_.origin == id) switcher_.origin = 0;
    if (list.size() < 2) {
        switcher_ = Switcher{};
        switcherUiHide();
        broadcast("EVENT:SWITCHER_END");
        return;
    }
    if (pos < switcher_.index) --switcher_.index;
    switcher_.index = std::min<int>(switcher_.index, static_cast<int>(list.size()) - 1);
    switcherBroadcast();
}

std::vector<uint64_t> Interface::switcherList(uint64_t origin) const {
    // Rank = position in the MRU list; never-focused windows after every
    // focused one.
    std::vector<std::pair<size_t, uint64_t>> ranked;
    size_t n = 0;
    for (auto &[id, w] : world.windows) {
        ++n;
        if (!w.mapped() || w.minimized() || pips_.count(id)) continue;
        auto it = std::find(focusOrder_.begin(), focusOrder_.end(), id);
        const size_t rank = it != focusOrder_.end() ? size_t(it - focusOrder_.begin()) : focusOrder_.size() + n;
        ranked.emplace_back(rank, id);
    }
    // The current window leads regardless of where it sits in the MRU.
    std::sort(ranked.begin(), ranked.end(), [origin](const auto &a, const auto &b) {
        if ((a.second == origin) != (b.second == origin)) return a.second == origin;
        return a.first < b.first;
    });
    std::vector<uint64_t> list;
    for (auto &r : ranked) list.push_back(r.second);
    if (list.size() < 3) return list;

    auto wsOf = [this](uint64_t id) { return world.windows.at(id).workspace; };
    std::unordered_map<uint32_t, size_t> groupOrder;
    groupOrder[wsOf(list[1])] = 0;
    groupOrder.emplace(wsOf(list[0]), 1);
    for (size_t i = 2; i < list.size(); ++i) groupOrder.emplace(wsOf(list[i]), i);  // list is in recency order
    std::stable_sort(list.begin() + 2, list.end(),
                     [&](uint64_t a, uint64_t b) { return groupOrder[wsOf(a)] < groupOrder[wsOf(b)]; });
    return list;
}

void Interface::switcherBroadcast() {
    std::ostringstream j;
    j << "EVENT:SWITCHER {\"index\":" << switcher_.index << ",\"items\":[";
    bool first = true;
    for (uint64_t id : switcher_.list) {
        auto it = world.windows.find(id);
        if (it == world.windows.end()) continue;
        const Window &w = it->second;
        j << (first ? "" : ",") << "{\"id\":" << id << ",\"app_id\":\"" << jsonEscape(w.appId) << "\",\"title\":\""
          << jsonEscape(w.title) << "\",\"workspace\":" << w.workspace << "}";
        first = false;
    }
    j << "]}";
    broadcast(j.str());
    switcherUiShow();
}

// First call opens the switcher, later ones move the selection (+1
// forward, -1 back, wrapping).
void Interface::switcherStep(int dir) {
    bool opened = false;
    if (!switcher_.active) {
        if (overviewShown()) return;
        const Window *focused = world.focused();
        const uint64_t origin = focused ? focused->id : 0;
        auto list = switcherList(origin);
        if (list.size() < 2) return;
        switcher_.list = std::move(list);
        switcher_.origin = origin;
        switcher_.index = 0;
        switcher_.active = true;
        opened = true;
    }
    const int n = static_cast<int>(switcher_.list.size());
    switcher_.index = ((switcher_.index + dir) % n + n) % n;
    host.activate(switcher_.list[switcher_.index]);
    switcherBroadcast();
    if (opened && barFloats()) skiaBarSync();  // it comes out with it
}

void Interface::switcherSelect(int index) {
    if (!switcher_.active || index < 0 || index >= static_cast<int>(switcher_.list.size())) return;
    switcher_.index = index;
    host.activate(switcher_.list[switcher_.index]);
    switcherCommit();
}

void Interface::switcherCommit() {
    if (!switcher_.active) return;
    const uint64_t picked = switcher_.list[switcher_.index];
    switcherTook_ = picked;
    switcher_ = Switcher{};
    // The pick becomes most recent now that the order is unfrozen.
    switcherPromote(picked);
    switcherUiHide();
    broadcast("EVENT:SWITCHER_END");
    if (barFloats()) skiaBarSync();
}

void Interface::switcherCancel() {
    if (!switcher_.active) return;
    const uint64_t origin = switcher_.origin;
    switcherTook_ = origin;
    switcher_ = Switcher{};
    if (origin && world.windows.count(origin)) host.activate(origin);
    switcherUiHide();
    broadcast("EVENT:SWITCHER_END");
    if (barFloats()) skiaBarSync();
}

// Alt+Tab / Alt+Shift+Tab step, Escape cancels. Commit is on Alt's release
// (switcherKeyRelease); a press arriving with Alt already up (its release
// lost to another keyboard, a reload) commits first.
bool Interface::switcherKey(uint32_t sym, uint32_t mods) {
    if (switcher_.active && !(mods & MS_MOD_ALT)) switcherCommit();
    const bool tab = sym == kTab || sym == kIsoLeftTab;
    if (tab && (mods & MS_MOD_ALT) && !(mods & (MS_MOD_LOGO | MS_MOD_CTRL))) {
        if (fullscreenShown()) {
            for (auto &[id, w] : world.windows)
                if (w.mapped() && w.fullscreen() && w.workspace == world.workspaces.active) host.setFullscreen(id, false);
            return true;
        }
        const bool back = (mods & MS_MOD_SHIFT) || sym == kIsoLeftTab;
        switcherStep(back ? -1 : 1);
        return true;
    }
    if (switcher_.active && (sym == kLeft || sym == kRight)) {
        switcherStep(sym == kLeft ? -1 : 1);
        return true;
    }
    if (switcher_.active && sym == kEscape) {
        switcherCancel();
        return true;
    }
    return false;
}

void Interface::switcherKeyRelease(uint32_t sym) {
    if (switcher_.active && (sym == kAltL || sym == kAltR)) switcherCommit();
}

}  // namespace stillwater::iface
