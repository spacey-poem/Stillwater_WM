// The power menu and the session end on the critical overlay (shell_ui/prompts/session_end.hpp draws it), in
// place of the shell's SessionManager + SessionEndOverlay.qml (told to stay shut:
// EVENT:SHELL_FLAG skia_session 1; the shell sends SESSION_MENU / SESSION_END <action> instead).
//
// The same flow the shell had:
//   menu -> confirm (30 s countdown, confirms by itself) -> closing (every app window asked to
//   close; 10 s) -> ending (the logout sound, then loginctl / systemctl)
//   closing -> blocked when an app didn't close in time: Cancel, Try again, <Verb> anyway
// A hung app (policy/heartbeat.cpp: the closes are pinged) can't answer: its row says so at once
// (a red exclamation on its icon) and its own hung card stays away while this is up.
// "<Verb> now" skips waiting on apps. Opening an app from the rows is gone: cancel, deal with it.
#include "interface.hpp"
#include "util/account.hpp"

#if defined(MYSHELL_HAVE_SKIA)

#include "shell_ui/prompts/session_end.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace stillwater::iface {

namespace {
constexpr int kConfirmSeconds = 30;
constexpr uint32_t kCloseTimeoutMs = 10000, kEndDelayMs = 800, kSoundCapMs = 3000;
constexpr int kSessionPriority = 80;  // over the hung cards and clients, under polkit (a reboot may ask)

int pendingUploads() {
    int files = 0;
    const std::filesystem::path base = std::filesystem::path(stillwater::account::cacheHome()) / "myshell/drive";
    std::error_code ec;
    for (const auto &d : std::filesystem::directory_iterator(base, ec)) {
        std::ifstream f(d.path() / "status.json");
        std::string s((std::istreambuf_iterator<char>(f)), {});
        const size_t k = s.find("\"files\"");
        if (k == std::string::npos) continue;
        const size_t c = s.find(':', k);
        if (c != std::string::npos) files += std::max(0, std::atoi(s.c_str() + c + 1));
    }
    return files;
}
}  // namespace

bool Interface::sessionActive() const { return se_.phase != "idle"; }
bool Interface::sessionHoldsHung() const { return se_.phase == "confirm" || se_.phase == "closing" || se_.phase == "blocked"; }

void Interface::sessionStop() {
    if (se_.phase == "idle" && !se_.card) return;
    for (ms_handle *t : {&se_.tick, &se_.closeTimeout, &se_.endDelay, &se_.soundCap})
        if (*t) host.timerCancel(*t), *t = 0;
    if (overlay_ && se_.card) overlay_->close(se_.card);
    se_.card = 0;
    se_.content.reset();
    se_.groups.clear();
    se_.sound = 0;
    se_.phase = "idle";
    hungCardsSync();  // the apps' own hung cards may come back
}

void Interface::sessionShow() {
    if (!overlay_) return;
    if (!se_.content) se_.content = std::make_unique<ui::SessionEndContent>(host, *gpu_, [this](const std::string &a) { sessionAction(a); });
    ui::SessionView v;
    v.phase = se_.phase;
    v.action = se_.action;
    v.countdown = se_.countdown;
    v.confirmSeconds = kConfirmSeconds;
    v.uploads = se_.uploads;
    v.canSwitch = canSwitchScreen();
    for (const auto &g : se_.groups)
        v.rows.push_back({g.key, g.name, g.appId, std::max<int>(1, int(g.live.size())), g.status, g.hung});
    const bool changed = !(v == se_.content->view());
    se_.content->setView(std::move(v));
    if (!se_.card) {
        se_.card = overlay_->show(se_.content.get(), ui::Backdrop::Translucent, 0.6f, kSessionPriority, true);
        return;
    }
    if (changed) overlay_->relayout(se_.card);
}

bool Interface::sessionMenu() {
    if (!overlay_) return false;
    if (se_.phase == "idle") {
        se_.phase = "menu";
        se_.uploads = pendingUploads();
        sessionShow();
    }
    return true;
}

// The power key: open the menu; again in the menu: shut down's confirm; again there: confirm.
bool Interface::sessionPowerKey() {
    if (!overlay_) return false;
    if (se_.phase == "idle") return sessionMenu();
    if (se_.phase == "menu") sessionRequest("shutdown");
    else if (se_.phase == "confirm" && se_.action == "shutdown") sessionConfirm();
    return true;
}

