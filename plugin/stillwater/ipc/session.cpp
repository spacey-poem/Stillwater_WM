// The session commands of myshell-wm.sock (the original's ipc_server.cpp):
//  - LOCK: the core has no lock screen of its own (it speaks
//    ext-session-lock), so a locker is started: myshell-lock --daemonize
//    (tools/lock/; swaylock -f -c 11111b if it isn't installed;
//    MYSHELL_LOCK_COMMAND overrides). It returns once the lock is on
//    screen, which is when the asker gets "LOCKED". A second LOCK while one
//    is starting just waits for it; one while a user switch prompt is up
//    makes that prompt the lock (LOCK_REAL).
//  - the lock PIN (GET/SET/CLEAR_LOCK_PIN): myshell-lock's file
//    (tools/lock/pin.cpp), the session account's only. SET_LOCK_PIN <pin>
//    <password...>: the password checked with PAM first, on a thread.
//  - KILL_APPS <except pid> (the rescue window): every app window's process
//    SIGKILLed, a scoped app's whole app-*.scope through systemd; the shell's
//    supervised components are spared.
//  - QUIT_COMPOSITOR (logout without logind), SET_SCALE, FLUSH_USAGE (settles
//    and flushes policy/usage.cpp), DUMP_SCENE (the plugin's view).
// SWITCH_USER / LOGOUT_USER: roles/user_switch.cpp.

#include "interface.hpp"
#include <vector>
#include <pwd.h>
#include <grp.h>
#include "pin.hpp"
#include "services/launcher.hpp"

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <unistd.h>

