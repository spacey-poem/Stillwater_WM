// X11 windows' processes. Every X11 app's window comes through xwayland-satellite, one Wayland
// client, so the core gives them all satellite's pid. At each event of such a window this asks
// Xwayland for the X client behind it (glue/x11_clients.hpp) and puts that pid in the world
// mirror (the same for a program behind the go-between, parts/keep_apps.hpp), before any role sees the window: launches (its scope), force quit and kill, the hung
// check, the privacy monitor's window lookup and PiP all read w.pid and get the real process.

#include "interface.hpp"

#include "parts/keep_apps.hpp"

#include "util/icons.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>

namespace stillwater::iface {

namespace {
constexpr int kMaxTries = 6;  // lookups per window that found nothing, then it keeps satellite's

}  // namespace

// The X server and its satellite, which own every X11 window on the Wayland side.
bool isWindowServer(uint32_t pid) {
    static std::map<uint32_t, bool> known;
    if (auto it = known.find(pid); it != known.end()) return it->second;
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
    const std::string name = ec ? "" : exe.filename().string();
    const bool server = name == "xwayland-satellite" || name == "Xwayland";
    if (known.size() > 256) known.clear();
    if (!ec) known[pid] = server;
    return server;
}

void Interface::xPidFix(uint32_t what, const Window &w) {
    if (what == MS_REMOVED) {
        xPids_.erase(w.id);
        xTries_.erase(w.id);
        behind_.erase(w.id);
        return;
    }
    auto it = world.windows.find(w.id);
    if (it == world.windows.end()) return;
    if (auto c = xPids_.find(w.id); c != xPids_.end()) {
        it->second.pid = c->second;  // the mirror was just refreshed with satellite's again
        return;
    }
    if (auto b = behind_.find(w.id); b != behind_.end()) it->second.pid = b->second;
    else if (const uint32_t pid = programBehind(w.pid)) behind_[w.id] = it->second.pid = pid;
    if (!w.pid || w.appId.empty() || !isWindowServer(w.pid)) return;
    int &tries = xTries_[w.id];
    if (tries >= kMaxTries) return;
    if (!x11_) {
        const char *display = std::getenv("DISPLAY");  // the core set it for satellite
        x11_ = std::make_unique<X11Clients>(display ? display : "");
    }
    const uint32_t satellite = w.pid;
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t pid = x11_->pidFor(w.appId, w.title);
    const std::string took = " (" + std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()) + " us)";
    if (!pid || pid == satellite) {
        ++tries;
        host.debug("x11: window " + std::to_string(w.id) + " (" + w.appId + "): " + (x11_->lastNote().empty() ? "no pid" : x11_->lastNote()) + took);
        return;
    }
    xPids_[w.id] = pid;
    it->second.pid = pid;
    // A Windows program ("notepad.exe"): its icon from this very process's exe.
    if (w.appId.size() > 4 && w.appId.compare(w.appId.size() - 4, 4, ".exe") == 0) setExeProcess(w.appId, pid);
    host.info("x11: window " + std::to_string(w.id) + " (" + w.appId + ") is pid " + std::to_string(pid) + took);
}

std::string Interface::xPidNote(uint64_t window) const {
    if (xPids_.count(window)) return " (x11)";
    auto t = xTries_.find(window);
    return t != xTries_.end() && t->second ? " (x11: not found, " + std::to_string(t->second) + " tries)" : "";
}

}  // namespace stillwater::iface