bool Interface::sessionRequest(const std::string &action) {
    if (!overlay_) return false;
    if (action != "logout" && action != "restart" && action != "shutdown") return false;
    if (se_.phase == "confirm") {
        se_.action = action;
        sessionShow();
        return true;
    }
    if (se_.phase != "idle" && se_.phase != "menu") return true;
    se_.action = action;
    se_.groups.clear();
    se_.countdown = kConfirmSeconds;
    se_.uploads = pendingUploads();
    se_.phase = "confirm";
    sessionSync();
    if (!se_.tick) se_.tick = host.timerStart(1000, true);
    hungCardsSync();  // their cards give way to this one
    sessionShow();
    return true;
}

void Interface::sessionAction(const std::string &a) {
    if (a == "cancel") return sessionCancel();
    if (a == "lock") {  // the menu's corner button
        if (se_.phase != "menu") return;
        sessionStop();
        lockSession(0);
        return;
    }
    if (a == "switch") {  // the login screen; the apps stay open
        if (se_.phase != "menu") return;
        sessionStop();
        if (canSwitchScreen()) switchScreen();
        return;
    }
    if (a == "confirm") return sessionConfirm();
    if (a == "now") return sessionNow();
    if (a == "retry") return sessionRetry();
    sessionRequest(a);  // a menu tile
}

void Interface::sessionCancel() {
    if (se_.phase == "idle" || se_.phase == "ending") return;
    host.info("session end: cancelled");
    sessionStop();
}

// The apps: every mapped app window but the shell's own (its components) and the core's.
void Interface::sessionSync() {
    std::set<uint32_t> components;
    for (auto &[name, c] : components_)
        if (c.pid) components.insert(c.pid);
    struct Seen {
        std::set<uint64_t> ids;
        std::string appId, title;
        bool hung = false;
    };
    std::map<std::string, Seen> current;
    std::vector<std::string> order;
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped() || w.pid <= 1 || w.pid == host.corePid() || components.count(w.pid)) continue;
        const std::string key = w.appId.empty() ? "pid:" + std::to_string(w.pid) : w.appId;
        auto [it, fresh] = current.try_emplace(key);
        if (fresh) {
            order.push_back(key);
            it->second.appId = w.appId;
            it->second.title = w.title;
        }
        it->second.ids.insert(id);
        if (windowHung(id)) it->second.hung = true;
    }

    if (se_.phase == "confirm") {
        std::vector<SessionGroup> next;
        for (const auto &g : se_.groups) {
            auto c = current.find(g.key);
            if (c == current.end()) continue;
            SessionGroup n = g;
            n.live = c->second.ids;
            n.hung = c->second.hung;
            next.push_back(std::move(n));
        }
        for (const std::string &key : order) {
            if (std::any_of(next.begin(), next.end(), [&](const SessionGroup &g) { return g.key == key; })) continue;
            const Seen &s = current[key];
            SessionGroup g;
            g.key = key;
            g.appId = s.appId;
            g.live = s.ids;
            g.hung = s.hung;
            g.status = "open";
            if (apps_ && !s.appId.empty())
                if (auto cat = apps_->get())
                    if (const svc::AppEntry *e = cat->findLoose(s.appId)) {
                        g.name = e->name;
                        g.appId = e->key();
                    }
            if (g.name.empty()) g.name = !s.title.empty() ? s.title : !s.appId.empty() ? s.appId : "Unknown app";
            next.push_back(std::move(g));
        }
        se_.groups = std::move(next);
        return;
    }
    if (se_.phase != "closing" && se_.phase != "blocked") return;
    for (auto &g : se_.groups) {
        if (g.status == "closed") continue;
        auto c = current.find(g.key);
        g.live = c == current.end() ? std::set<uint64_t>{} : c->second.ids;
        g.hung = c != current.end() && c->second.hung;
        bool unasked = false;
        for (uint64_t id : g.live) unasked = unasked || !g.asked.count(id);
        if (g.live.empty()) g.status = "closed";
        else if (g.hung) g.status = "failed";                                     // it can't answer the close
        else if (g.status == "failed" && se_.phase == "closing") g.status = "closing";  // back to life
        else if (unasked) g.status = "prompting";                                 // a window of its own: a save prompt
    }
    // blocked too: an app that answers late still lets the session end.
    const bool done = std::all_of(se_.groups.begin(), se_.groups.end(), [](const SessionGroup &g) { return g.status == "closed"; });
    if (done) {
        if (se_.closeTimeout) host.timerCancel(se_.closeTimeout), se_.closeTimeout = 0;
        se_.phase = "ending";
        se_.endDelay = host.timerStart(kEndDelayMs, false);
    }
}

