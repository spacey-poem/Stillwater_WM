// Screen capture by apps: who may, and what the person agreed to share.
//
// The core shows its capture globals (wlr-screencopy, ext-image-copy-capture) only to the
// executables on the capture list (host.captureClients, plugin.h):
//   - xdg-desktop-portal-wlr, grant-only: every app's screen sharing goes through it, and it
//     gets pictures only of what the person picked for it here; anything else comes out gray;
//   - the tools in capture.conf ($XDG_CONFIG_HOME/stillwater, an executable path a line: OBS,
//     grim), which capture anything. Nothing else captures at all; the shell's own screenshots
//     and recordings are the plugin's output_capture, not a client's.
//
// The picker: xdg-desktop-portal-wlr runs its chooser (chooser_type=dmenu,
// chooser_cmd=stillwater-cast-picker, data/xdpw.conf) for each ScreenCast request, its labels
// ("Monitor: <name> <description>", "Window: <title> (<identifier>)") on stdin. The chooser asks
// here (CAST_PICK); the card lists them. A pick is granted to the portal process that ran the
// chooser (found by walking up from the socket's own pid: a caller that isn't the portal's child
// gets nothing), and the label goes back. The card is the compositor's own, above every client's
// card; no client can answer it (virtual keyboards reach clients only; test input is headless-only).
//
// A grant ends when the portal's captures stop (capture_monitor.cpp: 2 s without a frame), a
// minute after it was given if it was never used, or with Stop sharing on the privacy card.
#include "plugins/sealed_settings.hpp"
#include "interface.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#include "util/config.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

// Both also remote_desktop_glue.cpp's.
std::string canonicalPath(const std::string &p) {
    std::error_code ec;
    const auto c = std::filesystem::canonical(p, ec);
    return ec ? std::string() : c.string();
}

// A program installed beside the core. (/proc/self/exe is the core or, in a process of its own, the
// interface's, in the same folder: after an update "/…/name (deleted)", which is no path.)
std::string besideCore(const std::string &name) {
    std::error_code ec;
    const std::string self = std::filesystem::read_symlink("/proc/self/exe", ec).string();
    const size_t slash = self.rfind('/');
    return ec || slash == std::string::npos ? std::string() : canonicalPath(self.substr(0, slash + 1) + name);
}

// The exe link; for another account's process (unreadable) its argv[0], as the core does
// (users::exe_of_pid): enough to find the portal, which still gets only what the person picks.
std::string exeOfPid(uint32_t pid, bool *verified = nullptr) {
    std::error_code ec;
    const auto p = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
    if (verified) *verified = !ec;
    if (!ec) return p.string();
    std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    std::string a;
    std::getline(f, a, '\0');
    // Settings and the web agent are nobody's to look into (they open sealed settings): root's service says who they are.
    if (a.ends_with("/stillwater-settings") || a.ends_with("/stillwater-web-agent"))
        if (std::string exe = sealed::exeOf(pid); !exe.empty()) {
            if (verified) *verified = true;
            return exe;
        }
    return !a.empty() && a[0] == '/' ? a : std::string();
}

namespace {
namespace json = stillwater::json;

constexpr const char *kCaptureFile = "capture.conf";
constexpr int kPickerPriority = 95;  // above any client's card (kPriorityClientMax 90), below polkit
constexpr uint32_t kPickTimeoutMs = 120000;
constexpr int64_t kUnusedGrantMs = 60000;

uint32_t parentOf(uint32_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
    std::string s;
    std::getline(f, s);
    const size_t close = s.rfind(')');
    if (close == std::string::npos) return 0;
    std::istringstream in(s.substr(close + 2));
    char state = 0;
    long ppid = 0;
    in >> state >> ppid;
    return ppid > 0 ? uint32_t(ppid) : 0;
}

// xdg-desktop-portal-wlr where the distributions put it (MYSHELL_CAST_PORTAL_EXE: another one,
// for test rigs).
std::string findPortalExe() {
    if (const char *e = std::getenv("MYSHELL_CAST_PORTAL_EXE"); e && *e) return canonicalPath(e);
    for (const char *p : {"/usr/libexec/xdg-desktop-portal-wlr", "/usr/lib/xdg-desktop-portal-wlr", "/usr/lib64/xdg-desktop-portal-wlr",
                          "/usr/local/libexec/xdg-desktop-portal-wlr", "/usr/lib/x86_64-linux-gnu/xdg-desktop-portal-wlr"})
        if (std::string c = canonicalPath(p); !c.empty()) return c;
    return "";
}

// The sealed setting "capture" (docs/storage.md): only the interface can add to it. False: it can't be opened now.
bool readCaptureConf(std::vector<std::string> &out) {
    std::string text, why;
    if (sealed::read("capture", configPath(kCaptureFile), text, why, 500) == sealed::Got::Shut) return false;
    std::istringstream in(text);
    out.clear();
    std::string line;
    while (std::getline(in, line)) {
        const size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos || line[a] == '#') continue;
        line = line.substr(a, line.find_last_not_of(" \t\r") - a + 1);
        if (line.empty() || line[0] != '/') continue;  // absolute paths only
        out.push_back(line);
    }
    return true;
}
}  // namespace