namespace stillwater::iface {


// myshell-lock (tools/lock/): the switch prompt (MYSHELL_LOCK_BIN overrides
// where it is).
std::string Interface::lockCommand() const {
    const char *bin = std::getenv("MYSHELL_LOCK_BIN");
    return bin && *bin ? bin : "stillwater-lock";
}

bool Interface::haveLock() const {
    const std::string bin = lockCommand();
    if (bin.find('/') != std::string::npos) return ::access(bin.c_str(), X_OK) == 0;
    const char *path = std::getenv("PATH");
    std::istringstream dirs(path ? path : "");
    std::string dir;
    while (std::getline(dirs, dir, ':'))
        if (!dir.empty() && ::access((dir + "/" + bin).c_str(), X_OK) == 0) return true;
    return false;
}

bool Interface::greeterMode() const {
    const char *g = std::getenv("MYSHELL_GREETER");
    return g && *g && std::string(g) != "0";
}

// Nobody on screen: the lock, as the greeter, unless one is up or on its way. Called each
// second (the desktop's poll) and after a switch, so a lock that died comes back.
void Interface::greeterEnsure() {
    if (!greeterMode() || ownerUid() != primaryUid() || sw_.lock || lockProcess_) return;
    for (const auto &[c, cl] : clients_)
        if (cl.role == "lock") return;
    const int64_t now = static_cast<int64_t>(host.timeMs());
    if (greeterSpawnMs_ && now - greeterSpawnMs_ < 3000) return;  // one try in 3 s
    greeterSpawnMs_ = now;
    host.info("greeter: nobody on screen, the lock is up as the greeter");
    lockSession(0);
}

void Interface::lockSession(ms_handle conn) {
    // The greeter is already the lock: nothing more to lock.
    if (greeterMode() && ownerUid() == primaryUid() && !sw_.lock) {
        bool up = lockProcess_ != 0;
        for (const auto &[c, cl] : clients_) up = up || cl.role == "lock";
        if (up) {
            if (clients_.count(conn)) reply(conn, "LOCKED");
            return;
        }
    }
    if (sw_.lock) {  // a switch prompt is up: it's the lock now
        const uint32_t pid = host.processPid(sw_.lock);
        for (auto &[c, cl] : clients_)
            if (pid && cl.pid == pid) host.sendLine(c, "LOCK_REAL");
        if (clients_.count(conn)) reply(conn, "LOCKED");
        return;
    }
    lockWaiters_.insert(conn);
    if (lockProcess_) return;  // already on its way
    const char *custom = std::getenv("MYSHELL_LOCK_COMMAND");
    if (greeterMode()) {
        // Only myshell-lock knows not to unlock into this account: never swaylock or a custom one.
        if (!haveLock()) {
            host.error("greeter: myshell-lock is missing, nobody can sign in");
            lockWaiters_.clear();
            return;
        }
        lockProcess_ = host.processSpawn("exec " + lockCommand() + " --daemonize --greeter", "lock");
        if (!lockProcess_) {
            host.error("greeter: couldn't start myshell-lock");
            lockWaiters_.clear();
        }
        return;
    }
    const std::string cmd = custom && *custom ? std::string(custom)
                            : haveLock()      ? "exec " + lockCommand() + " --daemonize"
                                              : std::string("swaylock -f -c 11111b");
    lockProcess_ = host.processSpawn(cmd, "lock");
    if (!lockProcess_) {
        host.error("lock: couldn't start the locker");
        lockWaiters_.clear();
    }
}

// The locker's first process ended: with -f, the lock is up (status 0).
bool Interface::lockProcessExit(ms_handle process, int32_t status) {
    if (process != lockProcess_) return false;
    lockProcess_ = 0;
    if (status != 0) host.error("lock: the locker exited with " + std::to_string(status));
    for (ms_handle c : lockWaiters_)
        if (clients_.count(c) && status == 0) host.sendLine(c, "LOCKED");
    lockWaiters_.clear();
    return true;
}

void Interface::killApps(uint32_t except) {
    std::set<uint32_t> pids;
    std::set<uint32_t> components;
    for (auto &[name, c] : components_)
        if (c.pid) components.insert(c.pid);
    for (auto &[id, w] : world.windows) {
        if (w.pid <= 1 || w.pid == static_cast<uint32_t>(getpid()) || w.pid == except || components.count(w.pid)) continue;
        pids.insert(w.pid);
    }
    std::set<std::string> scopes;
    for (uint32_t pid : pids) {
        const std::string scope = svc::launcher::appScopeOf(pid);
        host.info("rescue: killing pid " + std::to_string(pid) + (scope.empty() ? "" : " via " + scope));
        if (scope.empty()) ::kill(static_cast<pid_t>(pid), SIGKILL);
        else scopes.insert(scope);
    }
    for (const std::string &s : scopes) host.spawn("systemctl --user kill --signal=SIGKILL '" + s + "'");
}

// The display scale with the rest of the core's live tuning (set whole).
void Interface::setScale(float scale) {
    scale = std::clamp(scale, 1.f, 2.f);
    std::ostringstream j;
    j << R"({"type":"set_tuning","tuning":{"bloom_strength":)" << look_.rim.bloom_strength << R"(,"bloom_back":)" << look_.rim.bloom_back
      << R"(,"bloom_px":)" << look_.rim.bloom_px << R"(,"bloom_tail":)" << look_.rim.bloom_tail
      << R"(,"bloom_reflect":)" << look_.rim.bloom_reflect << R"(,"bloom_all_sides":)" << (look_.rim.bloom_all_sides ? "true" : "false")
      << R"(,"glass_windows":false,"window_opacity":1,"scale":)" << scale << "}}";
    host.request(j.str());
    std::ostringstream e;
    e << "EVENT:DISPLAY_SCALE " << scale;
    broadcast(e.str());
}

std::string Interface::sceneText() const {
    std::ostringstream o;
    o << "EVENT:SCENE windows:";
    for (auto &[id, w] : world.windows)
        if (w.mapped()) o << ' ' << id << '@' << w.workspace << (w.floating() ? "f" : "") << (w.minimized() ? "m" : "");
    o << " ; layers:";
    for (auto &[h, l] : world.layers) o << ' ' << l.nameSpace << '/' << l.layer;
    return o.str();
}

}  // namespace stillwater::iface

