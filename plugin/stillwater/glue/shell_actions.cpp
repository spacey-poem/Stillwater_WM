// What the Skia bar, dock, start panel, control sheet and menu pill ask for,
// done here (step 1 of leaving telemetry-service: the round trips cut).
//
// They used to tell the shell (EVENT:SHELL_OPEN <what> <arg>) and the shell's
// DesktopShell.qml / TopBar.qml carried it out, often by sending a command
// straight back (the dock's minimize, close, force quit). shellOpen() is the
// one door now: what the plugin can do is done here; the rest still goes to
// the shell, unchanged:
//
//   here     launch, action, details, pin, quick (the launcher: services/launcher.hpp)
//            dock minimize|restore|maximize|close|forcequit|new|launchpin|pinned|placement|widgets
//            settings <page>          the Skia Settings app (myshell-settings)
//            qa run|hold|pin <action> the quick actions the plugin has (below)
//            click|hold pin:|home|win:|min:|sc:|quick:, status:overlay (the overlay's hidden cards)
//            qa accounts (a card of accounts), status:health|privacy clicks; with no shell,
//            status: holds, right clicks and scrolls (the control sheet's tab; volume and
//            brightness in the keys' steps)
//   shell    qa hold settings (the old QML Settings), status: holds and scrolls while a
//            shell runs (its status strip, the OSD's curves), right clicks the plugin has no
//            menu for, close panels, scratch (while it keeps the pages), osd
//
// A quick action whose Skia tool is off (its EVENT:SHELL_FLAG not said) goes to
// the shell too, as before.
#include "interface.hpp"

#include "services/launcher.hpp"
#include "util/config.hpp"
#include "util/qsettings_ini.hpp"

#include "parts/keep_apps.hpp"
#include <algorithm>
#include <fstream>
#include <sstream>

#ifdef MYSHELL_HAVE_SKIA
#include "services/apps.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"

#include <ctime>
#endif

namespace stillwater::iface {

namespace launcher = svc::launcher;

void Interface::shellOpen(const std::string &what, const std::string &arg) {
    if (shellOpenHere(what, arg)) return;
    broadcast("EVENT:SHELL_OPEN " + what + (arg.empty() ? "" : " " + arg));
}

#ifdef MYSHELL_HAVE_SKIA

namespace {
std::vector<std::string> words(const std::string &s) {
    std::istringstream in(s);
    std::vector<std::string> out;
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}
uint64_t toId(const std::string &s) {
    try {
        return std::stoull(s);
    } catch (...) {
        return 0;
    }
}
}  // namespace

bool Interface::shellOpenHere(const std::string &what, const std::string &arg) {
    const std::vector<std::string> a = words(arg);
    auto at = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };
    const std::string key = at(0);

