// Instant user switching (the original's user_switch.cpp, the policy half;
// the core parks whoever isn't on screen, users.rs).
//
// Other accounts' apps and shell connect to this compositor as themselves:
// myshell-userswitchd (system/userswitch/, root) opens their session on
// the first unlock this boot and, on START, hands over two listening
// sockets made in their runtime dir — Wayland and their myshell-wm.sock —
// which the core accepts on (wayland_listen_fd, socket_listen_fd).
//
// A switch goes through myshell-lock (tools/lock/): it locks the screen,
// asks for the target's password (checked by the helper; the primary
// account's by PAM or the lock PIN) unless they're remembered, then says
// SWITCH_READY <uid> on myshell-wm.sock. The swap happens while the screen
// is locked (completeSwitch()), and SWITCH_GO lets the lock play its exit —
// held until the arriving shell has drawn its desktop on a first switch.
//
// To act as a signed-in account the helper wants its token, which it gives
// only for that account's password: the lock passes it on in SWITCH_READY.
// A compositor that has none (it restarted) asks for the password again.
//
// Per account: the plugin's tiling trees and window origins, the
// layer-shadow glass, the settings-v1 requests (replayed on every switch,
// in the order last set), the shell layout (shell_layout.conf has a line
// per uid). IPC events reach only the account on screen; the others'
// commands are dropped but for HELLO/PONG/LOCK/LIST_USERS, and the
// arriving shell gets EVENT:RESYNC and asks for everything again.

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <pwd.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {

constexpr const char *kHelperSocket = "/run/myshell/user-switch.sock";
constexpr int kStartTimeoutMs = 30000;
constexpr int kQuickTimeoutMs = 3000;
// The lock's reveal waits this long at most for the arriving desktop.
constexpr uint32_t kDesktopHoldMs = 15000;
constexpr const char *kDesktopNamespace = "myshell-desktop";

void wipe(std::string &s) {
    if (!s.empty()) explicit_bzero(s.data(), s.size());
    s.clear();
}

std::string displayNameOf(const passwd *pw) {
    std::string name = pw->pw_gecos ? pw->pw_gecos : "";
    name = name.substr(0, name.find(','));
    return name.empty() ? std::string(pw->pw_name) : name;
}

std::string shellQuote(const std::string &s) {
    std::string out = "'";
    for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

bool testSeam() { return std::getenv("MYSHELL_TEST_USER_SWITCH") != nullptr; }

}  // namespace

// One request to myshell-userswitchd: every reply line until it hangs up,
// and the file descriptors it passed along. True if the first line is OK.
bool Interface::helperCall(std::string request, std::vector<std::string> &lines, std::vector<int> *fds, int timeoutMs) {
    lines.clear();
    if (fds) fds->clear();
    int s = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const char *path = std::getenv("MYSHELL_USER_SWITCH_SOCKET");
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path && *path ? path : kHelperSocket);
    if (::connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(s);
        wipe(request);
        return false;
    }
    request.push_back('\n');
    size_t sent = 0;
    while (sent < request.size()) {
        ssize_t n = ::send(s, request.data() + sent, request.size() - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }
    const bool complete = sent == request.size();
    wipe(request);
    if (!complete) {
        ::close(s);
        return false;
    }
    std::string buf;
    for (;;) {
        char data[4096];
        char control[CMSG_SPACE(4 * sizeof(int))] = {};
        iovec iov{data, sizeof(data)};
        msghdr mh{};
        mh.msg_iov = &iov;
        mh.msg_iovlen = 1;
        mh.msg_control = control;
        mh.msg_controllen = sizeof(control);
        ssize_t n = ::recvmsg(s, &mh, MSG_CMSG_CLOEXEC);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
            if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS) continue;
            const size_t count = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            for (size_t k = 0; k < count; ++k) {
                int got = -1;
                memcpy(&got, CMSG_DATA(cm) + k * sizeof(int), sizeof(int));
                if (fds) fds->push_back(got);
                else ::close(got);
            }
        }
        buf.append(data, static_cast<size_t>(n));
    }
    ::close(s);
    std::istringstream in(buf);
    std::string line;
    while (std::getline(in, line)) lines.push_back(line);
    const bool ok = !lines.empty() && lines[0].rfind("OK", 0) == 0;
    if (!ok && fds) {
        for (int f : *fds) ::close(f);
        fds->clear();
    }
    return ok;
}

