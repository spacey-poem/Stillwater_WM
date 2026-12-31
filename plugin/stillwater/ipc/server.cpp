// myshell-wm.sock: the line protocol between the shell (and its components)
// and the compositor, as compositor/src/ipc/ipc_server.cpp speaks it. The
// shell's side is core/compositorsocket.cpp + core/thumbnail_client.cpp.
//
// Commands not handled yet are logged (`RUST_LOG=plugin=debug`), so the
// porting backlog shows itself.

#include "interface.hpp"
#include "styles/bar_style_registry.hpp"
#include "pin.hpp"
#include "services/launcher.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {

std::string exeOfPid(uint32_t pid, bool *verified = nullptr);  // glue/cast_pick_glue.cpp

// The core's own GPU time, for settingsd's energy log: no other program of the account can read our
// /proc/<pid>/fdinfo (main.rs, PR_SET_DUMPABLE). "EVENT:CORE_GPU <pid> <ms, monotonic> <busy ns>".
// In a process of its own, with ours: the two draw the interface together.
static std::string coreGpuLine(const Host &host) {
    static std::vector<std::string> fds;  // ours on /dev/dri, looked for again once in a while
    static int calls = 0;
    std::error_code ec;
    if (calls++ % 12 == 0) {
        fds.clear();
        for (std::filesystem::directory_iterator it("/proc/self/fd", ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code le;
            if (std::filesystem::read_symlink(it->path(), le).native().rfind("/dev/dri/", 0) == 0) fds.push_back(it->path().filename());
        }
    }
    std::map<uint64_t, uint64_t> clients;  // descriptors of one client all say its whole time
    for (const std::string &fd : fds) {
        std::ifstream f("/proc/self/fdinfo/" + fd);
        std::string line;
        uint64_t id = 0, ns = 0;
        bool have = false;
        while (std::getline(f, line)) {
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            const uint64_t v = std::strtoull(line.c_str() + colon + 1, nullptr, 10);
            if (line.rfind("drm-client-id:", 0) == 0) id = v, have = true;
            else if (line.rfind("drm-engine-", 0) == 0 && line.rfind("drm-engine-capacity", 0) != 0) ns += v;
        }
        if (have) clients[id] = ns;
    }
    uint64_t total = host.apart() ? host.gpuTime() : 0;
    for (const auto &[id, ns] : clients) total += ns;
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return "EVENT:CORE_GPU " + std::to_string(host.corePid()) + " " + std::to_string(t.tv_sec * 1000 + t.tv_nsec / 1000000) + " " + std::to_string(total);
}

void Interface::onSocketOpen(ms_handle listener, ms_handle conn, uint32_t pid, std::string_view tag) {
    if (tabsSocket_ && listener == tabsSocket_) {
        browserTabsConns_.insert(conn);
        if (browserTabs_) browserTabs_->onConnected(conn);
        return;
    }
    bool ours = listener == wmSocket_;
    for (auto &[uid, l] : userSockets_) ours = ours || l == listener;  // another account's shell
    if (!ours) return;
    Client c;
    c.pid = pid;
    c.peerPid = tag.empty() ? pid : 0;
    c.uid = host.pidUid(pid);
    // After a reload the tag carries the HELLO, the media key claim and
    // the capabilities ("<role, - before HELLO> <pid> [uid:N] [media] [input] [exe|argv <path>]").
    // (The account too: who connected may be gone by now, as the lock's parent is, and then nobody can say whose it was.)
    if (!tag.empty()) {
        std::istringstream t{std::string(tag)};
        std::string word;
        t >> c.role >> c.pid;
        if (c.role == "-") c.role.clear();
        while (t >> word) {
            if (word == "exe" || word == "argv") {  // the last: a path, spaces and all
                c.exeVerified = word == "exe";
                std::getline(t >> std::ws, c.exe);
                break;
            }
            if (word.rfind("uid:", 0) == 0) c.uid = uint32_t(std::strtoul(word.c_str() + 4, nullptr, 10));
            else if (word == "media") mediaKeyOwner_ = conn;
            else if (word == "input") c.compositorInput = true;
        }
    }
    if (tag.empty()) c.openedMs = static_cast<int64_t>(host.timeMs());
    if (tag.empty()) c.exe = exeOfPid(pid, &c.exeVerified);
    clients_[conn] = c;
    if (tag.empty()) tagClient(conn);
    if (c.role == "agent") agentHello(conn, true);  // replayed after a reload
    if (c.role == "lock") awaySync();
    if (c.role == "spatial") spatial_.hello(conn, c.exe, c.exeVerified);
    speech_.hello(conn, c.role, c.exe, c.exeVerified);
    // What it was allowed went with the old version: its sessions end, and ask again.
    if (c.role == "remote" && !tag.empty()) reply(conn, "EVENT:REMOTE_ENDED 0");
    if (c.role == "web-agent" && !tag.empty()) reply(conn, "EVENT:WEB_AGENT_ENDED reload");
}

void Interface::tagClient(ms_handle conn) {
    const Client &c = clients_[conn];
    host.setSocketTag(conn, (c.role.empty() ? std::string("-") : c.role) + " " + std::to_string(c.pid) + " uid:" + std::to_string(c.uid) + (conn == mediaKeyOwner_ ? " media" : "") +
                                (c.compositorInput ? " input" : "") + (c.exe.empty() ? std::string() : (c.exeVerified ? " exe " : " argv ") + c.exe));
}

void Interface::onSocketClosed(ms_handle conn) {
    if (conn == greeterLockConn_) greeterLockConn_ = 0;
    if (sw_.fromLock && sw_.lockConn == conn) {
        if (sw_.holdTimer) host.timerCancel(sw_.holdTimer);
        sw_ = PendingSwitch{};
    }
    if (browserTabsConns_.erase(conn)) {
        if (browserTabs_) browserTabs_->onDisconnected(conn);
        return;
    }
    spatial_.closed(conn);
    speech_.closed(conn);
    agentGone(conn);  // an account's agent: its mirror goes with it
    internalMenuClientGone(conn);
    const bool tookInput = clients_.count(conn) && (clients_[conn].compositorInput || clients_[conn].role == "shell");
    const bool lockLeft = clients_.count(conn) && clients_[conn].role == "lock";
    clients_.erase(conn);
    if (lockLeft) awaySync();
    overlayClientGone(conn);  // its overlays close with it
    castConnClosed(conn);     // a share picker it asked for goes too
    remoteEndAll(conn);       // and the remote desktop sessions it ran
    if (webAgent_ && webAgentConn() == conn) webAgentEnd("", true);
    if (tookInput) skiaBarSync();  // the bar takes the pointer back (no shell: it is the bar)
    if (lumWatchers_.erase(conn)) updateLuminanceWatch();
    if (conn == mediaKeyOwner_) mediaKeyOwner_ = 0;
    if (conn == keyCapture_) keyCapture_ = 0;  // the setter closed: keys are the session's again
    if (conn == mediaFocusConn_ && settings_.mediaFocus) {  // the shell went: not left dark
        settings_.mediaFocus = 0;
        mediaFocusConn_ = 0;
        kbdIdleChanged(true);
    }
    if (screensaverInhibit_.erase(conn)) updateIdleInhibit();  // myshell-settingsd went
}

void Interface::reply(ms_handle conn, const std::string &line) { host.sendLine(conn, line); }

// Events reach only the account on screen (roles/user_switch.cpp).
void Interface::broadcast(const std::string &line) {
    const uint32_t owner = ownerUid();
    std::vector<ms_handle> targets;
    targets.reserve(clients_.size());
    for (const auto &[conn, c] : clients_) {
        if (c.uid == owner) targets.push_back(conn);
    }
    for (ms_handle conn : targets) {
        if (clients_.count(conn)) host.sendLine(conn, line);
    }
}

void Interface::onClipboardOwner(std::string_view appId) {
    // app_id is client-supplied: keep it to one line (compositor/src/ipc/ipc_server.cpp).
    std::string clean(appId);
    for (char &c : clean)
        if (c == '\n' || c == '\r') c = ' ';
    broadcast("EVENT:CLIPBOARD_OWNER " + clean);
    clipboard_.selectionChanged(clean);  // into the clipboard history (parts/clipboard_part.cpp)
    skiaWidgetsClipboardOwner();
}

void Interface::onSocketLine(ms_handle conn, std::string_view line) {
    if (browserTabsConns_.count(conn)) {
        if (browserTabs_) browserTabs_->onLine(conn, line);
        return;
    }
    std::istringstream args{std::string(line)};
    std::string cmd;
    if (!(args >> cmd)) return;
    // An account not on screen heard nothing; its shell asks again on
    // EVENT:RESYNC. Locking is anyone's call; the switch lock says it's ready.
    // An account's agent keeps its mirror whether or not it is on screen (roles/account_agent.cpp).
    if (agentCommand(conn, cmd, args)) return;
    if (internalMenuCommand(conn, cmd, args)) return;
    if (spatial_.said(conn, cmd, args)) return;
    if (speech_.said(conn, cmd, args)) return;
    if (remoteCommand(conn, cmd, args)) return;  // glue/remote_desktop_glue.cpp (it checks onScreen itself)
    if (webAgentCommand(conn, cmd, args)) return;  // glue/web_agent_glue.cpp (likewise)
    // The lock belongs to the compositor's account, whoever is on screen behind it.
    const bool lockControl = lockClient(conn) &&
                             (cmd == "POWER" || cmd == "SCREEN_OFF" || cmd == "SCREEN_ON" || cmd == "GET_LOCK_MEDIA" || cmd == "LOCK_MEDIA" || cmd == "LOCK_APPS" ||
                              cmd == "LOCK_SAYS" || cmd == "LOCK_READER");
    if (!onScreen(conn) && cmd != "HELLO" && cmd != "PONG" && cmd != "LOCK" && cmd != "LIST_USERS" && cmd != "SWITCH_READY" && !lockControl) return;
    handleCommand(conn, cmd, args);
    if (cmd.rfind("GET_", 0) != 0 && cmd != "PONG") houseSoon(1000);  // a setting the looks go by, perhaps
}

// Three layouts on the core: the islands ("sidebar"), the compact top bar
// ("topbar"), and the bottom bar ("bottombar"). The wlroots-era "mac" layout
// becomes the islands, and the top bar's regular and ultra densities become
// compact.
void Interface::normalizeShellLayout(const std::string &word) {
    settings_.shellLayout = word == "topbar" ? "topbar" : word == "bottombar" ? "bottombar" : "sidebar";
    settings_.shellCompact = settings_.shellLayout == "topbar" ? 1 : 0;
}

// The sidebar's style and its bar's edge (an older shell ignores the line).
void Interface::sendSideStyle(ms_handle conn) {
    const std::string line = "EVENT:SIDEBAR_STYLE " + settings_.sideStyle + " " + settings_.barEdge;
    if (conn) reply(conn, line);
    else broadcast(line);
}

void Interface::sendShellLayout(ms_handle conn) {
    reply(conn, "EVENT:SHELL_LAYOUT " + settings_.shellLayout);
    reply(conn, "EVENT:SHELL_COMPACT " + std::to_string(settings_.shellCompact));
    sendSideStyle(conn);
    // The compositor draws the compact bar itself (ui/topbar_glue.cpp): the
    // shell's TopBar draws no row, keeping its input and popouts. An older
    // telemetry-service ignores the line.
    reply(conn, std::string("EVENT:SHELL_FLAG skia_bar ") + (skiaBar_ && uiService_ && shellTakesBarInput() ? "1" : "0"));
    reply(conn, "EVENT:SHELL_FLAG skia_scratchpad 0");  // the scratchpad is a plugin app now (dev.stillwater.scratchpad)
    reply(conn, std::string("EVENT:SHELL_FLAG skia_widgets ") + (skiaWidgets_ || widgetsFlag_ ? "1" : "0"));
    reply(conn, std::string("EVENT:SHELL_FLAG skia_screenshot ") + (shotFlag_ ? "1" : "0"));
    reply(conn, std::string("EVENT:SHELL_FLAG skia_hung ") + (overlay_ ? "1" : "0"));
    reply(conn, std::string("EVENT:SHELL_FLAG skia_session ") + (overlay_ ? "1" : "0"));
    reply(conn, std::string("EVENT:SHELL_FLAG skia_builtin_osd ") + (builtinOsdFlag_ ? "1" : "0"));
    reply(conn, std::string("EVENT:SHELL_FLAG skia_palette ") + (paletteFlag_ ? "1" : "0"));
    // The colour palette is ui/theme_sync.cpp's: the shell leaves app_theme.json, the decoration
    // and splash palettes and ime_popup.conf alone.
    reply(conn, "EVENT:SHELL_FLAG skia_theme 1");
    // The camera / microphone / screen pill is the bar's (ui/topbar_glue.cpp statusIcons).
    reply(conn, std::string("EVENT:SHELL_FLAG skia_privacy ") + (privacyFlag_ ? "1" : "0"));
}

// The shell reserves no exclusive zone: its chrome's room is kept here (the
// original's computeTiledUsableArea). The dock (the side layouts) keeps
// tiles off its edge; the top bar off the top: its strip, flush with the
// screen edge (the compact 34 px, or an installable top style's own
// thickness; topStripPx). The tile area's own margin (5 px, roles/tiling.cpp)
// comes off each.
void Interface::applyReservedArea() {
    const bool side = !topBarLayout();
    const int top = topStripPx() + styleStripPx();
    // The sidebar's bar keeps its own edge: the right (as the islands), the left, or the bottom bar.
    const int edge = sideBarEdge(), dock = side && !barFloats() ? effectiveDockWidth() : 0;
    host.reserveArea(top, edge == 0 ? dock : 0, edge == 2 ? dock : 0, edge == 1 ? dock : 0);
    // The top bar's strip is a row (the original's setHorizontal): the
    // overview, swipes and camera run across.
    host.workspaceAxis(horizontal());
}

void Interface::handleCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    auto id = [&]() {
        uint64_t v = 0;
        args >> v;
        return v;
    };

    // ---- session ----
    if (cmd == "SPAWN") {
        std::string command;
        std::getline(args >> std::ws, command);
        if (!command.empty()) spawnAs(clients_[conn].uid, command);  // as the asking account
    } else if (cmd == "HELLO") {
        // HELLO <role> <pid>: kept on the connection, so it's known again after a reload.
        std::string role;
        uint32_t pid = 0;
        args >> role >> pid;
        auto &c = clients_[conn];
        c.role = role;
        if (pid) c.pid = pid;
        c.lastPongMs = static_cast<int64_t>(host.timeMs());
        tagClient(conn);
        componentHello(conn);
        if (role == "shell") skiaBarSync();  // the bar leaves the pointer to it until SHELL_CAPS says otherwise
        if (role == "agent") agentHello(conn, false);
        if (role == "spatial") spatial_.hello(conn, c.exe, c.exeVerified);
        speech_.hello(conn, role, c.exe, c.exeVerified);
        if (role == "lock") {
            if (!deskShown_) reply(conn, "EVENT:ON_SCREEN 0");
            if (speech_.reader()) reply(conn, "EVENT:READER on");
            awaySync();
        }
        // The lock this plugin started (its exec'd pid connected): its account tiles may switch.
        if (role == "lock" && lockProcess_ && c.peerPid && c.peerPid == host.processPid(lockProcess_)) greeterLockConn_ = conn;
    } else if (cmd == "SHELL_CAPS") {
        // SHELL_CAPS <word>...: what this shell understands (compositor_input:
        // the Skia bar's EVENT:SHELL_OPEN, so the bar may take the pointer).
        std::string word;
        while (args >> word)
            if (word == "compositor_input") clients_[conn].compositorInput = true;
        tagClient(conn);
        skiaBarSync();
    } else if (cmd == "SHELL_SCRATCH") {
        // The old shell's scratchpad pages and asks: the scratchpad is a plugin app now
        // (dev.stillwater.scratchpad, its own storage): a toggle opens it, the rest is not served.
        std::string verb;
        args >> verb;
        if (verb == "toggle") extShortcutRun(svc::launcher::currentAction("scratchpad"), "");
    } else if (cmd == "SHELL_WIDGETS") {
        // SHELL_WIDGETS toggle|open ...: the multiwidget popout tool (ui/topbar_glue.cpp).
        std::string rest;
        std::getline(args >> std::ws, rest);
        skiaWidgetsCommand(rest);
    } else if (cmd == "SHELL_PALETTE") {
        // SHELL_PALETTE meta|provider|drop|reset|recent|toggle|open|close ...: the shell's palette
        // providers, mirrored and searched here (ipc/palette.cpp, services/palette_model.cpp).
        std::string rest;
        std::getline(args >> std::ws, rest);
        paletteCommand(rest);
    } else if (cmd == "SHELL_NOTIFY") {
        // SHELL_NOTIFY toggle [key] | dnd|banners|urgent <0|1> | timeout|max <n> | markall | clearall
        // (ui/notify_glue.cpp).
        std::string rest;
        std::getline(args >> std::ws, rest);
        notifyCommand(rest);
    } else if (cmd == "SHELL_SHOT") {
        // SHELL_SHOT window|screen|menu|recording ...: the shell's screenshot actions (ui/screenshot_glue.cpp).
        std::string rest;
        std::getline(args >> std::ws, rest);
        shotCommand(rest);
    } else if (cmd == "SHELL_TIMERS") {
        // SHELL_TIMERS timers|catalog <payload>: the shell's settings timers for the clock popout
        // (records ';', fields ',', options '|', every text percent-encoded; ui/topbar_glue.cpp).
        std::string which, payload;
        args >> which;
        std::getline(args >> std::ws, payload);
        (which == "timers" ? timersRaw_ : catalogRaw_) = payload;
        skiaBarSync();
    } else if (cmd == "SHELL_OSD") {
        // SHELL_OSD show|set|place|align|preview ...: the volume and brightness OSD (ui/topbar_glue.cpp);
        // the shell steps the values by its curves, the plugin draws them.
        std::string rest;
        std::getline(args >> std::ws, rest);
        builtinOsdCommand(rest);
    } else if (cmd == "GET_OSD") {
        // The Settings app's OSD page: placement as the shell last sent it, and the screen width it fits in.
        reply(conn, "EVENT:OSD " + std::to_string(osdKeySize_) + " " + std::to_string(osdLeft_) + " " +
                        std::to_string(world.output.rect.w));
    } else if (cmd == "PONG") {
        clients_[conn].lastPongMs = static_cast<int64_t>(host.timeMs());
        // Heartbeat answers (the supervisor's, once it is ported).
    } else if (cmd == "GET_CAPS") {
        reply(conn, "EVENT:CAPS_LOCK 0");
    } else if (cmd == "SCREENSAVER_INHIBIT") {
        // SCREENSAVER_INHIBIT 0|1: myshell-settingsd's org.freedesktop.ScreenSaver
        // holds cookies (the socket's twin of settings-v1's set_screensaver_inhibited,
        // kept in the same map under the connection; its closing lets go).
        int on = 0;
        args >> on;
        if (on) screensaverInhibit_[conn] = clients_[conn].uid;
        else screensaverInhibit_.erase(conn);
        updateIdleInhibit();
    } else if (cmd == "GET_COMPONENTS") {
        sendComponents(conn);
    } else if (cmd == "RESTART_COMPONENT") {
        std::string name;
        if (args >> name) restartComponent(name);
    } else if (cmd == "RESTART_SHELL") {
        restartAllComponents();
    } else if (cmd == "LIST_USERS") {
        reply(conn, "EVENT:USERS " + usersJson());

    // ---- windows ----
    } else if (cmd == "GET_WINDOWS" || cmd == "LIST_WINDOWS" || cmd == "LIST" || cmd == "LIST_WORKSPACES") {
        reply(conn, windowsJson());
    } else if (cmd == "FOCUS_WINDOW" || cmd == "REVEAL_WINDOW") {
        host.activate(id());
    } else if (cmd == "RESTORE_WINDOW") {
        host.activate(id());
    } else if (cmd == "CLOSE_WINDOW") {
        closeWindow(id());
    } else if (cmd == "FORCE_QUIT_WINDOW") {
        // Only for a window that stopped responding (the shell's prompt and
        // dock menu offer it): policy/heartbeat.cpp.
        forceQuitWindow(id());
    } else if (cmd == "MINIMIZE_WINDOW") {
        host.setMinimized(id(), true);
    } else if (cmd == "MAXIMIZE_WINDOW") {
        host.setMaximized(id(), true);
    } else if (cmd == "UNMAXIMIZE_WINDOW") {
        host.setMaximized(id(), false);
    } else if (cmd == "TOGGLE_MAXIMIZE_WINDOW") {
        uint64_t w = id();
        auto it = world.windows.find(w);
        host.setMaximized(w, it == world.windows.end() || !it->second.maximized());

    // ---- workspaces ----
    } else if (cmd == "ACTIVATE_WORKSPACE" || cmd == "SWITCH_WORKSPACE" || cmd == "JUMP_WORKSPACE") {
        uint32_t ws = 0;
        if (args >> ws) host.activateWorkspace(ws);
    } else if (cmd == "MOVE_WINDOW_TO_WORKSPACE" || cmd == "MOVE_WINDOW_TO_WORKSPACE_INSTANT") {
        uint64_t w = id();
        uint32_t ws = 0;
        // Never workspace 0, the home workspace (the original's
        // moveWindowToWorkspace).
        if (args >> ws && ws >= 1 && !agentBars(w, ws)) host.moveToWorkspace(w, ws);
    } else if (cmd == "SHOW_FIXED_WORKSPACE") {
        // SHOW_FIXED_WORKSPACE <1-10>: Super+N (roles/fixed_workspaces.cpp).
        uint32_t n = 0;
        if (args >> n) showFixed(n);
    } else if (cmd == "MOVE_WINDOW_TO_FIXED_WORKSPACE") {
        // MOVE_WINDOW_TO_FIXED_WORKSPACE <id> <1-10>: Super+Shift+N for that window.
        uint64_t w = id();
        uint32_t n = 0;
        if (args >> n) moveToFixed(w, n);
    } else if (cmd == "GET_MAX_WINDOWS_PER_WORKSPACE") {
        reply(conn, "EVENT:MAX_WINDOWS_PER_WORKSPACE " + std::to_string(mainLimit()));
        reply(conn, "EVENT:SPAWN_LIMIT " + std::to_string(mainLimit()));  // the same now: one limit (older clients wait for it)
    } else if (cmd == "SET_MAX_WINDOWS_PER_WORKSPACE") {
        // The old shell's control: now the main monitor's own limit (roles/capacity.cpp), kept by the core by connector.
        int v = 0;
        if (args >> v) {
            if (const OutputInfo *m = mainOutputInfo()) {
                std::ostringstream j;
                j << R"({"type":"set_monitor_max_windows","name":)" << stillwater::json::quote(m->name) << R"(,"max_windows":)" << std::clamp(v, 0, 16) << "}";
                host.request(j.str());
            }
            broadcast("EVENT:MAX_WINDOWS_PER_WORKSPACE " + std::to_string(mainLimit()));
        }
    } else if (cmd == "GET_WORKSPACE_ASSIGNMENTS") {
        reply(conn, "EVENT:WORKSPACE_ASSIGNMENTS " + stillwater::util::encodeWorkspaceAssignmentsJson(workspaceAssignments_));
    } else if (cmd == "SET_WORKSPACE_ASSIGNMENTS") {
        std::string rest;
        std::getline(args >> std::ws, rest);
        bool ok = false;
        auto parsed = stillwater::util::parseWorkspaceAssignmentsJson(rest, &ok);
        if (ok) {
            workspaceAssignments_ = std::move(parsed);
            saveWorkspaceAssignments();
            broadcast("EVENT:WORKSPACE_ASSIGNMENTS " +
                      stillwater::util::encodeWorkspaceAssignmentsJson(workspaceAssignments_));
        }
    } else if (cmd == "GET_WORKSPACE_RESERVED") {
        reply(conn, "EVENT:WORKSPACE_RESERVED " + stillwater::util::encodeReservedWorkspacesJson(workspaceReserved_));
    } else if (cmd == "SET_WORKSPACE_RESERVED") {
        std::string rest;
        std::getline(args >> std::ws, rest);
        bool ok = false;
        const uint32_t mask = stillwater::util::parseReservedWorkspacesJson(rest, &ok);
        if (ok) {
            workspaceReserved_ = mask;
            saveWorkspaceReserved();
            broadcast("EVENT:WORKSPACE_RESERVED " + stillwater::util::encodeReservedWorkspacesJson(workspaceReserved_));
        }
    } else if (cmd == "GET_WORKSPACE_MONITORS") {
        reply(conn, "EVENT:WORKSPACE_MONITORS " + stillwater::util::encodeMonitorWorkspacesJson(monitorWorkspaces_));
    } else if (cmd == "SET_WORKSPACE_MONITOR") {
        // SET_WORKSPACE_MONITOR <connector> <1-10, 0 none>: that number lives on that monitor
        // (roles/output_workspaces.cpp); everyone hears EVENT:WORKSPACE_MONITORS.
        std::string name;
        uint32_t n = 0;
        if (!(args >> name >> n) || !setMonitorNumber(name, n))
            reply(conn, "EVENT:MONITOR_ERROR a connector and a number, 1 to 10 or 0");

    // ---- overview ----
    } else if (cmd == "TOGGLE_OVERVIEW") {
        toggleOverview();
    } else if (cmd == "SET_OVERVIEW") {
        int on = 0;
        if (args >> on) on ? openOverview() : closeOverview();

    // ---- display and layout ----
    } else if (cmd == "GET_SCALE") {
        std::ostringstream s;
        s << "EVENT:DISPLAY_SCALE " << world.output.scale;
        reply(conn, s.str());
    } else if (cmd == "GET_MONITORS") {
        const auto evs = host.request(R"({"type":"get_monitors"})");
        reply(conn, "EVENT:MONITORS " + (evs.empty() ? std::string(R"({"type":"monitors","monitors":[]})") : evs[0]));
    } else if (cmd == "GET_TILE_AREAS") {
        // Where each monitor tiles, in its own logical px: <connector> <x> <y> <w> <h>, one after another.
        std::string s = "EVENT:TILE_AREAS";
        for (auto &o : world.outputs) {
            const ms_rect a = o.primary ? tileArea() : outTileArea(o);
            if (a.w > 0) s += ' ' + o.name + ' ' + std::to_string(a.x) + ' ' + std::to_string(a.y) + ' ' + std::to_string(a.w) + ' ' + std::to_string(a.h);
        }
        reply(conn, s);
    } else if (cmd == "SET_MONITOR_MODE" || cmd == "SET_MONITOR_TRANSFORM" || cmd == "SET_MONITOR_SCALE" || cmd == "SET_MONITOR_COLOR" ||
               cmd == "SET_MONITOR_POSITION" || cmd == "SET_MONITOR_PRIMARY" || cmd == "SET_MONITOR_MAX_WINDOWS" ||
               cmd == "SET_MONITOR_VRR" || cmd == "SET_MONITOR_TEARING" || cmd == "CREATE_VIRTUAL_OUTPUT" ||
               cmd == "REMOVE_VIRTUAL_OUTPUT") {
        std::ostringstream j;
        bool ok = false;
        if (cmd == "CREATE_VIRTUAL_OUTPUT") {
            // CREATE_VIRTUAL_OUTPUT <width> <height> [refresh_mhz] [scale] [name]
            int w = 0, h = 0, refresh = 0;
            double scale = 0.0;
            std::string name;
            if (args >> w >> h) {
                if (args >> refresh) {
                    if (args >> scale) args >> name;
                }
                j << R"({"type":"create_virtual_output","width":)" << w << R"(,"height":)" << h << R"(,"refresh_mhz":)" << refresh;
                if (scale > 0.0) j << R"(,"scale":)" << scale;
                if (!name.empty()) j << R"(,"name":)" << stillwater::json::quote(name);
                j << "}";
                ok = true;
            }
        } else if (cmd == "REMOVE_VIRTUAL_OUTPUT") {
            std::string name;
            if (args >> name) {
                j << R"({"type":"remove_virtual_output","name":)" << stillwater::json::quote(name) << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_MODE") {
            std::string name;
            int w = 0, h = 0, refresh = 0;
            if (args >> name >> w >> h) {
                args >> refresh;
                j << R"({"type":"set_monitor_mode","name":)" << stillwater::json::quote(name) << R"(,"width":)" << w
                  << R"(,"height":)" << h << R"(,"refresh_mhz":)" << refresh << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_TRANSFORM") {
            std::string name, transform;
            if (args >> name >> transform) {
                j << R"({"type":"set_monitor_transform","name":)" << stillwater::json::quote(name)
                  << R"(,"transform":)" << stillwater::json::quote(transform) << "}";
                ok = true;
                rotationSaid(name);
            }
        } else if (cmd == "SET_MONITOR_SCALE") {
            std::string name;
            double scale = 1.0;
            if (args >> name >> scale) {
                j << R"({"type":"set_monitor_scale","name":)" << stillwater::json::quote(name)
                  << R"(,"scale":)" << scale << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_POSITION") {
            // Its top-left in the arrangement, relative to the main monitor's (logical px).
            std::string name;
            int x = 0, y = 0;
            if (args >> name >> x >> y) {
                j << R"({"type":"set_monitor_position","name":)" << stillwater::json::quote(name) << R"(,"x":)" << x << R"(,"y":)" << y << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_PRIMARY") {
            std::string name;
            if (args >> name) {
                j << R"({"type":"set_monitor_primary","name":)" << stillwater::json::quote(name) << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_MAX_WINDOWS") {
            // A monitor's tile limit (0: as many as fit); roles/capacity.cpp.
            std::string name;
            int n = 0;
            if (args >> name >> n) {
                j << R"({"type":"set_monitor_max_windows","name":)" << stillwater::json::quote(name) << R"(,"max_windows":)" << std::clamp(n, 0, 16)
                  << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_VRR" || cmd == "SET_MONITOR_TEARING") {
            // Variable refresh: off | games | always; tearing: never | asked | games (the core's vrr.rs, tear.rs).
            std::string name, mode;
            if (args >> name >> mode) {
                j << (cmd == "SET_MONITOR_VRR" ? R"({"type":"set_monitor_vrr","name":)" : R"({"type":"set_monitor_tearing","name":)") << stillwater::json::quote(name) << R"(,"mode":)" << stillwater::json::quote(mode) << "}";
                ok = true;
            }
        } else if (cmd == "SET_MONITOR_COLOR") {
            std::string name;
            int tempK = 6500, contrastPct = 100, gammaPct = 100, invert = 0, saturationPct = 100;
            if (args >> name >> tempK >> contrastPct >> gammaPct >> invert) {
                if (!(args >> saturationPct)) saturationPct = 100;  // optional: through the CRTC's colour matrix
                j << R"({"type":"set_monitor_color","name":)" << stillwater::json::quote(name)
                  << R"(,"temperature_k":)" << tempK << R"(,"contrast_pct":)" << contrastPct
                  << R"(,"gamma_pct":)" << gammaPct << R"(,"invert":)" << (invert ? "true" : "false")
                  << R"(,"saturation_pct":)" << saturationPct << "}";
                ok = true;
            }
        }
        if (ok) {
            const auto evs = host.request(j.str());
            if (!evs.empty()) {
                if (evs[0].find(R"("type":"monitors")") != std::string::npos) {
                    const std::string msg = "EVENT:MONITORS " + evs[0];
                    reply(conn, msg);
                    broadcast(msg);
                } else {
                    reply(conn, "EVENT:MONITOR_ERROR " + evs[0]);
                }
            }
        }
    } else if (cmd == "GET_DOCK_WIDTH") {
        reply(conn, "EVENT:DOCK_WIDTH " + std::to_string(settings_.dockWidth));
    } else if (cmd == "SET_DOCK_WIDTH") {
        int w = 0;
        if (args >> w) {
            settings_.dockWidth = bottomBarLayout() ? std::clamp(w, 32, 42) : std::clamp(w, 54, 76);
            saveDockWidth();
            applyReservedArea();
            broadcast("EVENT:DOCK_WIDTH " + std::to_string(settings_.dockWidth));
        }
    } else if (cmd == "GET_SIDE_ICON") {
        reply(conn, "EVENT:SIDE_ICON " + std::to_string(settings_.sideIcon));
    } else if (cmd == "SET_SIDE_ICON") {
        // <px>: the side bar's app icons; the bar is 12 px wider.
        int px = 0;
        if (args >> px) {
            settings_.sideIcon = std::clamp(px, 28, 64);
            saveSideIcon();
            applyReservedArea();
#ifdef MYSHELL_HAVE_SKIA
            skiaBarSync();
#endif
            broadcast("EVENT:SIDE_ICON " + std::to_string(settings_.sideIcon));
        }
    } else if (cmd == "GET_ISLAND_ICON") {
        reply(conn, "EVENT:ISLAND_ICON " + std::to_string(settings_.islandIcon));
    } else if (cmd == "SET_ISLAND_ICON") {
        // <px>: the islands' app icons; the column widens with them.
        int px = 0;
        if (args >> px) {
            settings_.islandIcon = std::clamp(px, 20, 44);
            saveIslandIcon();
            applyReservedArea();
#ifdef MYSHELL_HAVE_SKIA
            skiaBarSync();
#endif
            broadcast("EVENT:ISLAND_ICON " + std::to_string(settings_.islandIcon));
        }
    } else if (cmd == "GET_SHELL_LAYOUT") {
        sendShellLayout(conn);
    } else if (cmd == "SET_SHELL_LAYOUT") {
        std::string word;
        if (args >> word && (word == "sidebar" || word == "topbar" || word == "bottombar" || word == "mac")) {
            normalizeShellLayout(word);
            settings_.barStyle.clear();  // a built-in, by its old name
            settings_.barStyleHeight = 0;
            styleThickness_ = 0;
            saveShellLayout();
            applyReservedArea();
            if (skiaBar_) {
                // The other layout's bar (the top bar or the islands), its popouts anchored there.
                skiaBarRemake();
            }
            broadcast("EVENT:SHELL_LAYOUT " + settings_.shellLayout);
            broadcast("EVENT:SHELL_COMPACT " + std::to_string(settings_.shellCompact));
        }
    } else if (cmd == "GET_BAR_STYLES") {
        // The bar styles on offer (built in and installed) and the one in force (glue/bar_style_glue.cpp).
        reply(conn, "EVENT:BAR_STYLES " + barStyles().json());
        reply(conn, "EVENT:BAR_STYLE " + barStyleId());
        reply(conn, "EVENT:BAR_STYLE_HEIGHT " + std::to_string(settings_.barStyle.empty() ? 0 : styleThickness_));
        reply(conn, std::string("EVENT:BAR_STYLE_FLOAT ") + (barFloats() ? "1" : "0"));
        reply(conn, std::string("EVENT:BAR_STYLE_SHRINK ") + (settings_.barShrink ? "1" : "0"));
    } else if (cmd == "SET_BAR_STYLE_HEIGHT") {
        // <px>: the plugin style in force at that height (Settings > Desktop > Bar).
        int px = 0;
        args >> px;
        if (!setBarStyleHeight(px)) reply(conn, "EVENT:BAR_STYLE_HEIGHT 0");
    } else if (cmd == "SET_BAR_STYLE_FLOAT") {
        // <0|1>: the plugin style in force floats, or keeps its room.
        int on = 0;
        args >> on;
        if (!setBarStyleFloat(on != 0)) reply(conn, "EVENT:BAR_STYLE_FLOAT 0");
    } else if (cmd == "SET_BAR_STYLE_SHRINK") {
        // <0|1>: windows shrink straight to their icon, or go into the bar as its style draws them.
        int on = 0;
        args >> on;
        if (!setBarStyleShrink(on != 0)) reply(conn, "EVENT:BAR_STYLE_SHRINK 0");
    } else if (cmd == "SET_BAR_STYLE") {
        // <id> [right|left]; "builtin": the built-in as it was before a plugin's
        std::string id, edge;
        args >> id >> edge;
        if (const std::string was = barStyleId(); setBarStyle(id, edge)) {
            pendingBarStyle_.clear();
            if (id != was && onScreen(conn)) packageStyleForBar(id);
        }
        else if (id.rfind("ext-", 0) == 0) {
            // A package just installed and not loaded yet: its style when it comes.
            pendingBarStyle_ = id;
            pendingBarStyleUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        } else reply(conn, "EVENT:BAR_STYLE " + barStyleId());
    } else if (cmd == "GET_SIDEBAR_STYLE") {
        sendSideStyle(conn);
    } else if (cmd == "SET_SIDEBAR_STYLE") {
        // <islands|bar> [right|left]: the sidebar layout's look and its bar's edge.
        std::string style, edge;
        args >> style >> edge;
        if (style == "islands" || style == "bar") {
            if (edge != "right" && edge != "left") edge = settings_.barEdge == "left" ? "left" : "right";
            if (style != settings_.sideStyle || edge != settings_.barEdge || !settings_.barStyle.empty()) {
                settings_.barStyle.clear();
                settings_.barStyleHeight = 0;
                styleThickness_ = 0;
                settings_.sideStyle = style;
                settings_.barEdge = edge;
                saveShellLayout();
                applyReservedArea();
                if (skiaBar_ && settings_.shellLayout == "sidebar") {
                    // The sidebar again in its new look, its popouts anchored there.
                    skiaBarRemake();
                }
            }
            sendSideStyle(0);
        }
    } else if (cmd == "SET_SHELL_COMPACT") {
        // The top bar is always compact on the core (normalizeShellLayout);
        // the shell still asks, so the answer is the state as it stands.
        int v = 0;
        if (args >> v) broadcast("EVENT:SHELL_COMPACT " + std::to_string(settings_.shellCompact));
    } else if (cmd == "GET_APP_MENU") {
        reply(conn, appMenuEvent());
    } else if (cmd == "SET_CURSOR_THEME") {
        std::string theme;
        std::getline(args >> std::ws, theme);
        while (!theme.empty() && (theme.back() == '\r' || theme.back() == ' ' || theme.back() == '\t')) theme.pop_back();
        if (!theme.empty()) {
            setenv("XCURSOR_THEME", theme.c_str(), 1);
            host.cursorConfig(theme, 0);
        }
    } else if (cmd == "SET_CURSOR_SIZE") {
        uint32_t sz = 0;
        if (args >> sz && sz > 0) {
            sz = std::clamp<uint32_t>(sz, 16, 256);
            setenv("XCURSOR_SIZE", std::to_string(sz).c_str(), 1);
            host.cursorConfig({}, sz);
        }
    } else if (cmd == "SET_DARK" || cmd == "SET_UI_DARK") {
        // The compositor owns light/dark (services/color_scheme): this flips it,
        // writes gsettings/gtk-theme/kdeglobals and answers every client with EVENT:DARK.
        int v = 0;
        if (!(args >> v)) return;
        // telemetry-service replays its cached flag (Theme/lastDarkMode) as soon as it
        // connects (WindowManagerClient::onConnected): that's not a choice, and it would
        // undo what changed meanwhile (a settings timer's Light, set while the shell was
        // restarting). Its first SET_UI_DARK in a new connection's first seconds is
        // answered with the flag as it is instead; later ones are the user's.
        if (cmd == "SET_UI_DARK") {
            auto it = clients_.find(conn);
            if (it != clients_.end() && !it->second.darkReplaySeen) {
                it->second.darkReplaySeen = true;
                const int64_t age = static_cast<int64_t>(host.timeMs()) - it->second.openedMs;
                if (it->second.openedMs > 0 && age < 5000 && (v != 0) != (settings_.uiDark == 1)) {
                    host.debug("dark: ignored a shell's replay of its cached flag (" + std::to_string(v) + ")");
                    reply(conn, std::string("EVENT:DARK ") + (settings_.uiDark == 1 ? "1" : "0"));
                    return;
                }
            }
        }
        // Light/dark is per account. The session owner's clients (its settingsd's timers, its
        // shell) while another account is on screen set the owner's, which comes back with it;
        // the account on screen is left alone. Any other account's are ignored.
        const uint32_t from = clients_.count(conn) ? clients_[conn].uid : ownerUid();
        if (from != ownerUid()) {
            if (from == primaryUid()) {
                primaryDark_ = v != 0 ? 1 : 0;
                if (scheme_) scheme_->applySystem(v != 0);
                reply(conn, std::string("EVENT:DARK ") + (v != 0 ? "1" : "0"));
                host.debug("dark: the session owner's, set while another account is on screen (" + std::to_string(v) + ")");
            }
            return;
        }
        setDark(v != 0);
    } else if (cmd == "GET_DARK") {
        int d = settings_.uiDark;
        if (clients_.count(conn) && clients_[conn].uid != ownerUid() && clients_[conn].uid == primaryUid() && primaryDark_ >= 0) d = primaryDark_;
        reply(conn, std::string("EVENT:DARK ") + (d == 1 ? "1" : "0"));
    } else if (cmd == "SET_LAYER_HITBOX") {
        std::string ns;
        int enabled = 1;
        if (args >> ns >> enabled) setHitbox(ns, enabled != 0);

    // ---- debugging (Settings > Experiments > Blur call trace) ----
    } else if (cmd == "BLUR_TRACE") {
        // BLUR_TRACE [secs]: the core records its blur functions' calls.
        double secs = 3;
        if (!(args >> secs)) secs = 3;
        std::ostringstream req;
        req << R"({"type":"blur_trace","secs":)" << std::clamp(secs, 0.2, 30.0) << '}';
        host.request(req.str());
        reply(conn, "EVENT:BLUR_TRACE {\"state\":\"recording\"}");
    } else if (cmd == "GET_BLUR_TRACE") {
        // The last trace, one line of JSON (render/blur_trace.rs).
        std::string text = R"({"state":"idle"})";
        for (const std::string &line : host.request(R"({"type":"blur_trace_result"})")) {
            const json::Value v = json::parse(line);
            if (v.isObject() && v.str("type") == "text") text = v.str("text");
        }
        reply(conn, "EVENT:BLUR_TRACE " + text);

    // ---- input ----
    } else if (cmd == "RELOAD_SHORTCUTS" || cmd == "CAPTURE_KEYS") {
        shortcutCommand(conn, cmd, args);
    } else if (spatialSettings(conn, cmd, args)) {
    } else if (cmd == "GET_GAME_KEYS" || cmd == "SET_GAME_APPS") {
        gameKeysCommand(conn, cmd, args);
    } else if (cmd == "GET_LANGUAGES" || cmd == "SET_INPUT_SOURCE" || cmd == "NEXT_INPUT_SOURCE" ||
               cmd == "SET_IME_MODE" || cmd == "SET_UI_LANGUAGE") {
        langCommand(conn, cmd, args);
    } else if (cmd == "GET_INPUT") {
        std::string s = "EVENT:INPUT";
        for (auto &[k, v] : settings_.input) s += " " + k + "=" + v;
        reply(conn, s);
    } else if (cmd == "SET_INPUT") {
        std::string key, value;
        if (args >> key >> value && settings_.input.count(key)) {
            const std::string was = std::exchange(settings_.input[key], value);
            saveInput();
            pushInput();
            if (key == "float_containers") skiaBarSync();
            if (key == "floating_windows" && was != value) freeModeChanged();
            if (key == "floating_windows" || key == "floating_start" || key.rfind("osk_", 0) == 0) skiaBarSync();
            if (key.rfind("rotate_", 0) == 0) rotationSync();
            if (key == "game_workspace") {
                gameWhy_ = "\x01";  // game mode looked at again
                if (const Window *f = world.focused()) gameKeysCheck(MS_CHANGED, *f);
                else gameWhy_.clear(), gameMode_ = false, keyModesPush();
                gameCheckAll();
            }
            std::string s = "EVENT:INPUT";
            for (auto &[k, v] : settings_.input) s += " " + k + "=" + v;
            broadcast(s);
        }

    // ---- lock and session (ipc/session.cpp) ----
    } else if (cmd == "LOCK" || cmd == "LOCK_AWAKE") {
        lockSession(conn, cmd == "LOCK_AWAKE");
    } else if (cmd == "SCREEN_OFF" || cmd == "SCREEN_ON" || cmd == "GET_LOCK_MEDIA" || cmd == "LOCK_MEDIA" || cmd == "LOCK_APPS" || (cmd == "POWER" && !greeterMode() && lockClient(conn))) {
        std::string rest;
        std::getline(args >> std::ws, rest);
        if (lockClient(conn)) lockControlCommand(conn, cmd, rest);
    } else if (cmd == "LOCK_SAYS" || cmd == "LOCK_READER") {
        std::string rest;
        std::getline(args >> std::ws, rest);
        lockSpeech(conn, cmd, rest);
    } else if (cmd == "GET_AUTOLOGIN" || cmd == "SET_AUTOLOGIN" || cmd == "RETURN_TO_GDM" || cmd == "POWER") {
        std::string rest;
        std::getline(args >> std::ws, rest);
        signInCommand(conn, cmd, rest);
    } else if (cmd == "GET_CORE_GPU") {
        reply(conn, coreGpuLine(host));
    } else if (cmd == "GET_LOCK_PIN") {
        reply(conn, std::string("EVENT:LOCK_PIN ") + (lockPinSet(clients_[conn].uid) ? "1" : "0"));
    } else if (cmd == "SET_LOCK_PIN" || cmd == "CLEAR_LOCK_PIN") {
        std::string rest;
        std::getline(args >> std::ws, rest);
        lockPinCommand(conn, cmd, rest);
        explicit_bzero(rest.data(), rest.size());
    } else if (cmd == "KILL_APPS") {
        uint32_t except = 0;
        args >> except;
        killApps(except);
    } else if (cmd == "QUIT_COMPOSITOR") {
        host.request(R"({"type":"quit"})");
    } else if (cmd == "GET_WALLPAPER") {
        reply(conn, "EVENT:WALLPAPER " + desktopWallpaper_);
    } else if (cmd == "SET_WALLPAPER") {
        std::string path;
        std::getline(args >> std::ws, path);
        desktopWallpaper_ = path;
        host.wallpaperSet(path);
        shownWallpaper_ = path;
    } else if (cmd == "SET_SCALE") {
        float scale = 1.f;
        if (args >> scale) setScale(scale);
    } else if (cmd == "CAPTURE_WINDOW") {
        uint64_t id = 0;
        args >> id;
        captureWindow(conn, id);
    } else if (cmd == "FLUSH_USAGE") {
        usageFlush();
        reply(conn, "USAGE_FLUSHED");
    } else if (cmd == "DUMP_SCENE") {
        reply(conn, sceneText());
    } else if (cmd == "SWITCH_USER") {
        std::string name;
        if (args >> name) requestSwitch(name);
        else if (canSwitchScreen()) switchScreen();  // (the lock's button)
    } else if (cmd == "SESSION_MENU") {  // the shell's power entries (skia_session 1)
        sessionMenu();
    } else if (cmd == "SESSION_END") {
        std::string action;
        if (args >> action) sessionRequest(action);
    } else if (cmd == "LOGOUT_USER") {
        std::string name;
        if (args >> name) requestLogout(name);
    } else if (cmd == "SWITCH_READY") {  // from myshell-lock --switch
        uint32_t uid = 0;
        std::string token;
        if (args >> uid) args >> token, switchReady(conn, uid, token);

    // ---- placement ----
    } else if (cmd == "LAUNCH_PLACEMENT") {
        std::string where;
        args >> where;
        setLaunchPlacement(where);
    } else if (cmd == "GET_WORKSPACE_ROOM") {
        // Windows there, and the most it takes: as many as it has when no other fits beside them.
        const uint32_t ws = world.workspaces.active;
        const int n = tiles_[ws].count();
        reply(conn, "EVENT:WORKSPACE_ROOM " + std::to_string(n) + " " + std::to_string(roomOn(ws, ~uint64_t(0)) ? std::max(n + 1, mainLimit()) : n));
    } else if (cmd == "INSERT_WORKSPACE_WITH_WINDOW" || cmd == "INSERT_WORKSPACE_WITH_WINDOW_INSTANT") {
        uint32_t at = 0;
        uint64_t id = 0;
        if (args >> at >> id) insertWorkspaceWithWindow(at, id);
    } else if (cmd == "SCROLL") {
        double px = 0;
        if (args >> px) scrollBy(px);

    } else if (cmd == "GET_ROTATION" || cmd == "ROTATION_UPRIGHT") {
        rotationCommand(conn, cmd);

    // ---- every monitor's brightness (glue/brightness_glue.cpp) ----
    } else if (cmd == "GET_BRIGHTNESS") {
        // [refresh]: the panel read again, each monitor asked again (the answers broadcast).
        std::string w;
        if (args >> w && w == "refresh" && brightness_) brightness_->refresh();
        reply(conn, "EVENT:BRIGHTNESS " + brightnessJson());
    } else if (cmd == "SET_MONITOR_BRIGHTNESS") {
        std::string name;
        int pct = -1;
        if (args >> name >> pct) setMonitorBrightness(name, pct);

    // ---- adaptive brightness (display/adaptive_brightness.cpp) ----
    } else if (cmd == "GET_BACKLIGHT_STATE") {
        reply(conn, "EVENT:BACKLIGHT_STATE " + ab_->backlightState());
    } else if (cmd == "GET_ADAPTIVE_BRIGHTNESS") {
        reply(conn, "EVENT:ADAPTIVE_BRIGHTNESS " + ab_->prefsReport());
        reply(conn, "EVENT:ADAPTIVE_BRIGHTNESS_STATE " + ab_->status());
    } else if (cmd == "SET_ADAPTIVE_BRIGHTNESS") {
        std::string key, value;
        if (args >> key >> value && ab_->setPref(key, value)) {
            updateLuminanceWatch();
            broadcast("EVENT:ADAPTIVE_BRIGHTNESS " + ab_->prefsReport());
        }
    } else if (cmd == "TEST_ADAPTIVE_BRIGHTNESS") {
        int on = 0;
        if (args >> on) ab_->setTesting(on != 0);
    } else if (cmd == "GET_LUMINANCE") {
        if (const std::string l = ab_->luminanceLine(); !l.empty()) reply(conn, l);
    } else if (cmd == "WATCH_LUMINANCE") {
        // [1|0], default 1: the current values now, then every new sample.
        int on = 1;
        args >> on;
        if (on) lumWatchers_.insert(conn);
        else lumWatchers_.erase(conn);
        updateLuminanceWatch();
        if (const std::string l = ab_->luminanceLine(); on && !l.empty()) reply(conn, l);

    // ---- dock ----
    } else if (cmd == "SET_DOCK_ICON" || cmd == "SET_MINIMIZED_TILE") {
        // id x y w h [...]: where the window's dock icon (or its minimized
        // tile in the tray) is, output-local: what it minimizes into. The
        // core keeps that per app.
        uint64_t id = 0;
        ms_rect r{};
        // The Skia sidebar draws the dock and says where its tiles are itself (skiaDockTile):
        // the shell's hidden dock would report its own, unseen layout.
        if (skiaDrawsDock()) {
        } else if (args >> id >> r.x >> r.y >> r.w >> r.h) {
            auto it = world.windows.find(id);
            if (it != world.windows.end() && !it->second.appId.empty() && r.w > 0 && r.h > 0) {
                host.dockIcon(it->second.appId, r);
                if (cmd == "SET_DOCK_ICON") dockIcons_[it->second.appId] = r;
            }
            if (cmd == "SET_DOCK_ICON" && it != world.windows.end() && r.w > 0 && r.h > 0) winIcons_[id] = r;
            // The tray tile's look (radius, icon size, fill): what the
            // minimize box lands on, made to match (window_motion.cpp).
            int radius = 0, iconPx = 0;
            unsigned long argb = 0;
            if (cmd == "SET_MINIMIZED_TILE" && r.w > 0 && r.h > 0) {
                MinTile t;
                t.rect = r;
                if (args >> radius >> iconPx >> argb) {
                    t.radius = std::clamp(radius, 0, std::min(r.w, r.h) / 2);
                    t.iconPx = std::clamp(iconPx, 1, std::max(r.w, r.h));
                    t.fill[0] = ((argb >> 16) & 0xff) / 255.f;
                    t.fill[1] = ((argb >> 8) & 0xff) / 255.f;
                    t.fill[2] = (argb & 0xff) / 255.f;
                    t.fill[3] = ((argb >> 24) & 0xff) / 255.f;
                } else {
                    t.radius = std::min(r.w, r.h) / 4;
                    t.iconPx = std::min(r.w, r.h) * 2 / 3;
                }
                minTiles_[id] = t;
                minimizeTileKnown(id);
            }
        }
    } else if (cmd == "SET_HOME_ICON") {
        // x y w h: the bar's home icon (output-local; 0 0 0 0: none). A
        // tile drag held over it goes to the desktop.
        ms_rect r{};
        if (!skiaDrawsDock() && args >> r.x >> r.y >> r.w >> r.h) homeIcon_ = r;
    } else if (cmd == "SET_MINIMIZE_DROP") {
        // The tray's open slot for a tile drag's drop-to-minimize
        // (output-local; 0 0 0 0 once it's closed).
        ms_rect r{};
        if (args >> r.x >> r.y >> r.w >> r.h) minimizeDrop_ = r;
    } else if (cmd == "SET_APPS_OPEN") {
        // The launcher is open: nothing depends on it here yet.

    // ---- input ----
    } else if (cmd == "CLAIM_MEDIA_KEYS") {
        const ms_handle was = mediaKeyOwner_;
        mediaKeyOwner_ = conn;
        if (was && was != conn && clients_.count(was)) tagClient(was);
        tagClient(conn);
    } else if (cmd == "SET_KBD_IDLE") {
        // The keyboard backlight's idle timeout (s, 0 = off): policy/kbd_idle.cpp.
        int s = 0;
        if (args >> s && std::max(s, 0) != settings_.kbdIdleSeconds) {
            settings_.kbdIdleSeconds = std::max(s, 0);
            kbdIdleChanged(mediaFocusNow());
        }
    } else if (cmd == "SET_MEDIA_FOCUS") {
        // A video fullscreen on the active workspace: the backlight goes
        // after 2 s quiet; back up at once when it ends.
        int on = 0;
        if (args >> on && (on != 0) != (settings_.mediaFocus != 0)) {
            const bool was = mediaFocusNow();
            settings_.mediaFocus = on != 0;
            mediaFocusConn_ = on ? conn : 0;
            kbdIdleChanged(was);
        }
    } else if (cmd == "SET_ACTIVE_PLAYER_WINDOW") {
        args >> settings_.activePlayerWindow;

    } else if (cmd == "OVERLAY_SHOW" || cmd == "OVERLAY_CLOSE") {
        overlayCommand(conn, cmd, args);  // ui/overlay_glue.cpp
    } else if (cmd == "GET_CAPTURE" || cmd == "SET_CAPTURE_APPS" || cmd == "STOP_SHARING") {
        captureCommand(conn, cmd, args);  // glue/cast_pick_glue.cpp
    } else if (cmd == "STYLE_ASK") {
        std::string id;
        args >> id;
        packageStyleAsk(conn, id);  // glue/package_style_glue.cpp
    } else if (cmd == "CAST_PICK") {
        std::string rest;
        std::getline(args, rest);
        castPickRequest(conn, rest);  // glue/cast_pick_glue.cpp
    } else {
        host.debug("socket: unhandled " + cmd);
    }
}

}  // namespace stillwater::iface