    if (what == "launch") {
        launchApp(key, at(1));
        return true;
    }
    if (what == "action") {
        launchAppAction(key, at(1));
        return true;
    }
    if (what == "details") {
        showAppDetails(key);
        return true;
    }
    if (what == "pin") {
        if (launcher::setPinned(key, !launcher::isPinned(key))) launcherSettingsChanged();
        return true;
    }
    if (what == "quick") {
        if (at(1) == "remove" ? launcher::removeQuickPin(key) : launcher::addQuickPin(key)) launcherSettingsChanged();
        return true;
    }
    if (what == "settings") {
        openSettingsApp(key);
        return true;
    }
    if (what == "dock") {
        const std::string id = at(1);
        const uint64_t win = toId(id);
        if (key == "minimize") host.setMinimized(win, true);
        else if (key == "restore") host.activate(win);
        else if (key == "maximize") {
            auto it = world.windows.find(win);
            host.setMaximized(win, it == world.windows.end() || !it->second.maximized());
        } else if (key == "close") closeWindow(win);
        else if (key == "forcequit") forceQuitWindow(win);
        else if (key == "float") {  // roles/float_containers.cpp: into a floating container, or back out
            if (!containerOut(win)) containerIn(win);
        }
        else if (key == "capturehide") captureHideWindow(win, at(2) == "on");
        else if (key == "new") launchApp(id, "", true);
        else if (key == "launchpin") launchApp(id, launcher::pinPlacement(id));
        else if (key == "pinned") {
            if (launcher::setPinned(id, at(2) == "on")) launcherSettingsChanged();
        } else if (key == "placement") {
            if (launcher::setPinPlacement(id, at(2) == "none" ? "" : at(2))) launcherSettingsChanged();
        } else if (key == "widgets") {
            if (launcher::setShowWidgets(id == "on")) launcherSettingsChanged();
        } else return false;
        return true;
    }
    if (what == "qa") {
        // The control sheet's shortcuts: run | hold | pin <action>.
        if (key == "pin") {
            if (launcher::toggleBarAction(storedPin(at(1)))) launcherSettingsChanged();
            return true;
        }
        return (key == "run" || key == "hold") && runQuickAction(at(1), key == "hold", shortcutKey(at(1)));
    }
    if (what == "click" || what == "hold") {
        // The bar's keys the glue didn't take itself (ui/topbar_glue.cpp skiaBarButton).
        const bool held = what == "hold";
        const std::string button = at(1);
        const bool left = !held && button != "right" && button != "middle";
        const bool right = !held && button == "right";
        // A quick action pinned to the bar: TopBar/quickPins[n]; a shortcut: sc:<action>.
        std::string action;
        if (key.rfind("quick:", 0) == 0) {
            const auto pins = shownBarActions();  // the keys count the icons shown
            const uint64_t n = toId(key.substr(6));
            if (key.size() > 6 && n < pins.size()) action = pins[n];
            if (action.empty()) return true;  // a stale index: nothing to do
        } else if (key.rfind("sc:", 0) == 0) {
            action = key.substr(3);
        }
        // A right click does what a long press does.
        if (!action.empty()) return (left || held || right) && runQuickAction(action, held || right, key);
        if (key == "status:overlay") {  // the critical overlay's hidden cards: back on the screen
            if (left) overlayReveal();
            return true;
        }
        if (key.rfind("status:", 0) == 0) return statusKey(key, left, held, right);
        if (!left) return false;  // a right click or hold the plugin has no menu for: the shell's
        if (key.rfind("pin:", 0) == 0) {
            const std::string pin = pinDesktopId(key.substr(4));
            launchApp(pin, launcher::pinPlacement(pin));
            return true;
        }
        if (key == "home") {
            host.activateWorkspace(0);
            return true;
        }
        if (key == "arrange") {  // full UI mode: the workspace in view the other way
            layoutToggle();
            return true;
        }
        if (key.rfind("win:", 0) == 0 || key.rfind("min:", 0) == 0) {
            host.activate(toId(key.substr(4)));
            return true;
        }
        if (key.rfind("flt:", 0) == 0) {  // a floating container: shown, focused or hidden
            containerToggle(toId(key.substr(4)));
            return true;
        }
        return false;
    }
    return false;
}

// A status icon's click, hold or right click the glue didn't take (a left click on audio, Wi-Fi,
// Bluetooth, battery or Tailscale opens the control sheet there). False: the shell's.
bool Interface::statusKey(const std::string &key, bool left, bool held, bool right) {
    const std::string s = key.substr(7);
    if (s == "health") {  // HealthStatus.activate: the stopped components again
        if (left || held)
            for (auto &[name, c] : components_)
                if (c.state == Component::Failed) restartComponent(name);
        return true;
    }
    if (s == "privacy") {  // the app that's using it, raised
        if (left) privacyShow();
        return true;
    }
    if (shellPresent()) return false;  // its status strip (a hold), its menus
    // No shell: a hold or right click opens the sheet on the icon's tab, as a click does.
    if ((held || right) && (s == "audio" || s == "wifi" || s == "bluetooth" || s == "battery" || s == "tailscale" || s == "display")) skiaControlOpen(key);
    return true;
}

// The wheel over a status icon with no shell to step it by its curves: audio is the volume,
// battery the screen's brightness, a notch a key press (policy/keys.cpp's steps), the OSD shown.
void Interface::statusScroll(const std::string &key, int steps) {
    if (steps == 0) return;
    const bool up = steps > 0;
    if (key == "status:audio") {
        for (int i = 0; i < std::abs(steps); ++i) mediaStep("volume", up);
    } else if (key == "status:battery") {
        for (int i = 0; i < std::abs(steps); ++i) mediaStep("brightness", up);
    }
}

void Interface::privacyShow() {
    if (!overlay_) {  // no overlay (no Skia GPU yet): the first app using something, raised
        for (auto &[k, e] : privacyEntries_)
            if (!e.windowIds.empty()) {
                host.activate(e.windowIds.front());
                return;
            }
        return;
    }
    if (privacyCard_) {  // the pill again: shut, as the expanded indicator does
        overlay_->close(privacyCard_);
        privacyCard_ = 0;
        return;
    }
    privacyCardOpen();
}