// Whether a socket client may have a window's picture (CAPTURE_WINDOW): the programs that may
// capture anything, as the core decides it for the capture globals (users::capture_mode).
bool Interface::captureListed(ms_handle conn) const {
    const auto c = clients_.find(conn);
    if (c == clients_.end() || !c->second.exeVerified || c->second.exe.empty()) return false;
    const std::string &exe = c->second.exe;
    auto same = [&](const std::string &p) { return !p.empty() && (p == exe || canonicalPath(p) == exe); };
    if (std::any_of(captureApps_.begin(), captureApps_.end(), same)) return true;
    const char *rig = std::getenv("MYSHELL_CORE_CAPTURE_ALLOW");  // test rigs, as in the core
    std::istringstream in(rig ? rig : "");
    for (std::string p; std::getline(in, p, ':');)
        if (same(p)) return true;
    return false;
}

// The list is read once a session (again from houseTick() while it can't be opened, and nobody is on it): after that the list changes only by the card (Allow) and by
// Settings' remove, so a program that writes itself into the file gets nothing now.
void Interface::castClientsPush() {
    if (!captureAppsKnown_) captureAppsKnown_ = readCaptureConf(captureApps_);
    castPortalExe_ = findPortalExe();
    std::string list;
    if (!castPortalExe_.empty()) list += "?" + castPortalExe_ + "\n";
    for (const std::string &exe : captureApps_) {
        list += exe + "\n";
        if (std::string c = canonicalPath(exe); !c.empty() && c != exe) list += c + "\n";
    }
    host.captureClients(list);
    if (!host.canCaptureClients()) host.debug("capture: this core lets every unsandboxed client capture (no capture_clients)");
}

void Interface::castPickRequest(ms_handle conn, const std::string &labelsJson) {
    auto refuse = [&](const char *why) {
        host.debug(std::string("capture: picker refused: ") + why);
        reply(conn, std::string("EVENT:CAST_REFUSED ") + why);
    };
    auto c = clients_.find(conn);
    if (c == clients_.end() || !c->second.peerPid) return refuse("unknown-caller");
    if (castPortalExe_.empty()) return refuse("no-portal");
    // The portal process this chooser runs for: the caller's nearest ancestor that is it.
    uint32_t portal = 0;
    for (uint32_t p = parentOf(c->second.peerPid), hops = 0; p > 1 && hops < 4; p = parentOf(p), ++hops)
        if (canonicalPath(exeOfPid(p)) == castPortalExe_) {
            portal = p;
            break;
        }
    if (!portal) return refuse("not-the-portal");
    if (!overlay_) return refuse("unavailable");
    castRetired_.clear();  // finished cards' contents: no callback of theirs runs now

    const json::Value v = json::parse(labelsJson);
    if (!v.isArray()) return refuse("bad-request");
    CastPick pick;
    pick.grantPid = portal;
    ui::NoticeSpec spec;
    spec.icon = "screen_share";
    spec.title = "Share your screen";
    std::string front;
    for (auto &[id, w] : world.windows)
        if (w.focused()) front = !w.title.empty() ? w.title : w.appId;
    spec.body = front.empty() ? "An app asked to see your screen. Pick the one thing it may see, or cancel."
                              : "An app asked to see your screen (" + front + " was in front). Pick the one thing it may see, or cancel.";
    for (const json::Value &l : v.a) {
        if (l.kind != json::Value::String || pick.targets.size() >= 200) continue;
        const std::string &label = l.s;
        CastTarget t;
        t.label = label;
        ui::NoticeItem item;
        item.id = std::to_string(pick.targets.size());
        if (label.rfind("Monitor: ", 0) == 0) {
            const std::string rest = label.substr(9);
            const std::string name = rest.substr(0, rest.find(' '));
            const OutputInfo *o = nullptr;
            for (const OutputInfo &oi : world.outputs)
                if (oi.name == name) o = &oi;
            if (!o) continue;
            t.kind = MS_CAPTURE_SRC_OUTPUT;
            t.id = o->id;
            t.target = o->name;
            item.text = world.outputs.size() > 1 ? "Screen " + name : "Whole screen";
            item.subtitle = std::string("Everything on it") + (o->primary && world.outputs.size() > 1 ? " · main screen" : "");
            item.icon = "desktop_windows";
        } else if (label.rfind("Window: ", 0) == 0) {
            const size_t open = label.rfind(" (");
            if (open == std::string::npos || label.back() != ')') continue;
            const std::string ident = label.substr(open + 2, label.size() - open - 3);
            uint64_t wid = 0;
            for (auto &[id, w] : world.windows)
                if (w.mapped() && w.identifier == ident) wid = id;
            if (!wid) continue;
            const Window &w = world.windows.at(wid);
            if (w.captureHidden()) continue;  // it would only come out gray
            t.kind = MS_CAPTURE_SRC_WINDOW;
            t.id = wid;
            t.target = ident;
            item.text = !w.title.empty() ? w.title : w.appId;
            item.subtitle = "Only this window" + (w.appId.empty() ? std::string() : " · " + w.appId);
            item.icon = "web_asset";
        } else {
            continue;
        }
        pick.targets.push_back(std::move(t));
        spec.items.push_back(std::move(item));
    }
    if (pick.targets.empty()) return refuse("nothing-to-share");
    if (remoteAutoPickCast(conn, portal, pick.targets)) return;
    spec.buttons = {{"cancel", "Cancel"}, {"share", "Share"}};
    pick.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this, conn](const std::string &a) { castPickAnswer(conn, a); });
    pick.timer = host.timerStart(kPickTimeoutMs, false);
    pick.content->setDeadline(host.timeMs() + kPickTimeoutMs);
    // A second request on the same connection replaces the first.
    if (auto old = castPicks_.find(conn); old != castPicks_.end()) castConnClosed(conn);
    auto &slot = castPicks_[conn];
    slot = std::move(pick);
    slot.card = overlay_->show(slot.content.get(), ui::Backdrop::Translucent, 0.6f, kPickerPriority, true);
}