namespace stillwater::iface {

// CAPTURE_WINDOW [id]: one window's own content (id 0 or none: the focused
// one) for the shell's screenshot editor, as a memfd with the line
// "CAPTURE <id> <w> <h> <stride> <format> <scale> <app id or ?>";
// CAPTURE_ERROR <id> if there's nothing (the editor then takes the screen).
void Interface::captureWindow(ms_handle conn, uint64_t id) {
    const Window *w = nullptr;
    if (id) {
        auto it = world.windows.find(id);
        if (it != world.windows.end()) w = &it->second;
    } else {
        w = world.focused();
    }
    ms_capture cap{};
    if (!w || !w->mapped() || !host.surfaceCapture(w->surface, cap)) {
        reply(conn, "CAPTURE_ERROR " + std::to_string(id));
        return;
    }
    std::string appId = w->appId.empty() ? "?" : w->appId;
    for (char &c : appId)
        if (std::isspace(static_cast<unsigned char>(c))) c = '_';
    std::ostringstream o;
    o << "CAPTURE " << w->id << ' ' << cap.width << ' ' << cap.height << ' ' << cap.stride << ' ' << cap.format << ' ' << cap.scale << ' ' << appId;
    host.sendLineWithFd(conn, o.str(), cap.fd);
    ::close(cap.fd);
}

// ---- the lock PIN ------------------------------------------------------------

// ---- sign-in: autologin, back to GDM ------------------------------------------

namespace {
// Whether `uid` is an administrator (wheel, or sudo where that is the group).
bool isAdmin(uint32_t uid) {
    const passwd *pw = ::getpwuid(uid);
    if (!pw) return false;
    int n = 64;
    std::vector<gid_t> groups(static_cast<size_t>(n));
    if (::getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &n) < 0) {
        groups.resize(size_t(n));
        if (::getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &n) < 0) return false;
    }
    for (int i = 0; i < n; ++i)
        if (const group *g = ::getgrgid(groups[size_t(i)]); g && (std::string(g->gr_name) == "wheel" || std::string(g->gr_name) == "sudo"))
            return true;
    return false;
}
}  // namespace