void Interface::sessionSendClose(SessionGroup &g) {
    for (uint64_t id : g.live) {
        closeWindow(id);  // pinged from now on: a hung one shows at once
        g.asked.insert(id);
    }
}

void Interface::sessionConfirm() {
    if (se_.phase != "confirm") return;
    sessionSync();
    host.info("session end: " + se_.action + ", closing " + std::to_string(se_.groups.size()) + " app(s)");
    if (se_.groups.empty()) {
        se_.phase = "ending";
        se_.endDelay = host.timerStart(kEndDelayMs, false);
        sessionShow();
        return;
    }
    for (auto &g : se_.groups) {
        g.status = g.hung ? "failed" : "closing";
        sessionSendClose(g);
    }
    se_.phase = "closing";
    se_.closeTimeout = host.timerStart(kCloseTimeoutMs, false);
    sessionShow();
}

void Interface::sessionRetry() {
    if (se_.phase != "blocked") return;
    for (auto &g : se_.groups) {
        if (g.status != "failed") continue;
        g.status = "closing";
        sessionSendClose(g);
    }
    se_.phase = "closing";
    if (se_.closeTimeout) host.timerCancel(se_.closeTimeout);
    se_.closeTimeout = host.timerStart(kCloseTimeoutMs, false);
    sessionSync();
    sessionShow();
}

void Interface::sessionNow() {
    if (se_.phase == "idle" || se_.phase == "ending") return;
    for (ms_handle *t : {&se_.closeTimeout, &se_.endDelay})
        if (*t) host.timerCancel(*t), *t = 0;
    se_.phase = "ending";
    sessionShow();
    sessionExecute();
}

// The logout sound first (logind ends everything in the session, the player too), at most 3 s.
void Interface::sessionExecute() {
    if (se_.sound || se_.soundCap) return;  // on its way
    host.info("session end: " + se_.action);
    se_.sound = host.processSpawn("exec canberra-gtk-play -i desktop-logout 2>/dev/null", "session-sound");
    se_.soundCap = host.timerStart(kSoundCapMs, false);
}

void Interface::sessionRunCommand() {
    if (se_.soundCap) host.timerCancel(se_.soundCap), se_.soundCap = 0;
    se_.sound = 0;
    if (se_.phase != "ending") return;
    // A switched-to account's session isn't logind's to end from here: the helper's.
    if (se_.action == "logout" && ownerUid() != primaryUid()) {
        requestLogout(userName(ownerUid()));
        sessionStop();
        return;
    }
    std::string cmd;
    const char *custom = std::getenv("MYSHELL_SESSION_END_COMMAND");  // tests: never the real thing
    if (!se_.dryRun.empty()) cmd = se_.dryRun + " " + se_.action;
    else if (custom && *custom) cmd = std::string(custom) + " " + se_.action;
    else if (se_.action == "logout") cmd = "exec loginctl terminate-session \"$XDG_SESSION_ID\"";
    else if (se_.action == "restart") cmd = "exec systemctl reboot";
    else cmd = "exec systemctl poweroff";
    se_.command = host.processSpawn(cmd, "session-end");
    if (!se_.command) {
        host.error("session end: couldn't run " + cmd);
        sessionStop();
    }
}

bool Interface::sessionTimer(ms_handle t) {
    if (!t) return false;
    if (t == se_.tick) {
        if (se_.phase == "confirm") {
            se_.countdown = std::max(0, se_.countdown - 1);
            sessionSync();
            if (se_.countdown == 0) sessionConfirm();
        } else {
            sessionSync();
        }
        se_.uploads = pendingUploads();
        if (se_.phase != "idle") sessionShow();
        return true;
    }
    if (t == se_.closeTimeout) {
        se_.closeTimeout = 0;
        if (se_.phase != "closing") return true;
        for (auto &g : se_.groups)
            if (g.status == "closing") g.status = "failed";
        se_.phase = "blocked";
        sessionShow();
        return true;
    }
    if (t == se_.endDelay) {
        se_.endDelay = 0;
        if (se_.phase == "ending") {
            sessionShow();
            sessionExecute();
        }
        return true;
    }
    if (t == se_.soundCap) {
        se_.soundCap = 0;
        sessionRunCommand();
        return true;
    }
    return false;
}