// May run inside the card's own callback: what's needed is copied before the card goes.
void Interface::castPickAnswer(ms_handle conn, const std::string &action) {
    auto it = castPicks_.find(conn);
    if (it == castPicks_.end()) return;
    if (action == "hide") return;  // modal: not an answer
    // Share with nothing picked: nothing is chosen for the person; the card stays.
    if (action == "share" && (!it->second.content || it->second.content->picked().empty())) return;
    CastPick pick = std::move(it->second);
    castPicks_.erase(it);
    // This runs inside the card's own callback: its content must outlive the call.
    castRetired_.push_back(pick.content);
    if (pick.timer) host.timerCancel(pick.timer);
    const std::vector<std::string> picked = pick.content ? pick.content->picked() : std::vector<std::string>{};
    if (overlay_ && pick.card) overlay_->close(pick.card);
    const bool share = (action == "share" || action == "select") && !picked.empty();
    size_t index = share ? size_t(std::strtoul(picked.front().c_str(), nullptr, 10)) : pick.targets.size();
    if (index >= pick.targets.size()) {
        reply(conn, "EVENT:CAST_CANCELLED");
        return;
    }
    const CastTarget &t = pick.targets[index];
    CastGrant g;
    g.pid = pick.grantPid;
    g.kind = t.kind;
    g.id = t.id;
    g.sinceMs = int64_t(host.timeMs());
    g.target = t.target;
    if (t.kind == MS_CAPTURE_SRC_WINDOW) {
        auto w = world.windows.find(t.id);
        g.what = w == world.windows.end() ? "a window" : (!w->second.title.empty() ? w->second.title : w->second.appId);
    } else {
        for (const OutputInfo &o : world.outputs)
            if (o.id == t.id) g.what = world.outputs.size() > 1 ? "screen " + o.name : "the whole screen";
    }
    host.captureGrant(g.pid, g.kind, g.id, true);
    castGrants_.push_back(std::move(g));
    if (!castGrantTimer_) castGrantTimer_ = host.timerStart(1000, true);
    reply(conn, "EVENT:CAST_PICKED " + t.label);
    privacyRebuild();
}

void Interface::castConnClosed(ms_handle conn) {
    auto it = castPicks_.find(conn);
    if (it == castPicks_.end()) return;
    if (it->second.timer) host.timerCancel(it->second.timer);
    const uint64_t card = it->second.card;
    castRetired_.push_back(it->second.content);  // kept alive past any callback it is in
    castPicks_.erase(it);
    if (overlay_ && card) overlay_->close(card);
}

