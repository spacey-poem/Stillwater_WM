// Hung windows: the wlroots compositor's ping rotation (Server::
// handlePingTick, Window::ping), on the core's window_ping().
//
// Only the windows where a hang matters to the user right now are pinged:
// the focused one (what they're trying to use), ones already flagged hung
// (to notice them recovering) and ones asked to close (a hung app ignoring
// Mod+Q, the dock's Close). A busy app on another workspace is never flagged
// for nothing. A ping unanswered for kPingTimeoutMs marks the window
// unresponsive; GET_WINDOWS then says "responsive":false (and
// "close_pending":true for a close it never acted on), which the shell's
// HungAppPrompt and the dock's badge read, and FORCE_QUIT_WINDOW kills it.
//
// Pings are per client: every window of an app shares the one outstanding
// ping, so a stuck app shows hung on each of its windows we look at.
// Nothing here is stashed: after a reload the core's outstanding ping is
// still out, so the next tick finds a hung window again within a second.

#include "interface.hpp"

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <system_error>
#include <unistd.h>

namespace stillwater::iface {

namespace {
constexpr uint32_t kHeartbeatTickMs = 1000;
// The focused window is asked this often; hung and closing ones every tick.
constexpr int64_t kPingIntervalMs = 3000;
// The original's ping_timeout.
constexpr int64_t kPingTimeoutMs = 5000;

}  // namespace

void Interface::startHeartbeat() {
    if (!heartbeatTimer_) heartbeatTimer_ = host.timerStart(kHeartbeatTickMs, true);
}

// One look at `id`: send a ping if none is out, or see how long it has waited (onWindowPinged).
void Interface::heartbeatCheck(uint64_t id) {
    hangs_[id].lastCheckMs = static_cast<int64_t>(host.timeMs());
    const int64_t r = host.windowPing(id);
    if (!host.tellsPing()) onWindowPinged(id, r);
}

void Interface::onWindowPinged(uint64_t id, int64_t r) {
    const auto it = hangs_.find(id);
    if (it == hangs_.end()) return;
    Hang &h = it->second;
    if (r < 0) {  // gone, or a core without window_ping
        hangs_.erase(id);
        return;
    }
    if (r == 0) {
        // A fresh ping went out. One we were waiting on was answered first.
        if (h.inFlight) setHang(id, false, false);
        h.inFlight = true;
        return;
    }
    h.inFlight = true;  // ours, or another window of the same client's
    if (r >= kPingTimeoutMs) setHang(id, true, h.closePending);
}

void Interface::setHang(uint64_t id, bool hung, bool closePending) {
    auto it = hangs_.find(id);
    if (it == hangs_.end()) return;
    Hang &h = it->second;
    if (h.hung == hung && h.closePending == closePending) return;
    if (h.hung != hung) {
        auto w = world.windows.find(id);
        host.info("window " + std::to_string(id) + " (" + (w != world.windows.end() ? w->second.appId : std::string("?")) + ") is " +
                  (hung ? "not responding" : "responding again"));
    }
    const bool badge = h.hung != hung;
    h.hung = hung;
    h.closePending = closePending;
    windowsChanged();
    // The Skia docks' badge and menu banner: the world didn't change, so nothing else syncs them.
    if (badge) skiaBarSync();
    hungCardsSync();  // the overlay's card (ui/hung_glue.cpp)
}

bool Interface::heartbeatTimer(ms_handle t) {
    if (t != heartbeatTimer_) return false;
    const int64_t now = static_cast<int64_t>(host.timeMs());
    std::vector<uint64_t> due;
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped()) continue;
        auto it = hangs_.find(id);
        const bool watched = it != hangs_.end() && (it->second.hung || it->second.closePending);
        const bool focusDue = w.focused() && (it == hangs_.end() || now - it->second.lastCheckMs >= kPingIntervalMs);
        if (watched || focusDue) due.push_back(id);
    }
    for (uint64_t id : due) heartbeatCheck(id);
    // Unfocused windows nobody is waiting on drop out of the rotation.
    for (auto it = hangs_.begin(); it != hangs_.end();) {
        auto w = world.windows.find(it->first);
        const bool keep = w != world.windows.end() && (it->second.hung || it->second.closePending || w->second.focused());
        it = keep ? std::next(it) : hangs_.erase(it);
    }
    // A hung window gone fullscreen, or gone: its card follows (cheap when nothing hangs).
    if (!hungCards_.empty() || std::any_of(hangs_.begin(), hangs_.end(), [](const auto &h) { return h.second.hung; })) hungCardsSync();
    quiet_ = true;
    return true;
}

void Interface::heartbeatWindow(uint32_t what, const Window &w) {
    if (what != MS_REMOVED) return;
    hangs_.erase(w.id);
    if (!hungCards_.empty()) hungCardsSync();
}

// A close the app may never act on: ping now, so a hung one is offered a
// force quit instead of the close silently doing nothing.
void Interface::closeWindow(uint64_t id) {
    host.close(id);
    if (world.windows.find(id) == world.windows.end()) return;
    Hang &h = hangs_[id];
    h.inFlight = false;  // an answer to an earlier ping isn't an answer to this close
    heartbeatCheck(id);
    if (hangs_.count(id) && !hangs_[id].closePending) {
        hangs_[id].closePending = true;
        windowsChanged();
    }
}

bool Interface::forceQuitWindow(uint64_t id) {
    auto it = world.windows.find(id);
    if (it == world.windows.end()) return false;
    const Window &w = it->second;
    const uint32_t pid = w.pid;
    // Never the X server or its satellite, which own every X11 app's window (glue/x11_glue.cpp).
    if (pid <= 1 || pid == host.corePid() || isWindowServer(pid)) {
        host.error("force quit: refusing window " + std::to_string(id) + " (" + w.appId + "), pid " + std::to_string(pid));
        // Still worth asking it to go.
        closeWindow(id);
        return false;
    }
    host.info("force quit: killing pid " + std::to_string(pid) + " for window " + std::to_string(id) + " (" + w.appId + ")");
    return kill(static_cast<pid_t>(pid), SIGKILL) == 0;
}

bool Interface::windowHung(uint64_t id) const {
    auto it = hangs_.find(id);
    return it != hangs_.end() && it->second.hung;
}

bool Interface::windowClosePending(uint64_t id) const {
    auto it = hangs_.find(id);
    return it != hangs_.end() && it->second.closePending;
}

}  // namespace stillwater::iface
