// The JSON replies: GET_WINDOWS (ipc_server.cpp's shape, which
// thumbnail_client.cpp parses) and LIST_USERS (user_switch.cpp's).

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <pwd.h>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

// The core's count moved without us (its own insert, a user switch): fresh
// uids at the end, or the end ones dropped.
void Interface::syncWorkspaceUids() const {
    const uint32_t n = world.workspaces.count;
    if (n == wsUidsSeenCount_ && !wsUids_.empty()) return;
    wsUidsSeenCount_ = n;
    // One of our own changes, told back: the list has it, and those after it, which the core hadn't heard of when it said this.
    const auto now = std::chrono::steady_clock::now();
    while (!wsSpliced_.empty() && now - wsSpliced_.front().second > std::chrono::seconds(2)) wsSpliced_.pop_front();
    const auto ours = std::find_if(wsSpliced_.begin(), wsSpliced_.end(), [&](const auto &s) { return s.first == n; });
    if (ours != wsSpliced_.end()) {
        wsSpliced_.erase(wsSpliced_.begin(), ours + 1);
        return;
    }
    wsSpliced_.clear();
    while (wsUids_.size() < n) wsUids_.push_back(nextWsUid_++);
    if (wsUids_.size() > n) wsUids_.resize(n);
}

uint64_t Interface::workspaceUid(uint32_t index) const {
    syncWorkspaceUids();
    return index < wsUids_.size() ? wsUids_[index] : 0;
}

// The plugin inserted (or removed) the workspace at `at`: the core's list
// has it now; the world mirror only on the next loop (later still from a
// process of its own), so the count seen stays the mirror's.
void Interface::workspaceUidsSplice(uint32_t at, bool inserted) {
    syncWorkspaceUids();
    if (inserted) wsUids_.insert(wsUids_.begin() + std::min<size_t>(at, wsUids_.size()), nextWsUid_++);
    else if (at < wsUids_.size()) wsUids_.erase(wsUids_.begin() + at);
    wsSpliced_.emplace_back(uint32_t(wsUids_.size()), std::chrono::steady_clock::now());
}

std::string Interface::windowsJson() const {
    const ms_rect u = world.output.usable;
    std::ostringstream j;
    auto win = [&](const Window &w) {
        j << "{\"id\":" << w.id << ",\"title\":\"" << jsonEscape(w.title) << "\",\"app_id\":\"" << jsonEscape(w.appId)
          << "\",\"focused\":" << (w.focused() ? "true" : "false") << ",\"x\":" << w.rect.x << ",\"y\":" << w.rect.y
          << ",\"width\":" << w.rect.w << ",\"height\":" << w.rect.h << ",\"maximized\":" << (w.maximized() ? "true" : "false")
          << ",\"fullscreen\":" << (w.fullscreen() ? "true" : "false") << ",\"pid\":" << w.pid
          << ",\"responsive\":" << (windowHung(w.id) ? "false" : "true")
          << ",\"close_pending\":" << (windowClosePending(w.id) ? "true" : "false") << ",\"urgent\":false}";
    };
    j << "{\"usable\":{\"x\":" << u.x << ",\"y\":" << u.y << ",\"width\":" << u.w << ",\"height\":" << u.h << "},";
    j << "\"active\":" << world.workspaces.active << ",\"workspaces\":[";
    for (uint32_t i = 0; i < world.workspaces.count; ++i) {
        if (i) j << ',';
        j << "{\"id\":" << i << ",\"uid\":" << workspaceUid(i) << ",\"fixed\":" << fixedOf(i) << ",\"box\":{\"x\":" << u.x << ",\"y\":" << u.y << ",\"width\":" << u.w
          << ",\"height\":" << u.h << "},\"windows\":[";
        bool first = true;
        for (auto &[id, w] : world.windows) {
            // PiP windows are in no workspace (the dock shows no icon for
            // them): their own list below.
            if (!w.mapped() || w.workspace != i || w.minimized() || pips_.count(id)) continue;
            if (!first) j << ',';
            first = false;
            win(w);
        }
        j << "]}";
    }
    j << "],\"minimized\":[";
    bool first = true;
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || !w.minimized() || dialogsDownWith_.count(id)) continue;  // down with its window: not its own tray tile
        if (!first) j << ',';
        first = false;
        win(w);
    }
    // Floating over every workspace: a third list, so the shell's media
    // focus still sees a player (not its controls window).
    j << "],\"pip\":[";
    first = true;
    for (auto &[id, w] : world.windows) {
        if (!w.mapped() || w.minimized() || !pips_.count(id) || pipVideoFor(w)) continue;
        if (!first) j << ',';
        first = false;
        win(w);
    }
    j << "]}";
    return j.str();
}

}  // namespace stillwater::iface