// ---- accounts -------------------------------------------------------------

uint32_t Interface::primaryUid() const { return static_cast<uint32_t>(::getuid()); }

uint32_t Interface::ownerUid() const {
    const uint32_t o = host.ownerGet();
    return o == 0xffffffffu ? primaryUid() : o;
}

void Interface::refreshUsers() {
    std::vector<std::string> lines;
    users_.clear();
    if (!helperCall("LIST", lines, nullptr, kQuickTimeoutMs)) return;
    rememberUsers_ = lines[0].find("remember=0") == std::string::npos;
    muteBackground_ = lines[0].find("background_audio=play") == std::string::npos;
    for (const std::string &line : lines) {
        // USER <name> <uid> <unlocked> <display name...>
        if (line.rfind("USER ", 0) != 0) continue;
        std::istringstream in(line.substr(5));
        UserInfo u;
        int unlocked = 0;
        if (!(in >> u.name >> u.uid >> unlocked)) continue;
        u.unlocked = unlocked != 0;
        std::getline(in >> std::ws, u.display);
        if (u.display.empty()) u.display = u.name;
        users_.push_back(u);
    }
}

std::string Interface::userName(uint32_t uid) const {
    for (const auto &u : users_)
        if (u.uid == uid) return u.name;
    if (const passwd *pw = ::getpwuid(uid)) return pw->pw_name;
    return std::to_string(uid);
}

std::string Interface::userDisplay(uint32_t uid) const {
    for (const auto &u : users_)
        if (u.uid == uid) return u.display;
    if (const passwd *pw = ::getpwuid(uid)) return displayNameOf(pw);
    return std::to_string(uid);
}

std::string Interface::usersJson() {
    refreshUsers();
    const uint32_t primary = primaryUid(), owner = ownerUid();
    std::ostringstream j;
    if (canSwitchScreen()) return "{\"active\":\"" + jsonEscape(userName(owner)) + "\",\"activeUid\":" + std::to_string(owner) + ",\"switch\":true,\"users\":[]}";
    j << "{\"active\":\"" << jsonEscape(userName(owner)) << "\",\"activeUid\":" << owner << ",\"primary\":\"" << jsonEscape(userName(primary))
      << "\",\"remember\":" << (rememberUsers_ ? "true" : "false") << ",\"users\":[";
    // The compositor's own account (the greeter) isn't a person to switch to.
    bool first = true;
    if (!greeterMode()) {
        first = false;
    j << "{\"name\":\"" << jsonEscape(userName(primary)) << "\",\"uid\":" << primary << ",\"display\":\"" << jsonEscape(userDisplay(primary))
      << "\",\"unlocked\":true,\"primary\":true,\"active\":" << (owner == primary ? "true" : "false") << "}";
    }
    for (const auto &u : users_) {
        j << (first ? "{" : ",{") << "\"name\":\"" << jsonEscape(u.name) << "\",\"uid\":" << u.uid << ",\"display\":\"" << jsonEscape(u.display)
          << "\",\"unlocked\":" << (u.unlocked && userTokens_.count(u.uid) ? "true" : "false") << ",\"primary\":false,\"active\":" << (owner == u.uid ? "true" : "false")
          << "}";
        first = false;
    }
    j << "]}";
    return j.str();
}

bool Interface::onScreen(ms_handle conn) const {
    auto it = clients_.find(conn);
    return it == clients_.end() || it->second.uid == ownerUid();
}