bool Interface::sessionProcessExit(ms_handle p, int32_t status) {
    if (!p) return false;
    if (p == se_.sound) {
        sessionRunCommand();
        return true;
    }
    if (p == se_.command) {
        se_.command = 0;
        // On success logind / systemd takes the session down. A failure (no logind session in a
        // nested run, polkit said no): back to idle, not stuck on "Logging out…".
        if (status != 0) {
            host.error("session end: " + se_.action + " failed (" + std::to_string(status) + ")");
            sessionStop();
        }
        return true;
    }
    return false;
}

// SESSION_MENU, SESSION_END <action> (the shell's power entries) and msg plugin session.
std::string Interface::sessionMsg(std::string_view arg) {
    if (!overlay_) return "no critical overlay (the Skia bar is off)";
    std::string a(arg);
    if (a.rfind("dryrun ", 0) == 0) se_.dryRun = a.substr(7);  // the end command instead of loginctl / systemctl
    else if (a == "menu") sessionMenu();
    else if (a == "power") sessionPowerKey();
    else if (a.rfind("request ", 0) == 0) sessionRequest(a.substr(8));
    else if (!a.empty() && a != "state") sessionAction(a);
    std::string o = "session: " + se_.phase + " " + se_.action + " countdown " + std::to_string(se_.countdown);
    for (const auto &g : se_.groups) o += "\n  " + g.key + " " + g.status + (g.hung ? " hung" : "") + " windows " + std::to_string(g.live.size());
    return o;
}

// The accounts quick action (the shell's usersMenu): every account user switching can reach,
// the one on screen marked; a pick switches (through myshell-lock, roles/user_switch.cpp).
bool Interface::accountsMenu() {
    if (!overlay_) return false;
    if (accountsCard_) {  // asked again: the card is already up
        overlay_->reveal(accountsCard_);
        return true;
    }
    refreshUsers();
    const uint32_t primary = primaryUid(), owner = ownerUid();
    ui::NoticeSpec spec;
    spec.icon = "switch_account";
    spec.title = "Switch account";
    auto row = [&](const std::string &name, uint32_t uid, const std::string &display, bool unlocked) {
        ui::NoticeItem it;
        it.id = name;
        it.text = display.empty() ? name : display;
        it.subtitle = uid == owner ? "On screen" : unlocked || uid == primary ? "Signed in" : "Signed out";
        it.icon = uid == owner ? "account_circle" : "person";
        spec.items.push_back(std::move(it));
    };
    row(userName(primary), primary, userDisplay(primary), true);
    for (const auto &u : users_) row(u.name, u.uid, u.display, u.unlocked);
    if (users_.empty())
        spec.body = "No other account can be switched to here (myshell-userswitchd, /etc/myshell/user-switch.conf).";
    accountsContent_ = std::make_shared<ui::NoticeContent>(std::move(spec), [this](const std::string &a) { accountsPick(a); });
    accountsCard_ = overlay_->show(accountsContent_.get(), ui::Backdrop::Transparent, 0.f, ui::CriticalOverlay::kPriorityDefault, false);
    return true;
}

// May run inside the card's own callback: what's needed is copied before the card goes.
void Interface::accountsPick(std::string action) {
    if (action == "hide") {
        if (overlay_) overlay_->hideNonModal();
        return;
    }
    const std::vector<std::string> picked = accountsContent_ ? accountsContent_->picked() : std::vector<std::string>{};
    if (overlay_ && accountsCard_) overlay_->close(accountsCard_);
    accountsCard_ = 0;
    if (action == "select" && !picked.empty()) requestSwitch(picked.front());
}

}  // namespace stillwater::iface

#else

namespace stillwater::iface {
bool Interface::sessionActive() const { return false; }
bool Interface::sessionHoldsHung() const { return false; }
void Interface::sessionStop() {}
bool Interface::sessionMenu() { return false; }
bool Interface::accountsMenu() { return false; }
void Interface::accountsPick(std::string) {}
bool Interface::sessionPowerKey() { return false; }
bool Interface::sessionRequest(const std::string &) { return false; }
bool Interface::sessionTimer(ms_handle) { return false; }
bool Interface::sessionProcessExit(ms_handle, int32_t) { return false; }
std::string Interface::sessionMsg(std::string_view) { return "no Skia in this build"; }
}  // namespace stillwater::iface

#endif