void Interface::privacyCardOpen() {
    if (!overlay_) return;
    ui::NoticeSpec spec;
    spec.icon = "privacy_tip";
    spec.title = "Camera, microphone and screen";
    static const struct { const char *kind, *label, *glyph; } kinds[] = {
        {"camera", "Camera", "videocam"}, {"microphone", "Microphone", "mic"}, {"screen", "Screen", "screen_record"}};
    for (const auto &k : kinds)
        for (const auto &[key, e] : privacyEntries_) {
            if (e.kind != k.kind) continue;
            ui::NoticeItem it;
            it.id = key;
            it.text = e.appName.empty() ? (e.executable.empty() ? "Unknown app" : e.executable) : e.appName;
            it.subtitle = k.label;
            if (!e.device.empty()) it.subtitle += " · " + e.device;
            if (e.since > 0) {
                const std::time_t t = std::time_t(e.since / 1000000);
                std::tm tm{};
                localtime_r(&t, &tm);
                char when[16];
                std::strftime(when, sizeof when, "%H:%M", &tm);
                it.subtitle += std::string(" · since ") + when;
            }
            if (e.windowIds.empty()) it.subtitle += " · no window";
            it.icon = k.glyph;
            spec.items.push_back(std::move(it));
        }
    if (spec.items.empty()) spec.body = "Nothing is using the camera, the microphone or the screen now.";
    if (webAgentLive()) spec.buttons = {{"stop-sharing", castSharing() || remoteControlled() ? "Stop the agent, sharing and control" : "Stop the agent"}};
    else if (remoteControlled()) spec.buttons = {{"stop-sharing", castSharing() ? "Stop sharing and control" : "Stop remote control"}};
    else if (castSharing()) spec.buttons = {{"stop-sharing", "Stop sharing"}};
    const uint64_t old = privacyCard_;
    privacyContent_ = std::make_shared<ui::NoticeContent>(std::move(spec), [this](const std::string &a) { privacyPick(a); });
    privacyCard_ = overlay_->show(privacyContent_.get(), ui::Backdrop::Transparent, 0.f, ui::CriticalOverlay::kPriorityDefault, false);
    if (old) overlay_->close(old);
}

// May run inside the card's own callback: what's needed is copied before the card goes.
void Interface::privacyPick(std::string action) {
    if (action == "hide") {
        if (overlay_) overlay_->hideNonModal();
        return;
    }
    const std::vector<std::string> picked = privacyContent_ ? privacyContent_->picked() : std::vector<std::string>{};
    if (overlay_ && privacyCard_) overlay_->close(privacyCard_);
    privacyCard_ = 0;
    if (action == "stop-sharing") {
        castRevoke(0);  // every grant: the portal's captures go gray and its sessions stop
        remoteEndAll();
        webAgentEnd("stopped", false);
        return;
    }
    if (action != "select" || picked.empty()) return;
    if (auto it = privacyEntries_.find(picked.front()); it != privacyEntries_.end() && !it->second.windowIds.empty())
        host.activate(it->second.windowIds.front());
}

// A quick action (QuickActions.js ids) the plugin's own tool can do: false leaves it to the
// shell (accounts, power, the old Settings on a hold, a tool that is off). `key`: the bar key
// it came from, where the popout grows out of.
bool Interface::runQuickAction(const std::string &action, bool held, const std::string &key) {
    if (action == "settings") {
        if (held && shellPresent()) return false;  // a hold opens the old (QML) Settings: the shell's
        openSettingsApp("");
        return true;
    }
    if (action == "power") return sessionMenu();  // ui/session_glue.cpp (false: no overlay, the shell's)
    if (action == "accounts") return accountsMenu();  // ui/session_glue.cpp (false: no overlay, the shell's)
    if (action == "overview") {
        toggleOverview();
        return true;
    }
    if (action == "rotation") {
        const std::string from = key.empty() ? shortcutKey("rotation") : key;
        if (held) rotationMenu(from);
        else rotationClick(from);
        return true;
    }
    if (action == "keyboard") {
        if (held) osk_.menu(skiaBar_ ? skiaBar_->launch(key.empty() ? overflowKey() : key) : ui::hero::Launch{});
        else oskToggle();
        return true;
    }
    if (action == "screenshot") {
        if (!shotFlag_) return false;
        shotCommand(held ? "menu " + key : "window");  // while recording, "window" stops it
        return true;
    }
    // A plugin's shortcut (also under a built-in's old id that became a plugin's).
    if (const std::string now = launcher::currentAction(action); now.rfind("ext:", 0) == 0) return extShortcutRun(now, key);
    if (action == "notifications") {
        if (!notifyFlag_) return false;
        notifyCommand("toggle");
        return true;
    }
    if (action == "widgets" || action == "shelf" || action == "clipboard") {
        if (!skiaWidgets_) return false;
        if (action == "widgets") skiaWidgetsToggle(key);
        else skiaWidgetsCommand("open " + action);
        return true;
    }
    return false;
}