// ---- switching ------------------------------------------------------------

void Interface::requestSwitch(const std::string &name) {
    if (sw_.lock || lockProcess_) return;  // one lock at a time
    // Test-only: SWITCH_USER uid:<n> swaps straight to a fake account.
    if (testSeam() && name.rfind("uid:", 0) == 0) {
        completeSwitch(static_cast<uint32_t>(std::strtoul(name.c_str() + 4, nullptr, 10)));
        return;
    }
    refreshUsers();
    const uint32_t primary = primaryUid();
    if (name == userName(primary)) {
        if (ownerUid() == primary) return;
        if (greeterMode()) {  // "switch user" from a person's session: to the greeter
            completeSwitch(primary);
            return;
        }
        startSwitchLock(name, primary, !rememberUsers_);
        return;
    }
    auto it = std::find_if(users_.begin(), users_.end(), [&](const UserInfo &u) { return u.name == name; });
    if (it == users_.end()) {
        host.error("user switch: " + name + " can't be switched to (see /etc/myshell/user-switch.conf, myshell-userswitch.socket)");
        return;
    }
    if (it->uid == ownerUid()) return;
    // Under the greeter every person asks for their password (no account behind them to come
    // back to unlocked).
    startSwitchLock(it->name, it->uid, greeterMode() || !(rememberUsers_ && it->unlocked && userTokens_.count(it->uid)));
}

void Interface::startSwitchLock(const std::string &name, uint32_t uid, bool prompt) {
    const std::string title = "Switch to " + userDisplay(uid) + (prompt ? " \xc2\xb7 Esc cancels" : "");
    std::string cmd = "exec " + lockCommand() + " --switch " + shellQuote(name) + " " + std::to_string(uid) + " --title " + shellQuote(title);
    if (!prompt) cmd += " --no-prompt";
    sw_ = PendingSwitch{};
    sw_.uid = uid;
    sw_.name = name;
    sw_.lock = host.processSpawn(cmd, "switch-lock");
    if (!sw_.lock) host.error("user switch: couldn't start myshell-lock");
}

// The lock checked the password: the swap, behind it.
std::string Interface::helperRequest(const char *verb, uint32_t uid) const {
    const auto t = userTokens_.find(uid);
    return std::string(verb) + " " + userName(uid) + (t == userTokens_.end() ? "" : " " + t->second);
}

void Interface::switchReady(ms_handle conn, uint32_t uid, const std::string &token) {
    // From the real lock's account tiles (tools/lock, docs/updates.md phase 4): it checked the
    // account's password itself (the helper for another account, PAM or the PIN for ours).
    if (!sw_.lock && !sw_.lockConn && conn && conn == greeterLockConn_) {
        refreshUsers();
        const bool known = uid == primaryUid() ||
                           std::any_of(users_.begin(), users_.end(), [&](const UserInfo &u) { return u.uid == uid; });
        if (!known || uid == ownerUid()) {
            reply(conn, "SWITCH_FAIL That account can't be switched to");
            return;
        }
        sw_ = PendingSwitch{};
        sw_.uid = uid;
        sw_.name = userName(uid);
        sw_.fromLock = true;
        if (!token.empty()) userTokens_[uid] = token;
        sw_.lockConn = conn;
        host.info("user switch: to " + sw_.name + " from the lock screen");
        if (uid != primaryUid() && !userWayland_.count(uid)) {
            helperAsync(HelperJob::Start, uid, sw_.name);
            return;
        }
        switchSocketsReady(true);
        return;
    }
    if (!sw_.lock || uid != sw_.uid || sw_.lockConn) return;
    const uint32_t pid = clients_.count(conn) ? clients_[conn].pid : 0;
    if (!pid || pid != host.processPid(sw_.lock)) {
        host.error("user switch: SWITCH_READY from pid " + std::to_string(pid) + ", not the lock");
        return;
    }
    sw_.lockConn = conn;
    if (!token.empty()) userTokens_[uid] = token;
    if (uid != primaryUid() && !userWayland_.count(uid)) {
        helperAsync(HelperJob::Start, uid, sw_.name);  // their sockets first
        return;
    }
    switchSocketsReady(true);
}