bool Interface::shareTimer(ms_handle t) {
    if (!t) return false;
    for (auto &[conn, pick] : castPicks_)
        if (pick.timer == t) {
            pick.timer = 0;
            castPickAnswer(conn, "timeout");
            return true;
        }
    if (t != castGrantTimer_) return false;
    const int64_t now = int64_t(host.timeMs());
    std::vector<uint32_t> stale;
    for (const CastGrant &g : castGrants_)
        if (!g.used && now - g.sinceMs > kUnusedGrantMs && !remoteAsking()) stale.push_back(g.pid);
    for (uint32_t pid : stale) castRevoke(pid);
    if (castGrants_.empty()) {
        host.timerCancel(castGrantTimer_);
        castGrantTimer_ = 0;
    }
    return true;
}

void Interface::castFrameSeen(uint32_t pid) {
    for (CastGrant &g : castGrants_)
        if (g.pid == pid) g.used = true;
}

void Interface::castSessionEnded(uint32_t pid) {
    const bool used = std::any_of(castGrants_.begin(), castGrants_.end(), [&](const CastGrant &g) { return g.pid == pid && g.used; });
    if (used) castRevoke(pid);
}

void Interface::castRevoke(uint32_t pid) {
    bool any = false;
    for (auto it = castGrants_.begin(); it != castGrants_.end();) {
        if (pid && it->pid != pid) {
            ++it;
            continue;
        }
        host.captureGrant(it->pid, it->kind, it->id, false);
        it = castGrants_.erase(it);
        any = true;
    }
    if (any) privacyRebuild();
}

// A window out of every screen capture, or back in, its dialogs with it. The core does the hiding
// (window_capture_hide) and keeps it: MS_WIN_CAPTURE_HIDDEN is the state, nothing is stashed here.
bool Interface::captureHideWindow(uint64_t id, bool on) {
    if (!host.canCaptureHide() || !world.windows.count(id)) return false;
    host.captureHide(id, on);
    for (const auto &[d, info] : dialogs_)
        if (info.owner == id && ridesOwner(d)) host.captureHide(d, on);
    return true;
}

std::string Interface::captureAccessMsg(std::string_view args) {
    if (const bool hide = args.rfind("hide ", 0) == 0; hide || args.rfind("show ", 0) == 0) {
        const std::string which(args.substr(5));
        uint64_t id = which == "focused" ? 0 : std::strtoull(which.c_str(), nullptr, 10);
        if (which == "focused")
            if (const Window *w = world.focused()) id = w->id;
        if (!host.canCaptureHide()) return "this core can't hide windows from captures (rebuild it)";
        return captureHideWindow(id, hide) ? "ok" : "no such window";
    }
    if (args == "reload") {  // capture.conf as edited by hand: a program could edit it too
        if (!host.testInput()) return "test runs only: add programs in Settings > Screen capture (a hand edit counts from the next sign-in)";
        readCaptureConf(captureApps_);
        castClientsPush();
        return "capture list reloaded";
    }
    std::ostringstream o;
    o << "portal: " << (castPortalExe_.empty() ? "(xdg-desktop-portal-wlr not found)" : castPortalExe_) << " (grant-only)\n";
    for (const std::string &exe : captureApps_) o << "allowed: " << exe << '\n';
    for (const CastGrant &g : castGrants_)
        o << "grant: pid " << g.pid << ' ' << (g.kind == MS_CAPTURE_SRC_WINDOW ? "window " : "output ") << g.id << " (" << g.what << ")"
          << (g.used ? " in use" : " unused") << '\n';
    for (const auto &[id, w] : world.windows)
        if (w.captureHidden()) o << "hidden: " << id << ' ' << w.appId << '\n';
    o << "pickers open: " << castPicks_.size();
    return o.str();
}

}  // namespace stillwater::iface

