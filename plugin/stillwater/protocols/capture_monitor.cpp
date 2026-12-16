// zmyshell_capture_monitor_v1 (protocols/myshell-capture-monitor-v1.xml,
// the original's capture_monitor.cpp): the shell's screen-recording
// indicator and screenshot log. The core reports every wlr-screencopy frame
// (capture_frame); frames are grouped by (client process, output) as the
// protocol says: a second frame within 1 s makes a session (back-dated to
// the first), a lone frame a screenshot, a session stops after 2 s without
// frames. set_blank (by executable, or per session) turns that process's
// captures gray (capture_blank).
// Only the shell sees the global (proto_global_allow by its executable).
// ext-image-copy-capture frames come here too (protocol 1 an output, 2 a
// window: `window`); the zmyshell protocol still names every source "screen".
// Who may capture at all, and the portal's grants: glue/cast_pick_glue.cpp.

#include "interface.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace stillwater::iface {

namespace {
enum : uint32_t { kMonitorDestroy = 0, kMonitorSetBlank };
enum : uint32_t { kSessionDestroy = 0, kSessionSetBlank };
enum : uint32_t { kEvSession = 0, kEvScreenshot };
enum : uint32_t { kEvClient = 0, kEvSource, kEvProtocol, kEvCursor, kEvDone, kEvStopped, kEvBlanked };
constexpr uint32_t kSourceOutput = 0, kProtoScreencopy = 0;
constexpr int64_t kSessionAfterMs = 1000, kStopAfterMs = 2000;
constexpr uint32_t kTickMs = 500;

// Another user's process (people's apps run as them, the compositor as its own account): its exe
// link can't be read, its command line can. The first argument, as a path if it is one.
std::string argv0Of(long pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    std::string a;
    std::getline(f, a, '\0');
    return a;
}
std::string exeOf(uint32_t pid) {
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
    return ec ? argv0Of(pid) : p.string();
}

// `name` on $PATH ("" if not found).
std::string onPath(const std::string &name) {
    const char *path = std::getenv("PATH");
    std::string all = path ? path : "/usr/local/bin:/usr/bin";
    size_t start = 0;
    while (start <= all.size()) {
        size_t end = all.find(':', start);
        if (end == std::string::npos) end = all.size();
        const std::string p = all.substr(start, end - start) + "/" + name;
        if (end > start && ::access(p.c_str(), X_OK) == 0) return p;
        start = end + 1;
    }
    return "";
}
}  // namespace

void Interface::startCaptureMonitor() {
    castClientsPush();  // glue/cast_pick_glue.cpp: who may capture at all
    captureGlobal_ = host.global(MYSHELL_PROTOCOLS_DIR "/myshell-capture-monitor-v1.xml", "zmyshell_capture_monitor_v1", 2);
    // The shell only: telemetry-service wherever it's installed
    // (MYSHELL_SHELL_EXE overrides).
    const char *exe = std::getenv("MYSHELL_SHELL_EXE");
    const std::string shell = exe && *exe ? exe : onPath("telemetry-service");
    if (!shell.empty()) host.globalAllow(captureGlobal_, 0, shell);
    else host.globalAllow(captureGlobal_, static_cast<uint32_t>(::getpid()));  // nobody else, until known
}

std::string Interface::appIdOfPid(uint32_t pid) const {
    for (auto &[id, w] : world.windows)
        if (w.pid == pid && w.mapped() && !w.appId.empty()) return w.appId;
    return "";
}

void Interface::onCaptureFrame(ms_handle client, uint32_t pid, uint32_t protocol, ms_handle target, bool cursor) {
    const int64_t now = static_cast<int64_t>(host.timeMs());
    castFrameSeen(pid);
    Capture &c = captures_[{pid, client}];
    if (protocol == MS_CAPTURE_PROTO_EXT_WINDOW) c.window = target;
    if (!c.firstMs) {
        c.firstMs = now;
        c.pid = pid;
        c.client = client;
        c.exe = exeOf(pid);
        c.appId = appIdOfPid(pid);
        if (blankExes_.count(c.exe)) host.captureBlank(pid, true);
    } else if (!c.session && now - c.firstMs <= kSessionAfterMs) {
        c.session = true;
        for (auto &[mon, cl] : monitors_) announceCapture(mon, c);
        privacyRebuild();
    }
    c.cursor = c.cursor || cursor;
    c.lastMs = now;
    if (!captureTimer_) captureTimer_ = host.timerStart(kTickMs, true);
}