void Interface::switchSocketsReady(bool ok) {
    if (!sw_.lockConn) return;
    if (!ok) {
        reply(sw_.lockConn, "SWITCH_FAIL couldn't start " + userDisplay(sw_.uid) + "'s session");
        return;
    }
    const uint32_t uid = sw_.uid;
    if (uid != primaryUid()) {
        // Their sound goes through the primary account's audio server: the
        // helper (re)opens the way there.
        std::vector<std::string> lines;
        if (!helperCall(helperRequest("GRANT", uid), lines, nullptr, kQuickTimeoutMs))
            host.error("user switch: GRANT " + userName(uid) + ": " + (lines.empty() ? "no answer" : lines[0]));
    }
    else {
        // The greeter: nobody's on screen for polkit's purposes (the helper's on-screen file).
        std::vector<std::string> lines;
        helperCall("ONSCREEN -", lines, nullptr, kQuickTimeoutMs);
    }
    completeSwitch(uid);
    // The desktop is the plugin's own (shell_ui/desktop/desktop.hpp): always up. Else the shell's surface.
    bool desktopUp = desktop_ != nullptr;
    for (auto &[h, l] : world.layers)
        if (l.nameSpace == kDesktopNamespace) desktopUp = true;
    if (desktopUp) {
        switchGo();
    } else {
        sw_.waitingDesktop = true;
        sw_.holdTimer = host.timerStart(kDesktopHoldMs, false);
    }
}

void Interface::switchGo() {
    if (sw_.holdTimer) host.timerCancel(sw_.holdTimer);
    sw_.holdTimer = 0;
    sw_.waitingDesktop = false;
    if (sw_.lockConn) reply(sw_.lockConn, "SWITCH_GO");
    if (sw_.fromLock) sw_ = PendingSwitch{};  // the lock unlocks itself now: nothing more to wait for
}

void Interface::userLayerMapped(const LayerSurface &l) {
    if (sw_.waitingDesktop && l.nameSpace == kDesktopNamespace) switchGo();
}

bool Interface::userSwitchTimer(ms_handle t) {
    if (t && t == sw_.holdTimer) {
        sw_.holdTimer = 0;
        switchGo();
        return true;
    }
    if (t && t == helperPoll_) {
        helperPoll_ = 0;
        helperPollTick();
        return true;
    }
    return false;
}

bool Interface::userSwitchProcessExit(ms_handle process) {
    if (!process || process != sw_.lock) return false;
    if (sw_.holdTimer) host.timerCancel(sw_.holdTimer);
    sw_ = PendingSwitch{};
    return true;
}