// TopBar/quickPins: the actions pinned to the bar (TopBar.qml's default until set).
std::vector<std::string> Interface::barQuickActions() const {
    std::vector<std::string> out{"settings", "clipboard"};
    if (const auto raw = qs::rawValue(qs::shellConfPath(), "TopBar", "quickPins")) {
        std::string t;
        for (char c : *raw)
            if (c != '\\') t += c;
        out.clear();
        const size_t b = t.find('['), e = t.rfind(']');
        if (b != std::string::npos && e != std::string::npos && e > b) {
            const std::string in = t.substr(b + 1, e - b - 1);
            for (size_t i = 0; (i = in.find('"', i)) != std::string::npos;) {
                const size_t j = in.find('"', i + 1);
                if (j == std::string::npos) break;
                out.push_back(in.substr(i + 1, j - i - 1));
                i = j + 1;
            }
        }
    }
    return out;
}

std::vector<std::string> Interface::shownBarActions() const { return shownBarActions(barQuickActions()); }

std::vector<std::string> Interface::shownBarActions(const std::vector<std::string> &stored) const {
    std::vector<std::string> out;
    for (std::string id : stored) {
        id = launcher::currentAction(id);  // a built-in's old pin, now a plugin's
        if (id == "notifications" && builtinBar()) continue;  // the bell is always there
        if (quickIcon(id).empty() || std::find(out.begin(), out.end(), id) != out.end()) continue;
        out.push_back(std::move(id));
    }
    return out;
}

std::string Interface::storedPin(const std::string &id) const {
    // Pinned under an old id: that's the entry to toggle.
    for (const std::string &stored : barQuickActions())
        if (stored != id && launcher::sameAction(stored, id)) return stored;
    return id;
}

// The bar keys pins by app id; the dock's pins are desktop ids (TopBar.qml's pinFor).
std::string Interface::pinDesktopId(const std::string &appId) const {
    if (apps_)
        if (auto cat = apps_->get())
            for (const std::string &p : cat->dock)
                if (p == appId || p == appId + ".desktop") return p;
    return appId.size() > 8 && appId.compare(appId.size() - 8, 8, ".desktop") == 0 ? appId : appId + ".desktop";
}

// A window of `app` as the dock groups them (its app_id names the entry, case-blind, or the
// entry's name), not a dialog: the most recently focused one, else any.
uint64_t Interface::openWindowOf(const svc::AppEntry &app) const {
    auto cat = apps_ ? apps_->get() : nullptr;
    if (!cat) return 0;
    auto ofApp = [&](const Window &w) {
        return w.mapped() && !w.parent && !w.appId.empty() && cat->findLoose(w.appId) == cat->findLoose(app.id);
    };
    for (uint64_t id : focusOrder_)
        if (auto it = world.windows.find(id); it != world.windows.end() && ofApp(it->second)) return id;
    for (auto &[id, w] : world.windows)
        if (ofApp(w)) return id;
    return 0;
}

std::string besideCore(const std::string &name);  // cast_pick_glue.cpp

// The command line, behind the go-between if this program's windows are to stay over a new core.
std::string Interface::keptCommand(const std::string &desktopId, const std::string &exec) const {
    if (!std::getenv("STILLWATER_PERSON")) return exec;  // the session ends with its core
    std::stringstream conf;
    if (std::ifstream in(configPath("keep_apps.conf")); in) conf << in.rdbuf();
    if (!keepsOver(conf.str(), desktopId, exec)) return exec;
    const std::string between = besideCore("stillwater-between");
    return between.empty() ? exec : launcher::shellQuote(between) + " " + exec;
}

// AppManager::launchApp (+ the placement TopBar.qml's launchPin set first). An app that's open
// already is brought up instead: a second copy of most apps fights the first over its settings
// (Moonlight wrote its unpaired host list over the paired one's).
void Interface::launchApp(const std::string &id, const std::string &placement, bool newInstance, const std::string &more) {
    auto cat = apps_ ? apps_->get() : nullptr;
    const svc::AppEntry *app = cat ? cat->findLoose(id) : nullptr;
    if (!app || app->exec.empty()) {
        host.error("launch: no app " + id + (cat ? "" : " (the app list isn't read yet)"));
        return;
    }
    if (!newInstance)
        if (const uint64_t win = openWindowOf(*app)) {
            host.info("launch: " + app->id + " is open, focusing window " + std::to_string(win));
            host.activate(win);
            return;
        }
    if (comebackClears(*app, placement, more)) return;  // (called again once that is done)
    host.info("launch: " + app->id);
    launcher::recordLaunch(app->id);
    // A plugin app (protocols/session_apps.cpp): started as its bar button does, out of the button.
    if (SessionApp s; app->type == "plugin" && ext_ && findSessionApp(app->id, s)) {
        addLaunch("", {app->id, "sw." + s.package + "." + s.app}, placement);
        if (const std::string why = ext_->startApp(s.package, s.app, {}); !why.empty()) host.error("launch: " + why);
    } else {
        // Its windows are found by the scope it runs in (roles/launches.cpp).
        std::string scope;
        const std::string token = host.activationToken(app->key());
        const std::string cmd = launcher::appCommand(keptCommand(app->id, app->terminal ? launcher::inTerminal(app->exec + more) : app->exec + more), &scope, token);
        addLaunch(scope, {app->id}, placement, token);
        spawnUser(cmd);
    }
    launcherSettingsChanged();
}