// A session object for this capture on `monitor`, described, then done.
void Interface::announceCapture(ms_handle monitor, Capture &c) {
    const ms_handle s = host.create(monitors_[monitor], "zmyshell_capture_session_v1", objectVersion_[monitor]);
    if (!s) return;
    host.send(monitor, kEvSession, {arg::new_id(s)});
    host.send(s, kEvClient, {arg::i(static_cast<int32_t>(c.pid)), arg::s(c.exe), arg::s(c.appId)});
    host.send(s, kEvSource, {arg::u(kSourceOutput), arg::s("screen"), arg::u(0)});
    host.send(s, kEvProtocol, {arg::u(kProtoScreencopy)});
    if (c.cursor) host.send(s, kEvCursor, {});
    if (objectVersion_[monitor] >= 2) host.send(s, kEvBlanked, {arg::u(c.blanked || blankExes_.count(c.exe) ? 1u : 0u)});
    host.send(s, kEvDone, {});
    c.sessions[monitor] = s;
    sessionCapture_[s] = {c.pid, c.client};
}

// Screenshots out, quiet sessions stopped.
bool Interface::captureTick(ms_handle t) {
    if (t != captureTimer_ || !t) return false;
    const int64_t now = static_cast<int64_t>(host.timeMs());
    for (auto it = captures_.begin(); it != captures_.end();) {
        Capture &c = it->second;
        bool gone = false;
        if (!c.session && now - c.firstMs > kSessionAfterMs) {
            for (auto &[mon, cl] : monitors_)
                host.send(mon, kEvScreenshot, {arg::i(static_cast<int32_t>(c.pid)), arg::s(c.exe), arg::s(c.appId), arg::u(kSourceOutput),
                                               arg::s("screen"), arg::u(0), arg::u(kProtoScreencopy)});
            privacyScreenshot(c);  // the privacy monitor's log and Screenshot signal (ipc/shell_bus_glue.cpp)
            gone = true;
        } else if (c.session && now - c.lastMs > kStopAfterMs) {
            for (auto &[mon, s] : c.sessions) {
                host.send(s, kEvStopped, {});
                sessionCapture_.erase(s);
            }
            gone = true;
        }
        if (gone) {
            if (c.blanked) host.captureBlank(c.pid, false);
            castSessionEnded(c.pid);  // the portal's grants end with its captures
            const bool wasSession = c.session;
            it = captures_.erase(it);
            if (wasSession) privacyRebuild();
        } else {
            ++it;
        }
    }
    if (captures_.empty()) {
        host.timerCancel(captureTimer_);
        captureTimer_ = 0;
    }
    return true;
}

void Interface::captureMonitorBound(ms_handle monitor, ms_handle client) {
    monitors_[monitor] = client;
    // Captures already running are sessions to a new monitor too.
    for (auto &[key, c] : captures_)
        if (c.session) announceCapture(monitor, c);
}

void Interface::captureRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    const std::string &iface = objects_[obj];
    if (iface == "zmyshell_capture_monitor_v1" && opcode == kMonitorSetBlank) {
        const std::string exe(a.s(0));
        const bool on = a.u(1) != 0;
        if (on) blankExes_.insert(exe);
        else blankExes_.erase(exe);
        for (auto &[key, c] : captures_)
            if (c.exe == exe) host.captureBlank(c.pid, on || c.blanked);
    } else if (iface == "zmyshell_capture_session_v1" && opcode == kSessionSetBlank) {
        auto it = sessionCapture_.find(obj);
        if (it == sessionCapture_.end()) return;
        auto c = captures_.find(it->second);
        if (c == captures_.end()) return;
        c->second.blanked = a.u(0) != 0;
        host.captureBlank(c->second.pid, c->second.blanked || blankExes_.count(c->second.exe));
        host.send(obj, kEvBlanked, {arg::u(c->second.blanked ? 1u : 0u)});
        host.send(obj, kEvDone, {});
    }
}

void Interface::captureObjectGone(ms_handle obj) {
    if (monitors_.erase(obj)) {
        // Its sessions get stopped now (the protocol), then no more.
        for (auto &[key, c] : captures_) {
            auto s = c.sessions.find(obj);
            if (s == c.sessions.end()) continue;
            host.send(s->second, kEvStopped, {});
            sessionCapture_.erase(s->second);
            c.sessions.erase(s);
        }
        blankExes_.clear();
        return;
    }
    sessionCapture_.erase(obj);
}

}  // namespace stillwater::iface