// Who's on screen changes: the plugin's own state of each account goes with
// its windows, the arriving account's comes back.
void Interface::completeSwitch(uint32_t uid) {
    const uint32_t leaving = ownerUid();
    if (uid == leaving) return;
    if (drag_.phase != Drag::Idle) dragFinish();
    heroLandAll();
    pipMove_ = pipResize_ = 0;
    if (swipe_.active) swipe_ = Swipe{};
    switcherCancel();  // its windows are about to go

    UserState &out = userStates_[leaving];
    out.tiles = std::move(tiles_);
    out.restorePoints = std::move(restorePoints_);
    out.maximizeOrigins = std::move(maximizeOrigins_);
    out.maximized = std::move(maximized_);
    out.tiledMapped = std::move(tiledMapped_);
    out.glass = std::move(glass_);
    out.focusOrder = std::move(focusOrder_);
    out.fixedShown = std::move(fixedShown_);
    fixedShown_.clear();
    out.freeRects = std::exchange(freeRects_, {});
    freeGrab_ = {};
    out.soloShown = std::exchange(soloShown_, 0);
    soloMoves_.clear();
    fixedHeld_ = 0;
    tiles_.clear();
    restorePoints_.clear();
    maximizeOrigins_.clear();
    maximized_.clear();
    tiledMapped_.clear();
    glass_.clear();
    focusOrder_.clear();

    host.ownerSet(uid);  // the windows and layers follow as REMOVED / ADDED
    updateIdleInhibit();  // only the arriving account's inhibit counts

    if (auto it = userStates_.find(uid); it != userStates_.end()) {
        UserState &in = it->second;
        tiles_ = std::move(in.tiles);
        restorePoints_ = std::move(in.restorePoints);
        maximizeOrigins_ = std::move(in.maximizeOrigins);
        maximized_ = std::move(in.maximized);
        tiledMapped_ = std::move(in.tiledMapped);
        glass_ = std::move(in.glass);
        focusOrder_ = std::move(in.focusOrder);
        fixedShown_ = std::move(in.fixedShown);
        soloShown_ = in.soloShown;
        freeRects_ = std::move(in.freeRects);
        userStates_.erase(it);
        if (const Window *w = world.focused()) switcherPromote(w->id);
    }
    loadShellLayout();
    loadWorkspaceAssignments();
    applyReservedArea();
    // The compositor looking the way their shell said.
    replaySettings(uid);
    sentOverview_ = -1;
    sentActive_ = sentCount_ = -1;
    windowsChanged();
    // Their shell heard nothing while away: it asks for everything again.
    for (auto &[conn, c] : clients_)
        if (c.uid == uid) host.sendLine(conn, "EVENT:RESYNC");
    broadcast("EVENT:USERS " + usersJson());
    updateAudioFocus();
    // The Skia UI follows: the arriving account's files (its agent's mirror), else parked for
    // its shell's own bars (roles/account_agent.cpp accountUiSwitch).
    accountUiSwitch();
    timersInit();     // the settings timers of the account now on screen (its own settingsd)
    uiUserBusFollow();  // its media players (its session bus)
    greeterEnsure();  // back to nobody: the greeter
    host.info("user switch: uid " + std::to_string(leaving) + " -> " + std::to_string(uid));
}

void Interface::requestLogout(const std::string &name) {
    const uint32_t primary = primaryUid();
    if (name == userName(primary)) return;
    refreshUsers();
    auto it = std::find_if(users_.begin(), users_.end(), [&](const UserInfo &u) { return u.name == name; });
    if (it == users_.end()) return;
    const uint32_t uid = it->uid;
    // Back to the primary account first: nobody is left looking at a
    // session that's going away. Without remember, behind their lock.
    if (ownerUid() == uid) {
        if (testSeam() || sw_.lock || lockProcess_ || greeterMode()) completeSwitch(primary);
        else startSwitchLock(userName(primary), primary, !rememberUsers_);
    }
    helperAsync(HelperJob::Logout, uid, name);
    // The helper removes the sockets' paths; a later START makes new ones.
    userWayland_.erase(uid);
    userTokens_.erase(uid);
    userSettings_.erase(uid);
    userStates_.erase(uid);
}

// The helper's slow requests run on a thread (only this thread may call
// the host); a timer picks the answer up.
void Interface::helperAsync(HelperJob::Kind kind, uint32_t uid, const std::string &name) {
    if (helperThread_.joinable()) {
        if (!helperJob_ || !helperJob_->done.load()) {
            host.error("user switch: the helper is still busy");
            if (kind == HelperJob::Start) switchSocketsReady(false);
            return;
        }
        helperThread_.join();
    }
    auto job = std::make_shared<HelperJob>();
    job->kind = kind;
    job->uid = uid;
    job->name = name;
    if (const auto t = userTokens_.find(uid); t != userTokens_.end()) job->token = t->second;
    helperJob_ = job;
    helperThread_ = std::thread([job]() {
        std::vector<std::string> lines;
        const std::string req = (job->kind == HelperJob::Start ? "START " + job->name + " " + job->token : "LOGOUT " + job->name);
        job->ok = helperCall(req, lines, job->kind == HelperJob::Start ? &job->fds : nullptr, kStartTimeoutMs);
        job->answer = lines.empty() ? "no answer from myshell-userswitchd" : lines[0];
        job->done.store(true);
    });
    helperPoll_ = host.timerStart(50, false);
}