void Interface::signInCommand(ms_handle conn, const std::string &cmd, const std::string &rest) {
    const uint32_t from = clients_.count(conn) ? clients_[conn].uid : primaryUid();
    auto state = [&] {
        std::vector<std::string> lines;
        int on = -1;  // -1: not available (not the compositor's own account, or no helper)
        // From either way in: the compositor's own account (the greeter) or a person's own login.
        if (helperCall("AUTOLOGIN ?", lines, nullptr, 3000) && !lines.empty() && lines[0].rfind("OK ", 0) == 0)
            on = lines[0].substr(3) == "on" ? 1 : 0;
        reply(conn, "EVENT:AUTOLOGIN " + std::to_string(on) + " " + (isAdmin(from) ? "admin" : "user") + (greeterMode() ? " greeter" : " own"));
    };
    if (cmd == "GET_AUTOLOGIN") return state();
    // POWER suspend|reboot|off: the greeter's power menu. Through the helper (root): with people
    // signed in behind the greeter, logind would ask polkit for an administrator ("other users
    // are logged in"), and nobody is there to answer. Only the compositor's own account asks
    // (the greeter runs as it); a person's own session menu powers off as them.
    if (cmd == "POWER") {
        if (!greeterMode() || from != primaryUid() || (rest != "suspend" && rest != "reboot" && rest != "off"))
            return reply(conn, "EVENT:POWER denied");
        std::vector<std::string> lines;
        const bool ok = helperCall("POWER " + rest, lines, nullptr, 5000) && !lines.empty() && lines[0] == "OK";
        host.info("greeter: power " + rest + (ok ? "" : " failed"));
        if (!ok) host.spawn(rest == "suspend" ? "exec systemctl suspend" : rest == "reboot" ? "exec systemctl reboot" : "exec systemctl poweroff");
        return reply(conn, std::string("EVENT:POWER ") + (ok ? "ok" : "fallback"));
    }
    if (cmd == "SET_AUTOLOGIN") {
        if (!isAdmin(from)) return reply(conn, "EVENT:AUTOLOGIN_RESULT denied");
        std::vector<std::string> lines;
        const bool on = rest == "1" || rest == "on";
        const bool ok = helperCall(std::string("AUTOLOGIN ") + (on ? "on" : "off"), lines, nullptr, 5000) && !lines.empty() && lines[0] == "OK";
        host.info(std::string("sign-in: autologin ") + (on ? "on" : "off") + (ok ? "" : " failed") + " (asked by uid " + std::to_string(from) + ")");
        reply(conn, std::string("EVENT:AUTOLOGIN_RESULT ") + (ok ? "ok" : "failed"));
        return state();
    }
    // RETURN_TO_GDM: the compositor's session ends and GDM shows its own screen (it doesn't log
    // in automatically a second time). People's sessions stay signed in, their windows close.
    if (!greeterMode()) return reply(conn, "EVENT:RETURN_TO_GDM unavailable");
    if (!onScreen(conn)) return reply(conn, "EVENT:RETURN_TO_GDM denied");
    const char *sid = std::getenv("XDG_SESSION_ID");
    if (!sid || !*sid) return reply(conn, "EVENT:RETURN_TO_GDM failed");
    host.info("sign-in: back to GDM (asked by uid " + std::to_string(from) + ")");
    reply(conn, "EVENT:RETURN_TO_GDM ok");
    if (std::string(sid).find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
        return;  // a session id is a plain word; anything else isn't given to a shell
    host.spawn(std::string("sleep 0.5; exec loginctl terminate-session ") + sid);
}

// A person's PIN (phase 7) is in their own home, which the plugin reaches through their mirror:
// written there, their agent puts it in their home. The session account's is its own file.
std::string Interface::lockPinFile(ms_handle conn) const {
    auto c = clients_.find(conn);
    if (c == clients_.end() || c->second.uid == primaryUid()) return "";
    auto a = agents_.find(c->second.uid);
    if (a == agents_.end() || !a->second.ready) return "-";  // no mirror: nowhere to keep it
    return a->second.home + "/.config/myshell/lock-pin";
}

void Interface::lockPinCommand(ms_handle conn, const std::string &cmd, const std::string &rest) {
    const std::string file = lockPinFile(conn);
    auto isSet = [file] { return file.empty() ? lockpin::isSet() : lockpin::isSetAt(file); };
    auto result = [&](const std::string &r) {
        reply(conn, "EVENT:LOCK_PIN_RESULT " + r);
        if (file.empty()) broadcast(std::string("EVENT:LOCK_PIN ") + (isSet() ? "1" : "0"));
        else reply(conn, std::string("EVENT:LOCK_PIN ") + (isSet() ? "1" : "0"));
    };
    if (file == "-") return result("invalid");
    if (cmd == "CLEAR_LOCK_PIN") return result((file.empty() ? lockpin::clear() : lockpin::clearAt(file)) ? "cleared" : "failed");
    if (pinThread_.joinable() && !(pinJob_ && pinJob_->done.load())) return result("busy");
    if (pinThread_.joinable()) pinThread_.join();
    std::string pin = rest.substr(0, rest.find(' '));
    std::string password = rest.find(' ') == std::string::npos ? "" : rest.substr(rest.find(' ') + 1);
    if (!lockpin::valid(pin) || password.empty()) {
        explicit_bzero(password.data(), password.size());
        return result("invalid");
    }
    auto job = std::make_shared<PinJob>();
    job->conn = conn;
    pinJob_ = job;
    // Another account's password is checked by the switch helper (its session is open, so
    // UNLOCK only authenticates); the session account's by PAM here.
    const std::string user = file.empty() ? std::string() : userName(clients_[conn].uid);
    pinThread_ = std::thread([job, file, user, pin = std::move(pin), password = std::move(password)]() mutable {
        bool ok = false;
        if (file.empty()) {
            ok = lockpin::checkOwnPassword(password);
        } else {
            std::vector<std::string> lines;
            ok = helperCall("UNLOCK " + user + " " + password, lines, nullptr, 10000) && !lines.empty() && lines[0].rfind("OK", 0) == 0;
        }
        job->result = !ok ? "wrong_password" : (file.empty() ? lockpin::store(pin) : lockpin::storeAt(pin, file)) ? "set" : "failed";
        explicit_bzero(password.data(), password.size());
        explicit_bzero(pin.data(), pin.size());
        job->done.store(true);
    });
    pinPoll_ = host.timerStart(50, false);
}

bool Interface::lockPinTimer(ms_handle t) {
    if (!t || t != pinPoll_) return false;
    pinPoll_ = 0;
    if (!pinJob_ || !pinJob_->done.load()) {
        pinPoll_ = host.timerStart(50, false);
        return true;
    }
    pinThread_.join();
    auto job = std::move(pinJob_);
    if (clients_.count(job->conn)) {
        reply(job->conn, "EVENT:LOCK_PIN_RESULT " + job->result);
        const std::string file = lockPinFile(job->conn);
        if (!file.empty() && file != "-") {
            reply(job->conn, std::string("EVENT:LOCK_PIN ") + (lockpin::isSetAt(file) ? "1" : "0"));
            return true;
        }
    }
    broadcast(std::string("EVENT:LOCK_PIN ") + (lockpin::isSet() ? "1" : "0"));
    return true;
}

}  // namespace stillwater::iface