// AppManager::launchAction: one of the app's Desktop Actions (New window, New private window...).
void Interface::launchAppAction(const std::string &id, const std::string &actionId) {
    auto cat = apps_ ? apps_->get() : nullptr;
    const svc::AppEntry *app = cat ? cat->findLoose(id) : nullptr;
    if (app)
        for (const svc::AppAction &act : app->actions)
            if (act.id == actionId && !act.exec.empty()) {
                host.info("launch: " + app->id + " action " + actionId);
                launcher::recordLaunch(app->id);
                std::string scope;
                const std::string token = host.activationToken(app->key());
                const std::string cmd = launcher::appCommand(keptCommand(app->id, app->terminal ? launcher::inTerminal(act.exec) : act.exec), &scope, token);
                addLaunch(scope, {app->id}, "", token);
                spawnUser(cmd);
                launcherSettingsChanged();
                return;
            }
    host.error("launch: no action " + actionId + " for " + id);
}

// AppManager::showAppDetails: the Applications app's page, else the software store's.
void Interface::showAppDetails(const std::string &id) {
    if (!launcher::findExecutable("myshell-applications").empty()) {
        spawnUser(launcher::programCommand("myshell-applications", {"--app", id}));
        return;
    }
    std::string component = id;
    if (component.size() > 8 && component.compare(component.size() - 8, 8, ".desktop") == 0) component.resize(component.size() - 8);
    spawnUser(launcher::programCommand("xdg-open", {"appstream://" + component}));
}

// The Skia Settings app: brought up if it's open and no page is asked for, else started (on
// `page`; a page it doesn't know, it exits 2 straight away: then it opens on its first page).
void Interface::openSettingsApp(const std::string &page) {
    if (page.empty()) {
        for (const auto &[id, w] : world.windows)
            if (w.mapped() && (w.appId == "stillwater-settings" || w.appId == "myshell-settings")) {
                host.setMinimized(id, false);
                host.activate(id);
                return;
            }
        spawnUser(launcher::appCommand(keptCommand("", "stillwater-settings")));
        return;
    }
    const std::string q = launcher::shellQuote(page);
    spawnUser(launcher::appCommand(keptCommand("", "stillwater-settings --page ") + q + "; [ $? -eq 2 ] && exec stillwater-settings"));
}

// A launcher setting changed on disk: the bar and the panels follow now, and again once the app
// list's rescan (a thread, started by the poll) has read it.
void Interface::launcherSettingsChanged() {
    if (apps_) apps_->poll();
    skiaBarSync();
    if (appsSettle_) host.timerCancel(appsSettle_);
    appsSettle_ = host.timerStart(400, false);
}

bool Interface::launcherTimer(ms_handle t) {
    if (!t || t != appsSettle_) return false;
    appsSettle_ = 0;
    if (apps_) apps_->poll();
    skiaBarSync();
    return true;
}

void Interface::openSettingsApp(const std::string &page, const std::string &section) {
    if (section.empty()) { openSettingsApp(page); return; }
    openSettingsApp(page.empty() ? section : page + "#" + section);
}

#else  // no Skia: no bar to ask for anything; the shell's verbs pass through

bool Interface::shellOpenHere(const std::string &, const std::string &) { return false; }
bool Interface::launcherTimer(ms_handle) { return false; }
void Interface::openSettingsApp(const std::string &page) {
    spawnUser(page.empty() ? std::string("stillwater-settings") : "stillwater-settings --page " + launcher::shellQuote(page));
}
void Interface::openSettingsApp(const std::string &page, const std::string &section) {
    if (section.empty()) { openSettingsApp(page); return; }
    openSettingsApp(page.empty() ? section : page + "#" + section);
}

#endif

}  // namespace stillwater::iface