void Interface::helperPollTick() {
    auto job = helperJob_;
    if (!job) return;
    if (!job->done.load()) {
        helperPoll_ = host.timerStart(50, false);
        return;
    }
    if (helperThread_.joinable()) helperThread_.join();
    helperJob_.reset();
    if (job->kind == HelperJob::Logout) {
        if (!job->ok) host.error("user switch: LOGOUT " + job->name + ": " + job->answer);
        broadcast("EVENT:USERS " + usersJson());
        return;
    }
    // START: the Wayland socket, then their myshell-wm.sock.
    bool ok = job->ok && !job->fds.empty() && host.waylandListenFd(job->fds[0]);
    if (!ok) {
        host.error("user switch: START " + job->name + ": " + job->answer);
        for (size_t i = job->ok ? 1 : 0; i < job->fds.size(); ++i) ::close(job->fds[i]);
    } else {
        userWayland_.insert(job->uid);
        if (job->fds.size() > 1) {
            if (ms_handle l = host.socketListenFd(job->fds[1])) userSockets_[job->uid] = l;
        }
        for (size_t i = 2; i < job->fds.size(); ++i) ::close(job->fds[i]);
        host.info("user switch: accepting uid " + std::to_string(job->uid) + "'s clients");
    }
    if (sw_.uid == job->uid) switchSocketsReady(ok);
}

// Every account plays through the primary account's audio server; the
// primary's myshell-audio-focus (system/userswitch/) mutes the ones not on
// screen, told who is by this file. Started on the first switch away.
void Interface::updateAudioFocus() {
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime) return;
    const std::string dir = std::string(runtime) + "/myshell";
    ::mkdir(dir.c_str(), 0700);
    std::string users = userName(primaryUid());
    for (const auto &u : users_) users += " " + u.name;
    const std::string path = dir + "/audio-focus", tmp = path + ".tmp";
    if (std::ofstream out(tmp, std::ios::trunc); out) out << "active=" << userName(ownerUid()) << "\nusers=" << users << "\n";
    std::rename(tmp.c_str(), path.c_str());
    if (!audioFocusStarted_ && muteBackground_ && ownerUid() != primaryUid() && ::access(STILLWATER_BINDIR "/myshell-audio-focus", X_OK) == 0) {
        audioFocusStarted_ = true;
        host.processSpawn("exec " STILLWATER_BINDIR "/myshell-audio-focus", "audio-focus");
    }
}

// ---- each account's settings ------------------------------------------------

uint32_t Interface::objectUid(ms_handle obj) const {
    auto it = objectUid_.find(obj);
    return it == objectUid_.end() ? primaryUid() : it->second;
}

// settings-v1, per account, one entry per key at the place of its latest
// setting (the original's applySetting): replayed whenever they come back.
void Interface::recordSetting(uint32_t uid, uint32_t opcode, const Args &a) {
    if (!settingKept(opcode)) return;
    SavedRequest r;
    r.opcode = opcode;
    for (uint32_t k = 0; k < a.n; ++k) {
        r.args.push_back(a.a[k]);
        r.data.emplace_back(a.a[k].data ? std::string(a.a[k].data, a.a[k].len) : std::string());
    }
    std::string key = std::to_string(opcode);
    if (settingIsRule(opcode)) key = "rules:" + key + ":" + std::string(a.s(0));
    if (settingIsRuleReset(opcode)) key = "rules:reset";
    auto &list = userSettings_[uid];
    if (key == "rules:reset")
        list.erase(std::remove_if(list.begin(), list.end(), [](const auto &e) { return e.first.rfind("rules:", 0) == 0; }), list.end());
    list.erase(std::remove_if(list.begin(), list.end(), [&](const auto &e) { return e.first == key; }), list.end());
    list.emplace_back(key, std::move(r));
}