// ---- Settings > Screen capture ----
namespace stillwater::iface {

namespace {
void writeCaptureConf(const Host &host, const std::vector<std::string> &exes) {
    std::ostringstream out;
    out << "# Programs that may capture the screen at any time (Settings > Screen capture), one\n"
           "# executable path a line. Apps' screen sharing goes through the portal and the share\n"
           "# picker instead and needs no line here.\n";
    for (const std::string &e : exes) out << e << '\n';
    std::string why;
    if (!sealed::write("capture", configPath(kCaptureFile), out.str(), why, 1000)) host.warn("capture: until the session ends only: " + why);
}
}  // namespace

std::string Interface::captureStateJson() const {
    std::string j = "{\"portal\":" + json::quote(castPortalExe_) + ",\"apps\":[";
    const auto &apps = captureApps_;
    for (size_t i = 0; i < apps.size(); ++i) j += (i ? "," : "") + json::quote(apps[i]);
    j += "],\"shares\":[";
    for (size_t i = 0; i < castGrants_.size(); ++i)
        j += std::string(i ? "," : "") + "{\"what\":" + json::quote(castGrants_[i].what) + ",\"used\":" + (castGrants_[i].used ? "true" : "false") + "}";
    j += "],\"controlling\":[";
    bool first = true;
    for (const auto &[key, r] : remotes_) {
        if (!r.allowed) continue;
        j += (first ? "" : ",") + json::quote(r.name);
        first = false;
    }
    if (webAgentLive()) j += std::string(first ? "" : ",") + json::quote("AI agent");
    j += "],\"capturing\":[";
    first = true;
    for (const auto &[key, c] : captures_) {
        if (!c.session) continue;
        j += std::string(first ? "" : ",") + "{\"exe\":" + json::quote(c.exe) + ",\"app\":" + json::quote(c.appId) + "}";
        first = false;
    }
    return j + "]}";
}

void Interface::captureCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    castRetired_.clear();  // a socket line: no card callback runs now
    if (cmd == "GET_CAPTURE") return reply(conn, "EVENT:CAPTURE " + captureStateJson());
    if (cmd == "STOP_SHARING") {
        castRevoke(0);
        remoteEndAll();
        webAgentEnd("stopped", false);
        return reply(conn, "EVENT:CAPTURE " + captureStateJson());
    }
    std::string verb, path;
    args >> verb;
    std::getline(args >> std::ws, path);
    while (!path.empty() && (path.back() == ' ' || path.back() == '\r')) path.pop_back();
    if (path.empty() || path[0] != '/' || path.find('\n') != std::string::npos) return reply(conn, "CAPTURE_ERROR bad-path");
    if (!captureAppsKnown_) castClientsPush();
    if (!captureAppsKnown_) return reply(conn, "CAPTURE_ERROR locked");  // or what is in it would be lost
    auto &apps = captureApps_;
    if (verb == "remove") {
        apps.erase(std::remove(apps.begin(), apps.end(), path), apps.end());
        writeCaptureConf(host, apps);
        castClientsPush();
        return reply(conn, "EVENT:CAPTURE " + captureStateJson());
    }
    if (verb != "add") return reply(conn, "CAPTURE_ERROR bad-verb");
    if (std::find(apps.begin(), apps.end(), path) != apps.end()) return reply(conn, "EVENT:CAPTURE " + captureStateJson());
    if (access(path.c_str(), X_OK) != 0) return reply(conn, "CAPTURE_ERROR not-a-program");
    if (!overlay_) return reply(conn, "CAPTURE_ERROR unavailable");
    // The person says yes on the compositor's own card: no process adds itself.
    if (captureConfirm_.card) captureConfirmAnswer("close");
    ui::NoticeSpec spec;
    spec.icon = "screen_record";
    spec.title = "Let a program capture your screen?";
    spec.body = path + " will be able to take pictures and recordings of the whole screen whenever it runs, without asking you each time. "
                       "The privacy indicator in the bar shows when it does.";
    spec.buttons = {{"cancel", "Cancel"}, {"allow", "Allow"}};
    spec.destructive = true;
    castRetired_.push_back(captureConfirm_.content);
    captureConfirm_ = CaptureConfirm{conn, path, nullptr, 0};
    captureConfirm_.content = std::make_shared<ui::NoticeContent>(std::move(spec), [this](const std::string &a) { captureConfirmAnswer(a); });
    captureConfirm_.card = overlay_->show(captureConfirm_.content.get(), ui::Backdrop::Translucent, 0.6f, kPickerPriority, true);
}

// May run inside the card's own callback: its content is retired, not freed.
void Interface::captureConfirmAnswer(const std::string &action) {
    if (!captureConfirm_.card || action == "hide") return;
    CaptureConfirm c = std::move(captureConfirm_);
    captureConfirm_ = CaptureConfirm{};
    castRetired_.push_back(c.content);
    if (overlay_) overlay_->close(c.card);
    if (action == "allow") {
        auto &apps = captureApps_;
        if (std::find(apps.begin(), apps.end(), c.path) == apps.end()) apps.push_back(c.path);
        writeCaptureConf(host, apps);
        castClientsPush();
    }
    if (clients_.count(c.conn)) reply(c.conn, "EVENT:CAPTURE " + captureStateJson());
}

}  // namespace stillwater::iface