void Interface::replaySettings(uint32_t uid) {
    auto it = userSettings_.find(uid);
    if (it == userSettings_.end()) return;
    for (auto &[key, r] : it->second) {
        std::vector<ms_arg> args = r.args;
        for (size_t k = 0; k < args.size(); ++k)
            if (args[k].data) args[k].data = r.data[k].data();
        settingsRequest(0, r.opcode, Args{args.data(), static_cast<uint32_t>(args.size())});
    }
}

// ---- surviving a reload -------------------------------------------------------

void Interface::saveUsers(std::ostream &o) const {
    for (auto &[uid, l] : userSockets_) o << "user-socket\t" << uid << '\t' << l << '\n';
    for (uint32_t uid : userWayland_) o << "user-wayland\t" << uid << '\n';
    for (auto &[uid, t] : userTokens_) o << "user-token\t" << uid << '\t' << t << '\n';  // the stash stays in the core's memory
    if (audioFocusStarted_) o << "audio-focus\t1\n";
    for (auto &[uid, st] : userStates_)
        if (!st.fixedShown.empty()) {
            o << "user-fixed\t" << uid;
            for (uint32_t n : st.fixedShown) o << ' ' << n;
            o << '\n';
        }
    for (auto &[uid, st] : userStates_)
        if (st.soloShown) o << "user-solo\t" << uid << ' ' << st.soloShown << '\n';
    for (auto &[uid, st] : userStates_)
        for (auto &[ws, t] : st.tiles) {
            if (t.empty()) continue;
            o << "user-tiles\t" << uid << '\t' << ws << '\t';
            t.save(o);
            o << '\n';
        }
    for (auto &[uid, st] : userStates_)
        for (auto &[ws, t] : st.tiles)
            if (t.floats()) o << "user-free-ws\t" << uid << '\t' << ws << '\n';
}

bool Interface::loadUsers(const std::string &kind, std::istream &f) {
    if (kind == "user-socket") {
        uint32_t uid = 0;
        ms_handle l = 0;
        if (f >> uid >> l) userSockets_[uid] = l;
    } else if (kind == "user-wayland") {
        uint32_t uid = 0;
        if (f >> uid) userWayland_.insert(uid);
    } else if (kind == "user-token") {
        uint32_t uid = 0;
        std::string t;
        if (f >> uid >> t) userTokens_[uid] = t;
    } else if (kind == "audio-focus") {
        audioFocusStarted_ = true;
    } else if (kind == "user-fixed") {
        uint32_t uid = 0;
        if (f >> uid)
            for (uint32_t n; f >> n;) userStates_[uid].fixedShown.push_back(n);
    } else if (kind == "user-solo") {
        uint32_t uid = 0, n = 0;
        if (f >> uid >> n && n < kMaxWorkspaces) userStates_[uid].soloShown = n;
    } else if (kind == "user-free-ws") {  // (after its tiles)
        uint32_t uid = 0, ws = 0;
        if (f >> uid >> ws && ws < kMaxWorkspaces) userStates_[uid].tiles[ws].setFloats(true);
    } else if (kind == "user-tiles") {
        uint32_t uid = 0, ws = 0;
        TileTree d;
        if (f >> uid >> ws && d.load(f)) userStates_[uid].tiles[ws] = std::move(d);
    } else {
        return false;
    }
    return true;
}

}  // namespace stillwater::iface
