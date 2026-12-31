// The focused app's menu as we make it (services/app_menu.hpp): fed from the dbusmenu and AT-SPI2
// readers plus data-driven per-app JSON configs (services/app_menu_config.hpp), shown by the menu
// pill, searched/listed by the command palette's This App, run by the pass-1 macro runner
// (services/app_menu_runner.hpp), scanned for keyboard shortcuts by the AT-SPI map builder
// (services/app_menu_scanner.hpp), and inspected by `msg plugin appmenu`.
// Controls are read and default configs generated lazily when something is about to show them.

#include "interface.hpp"

#include "services/app_menu.hpp"
#include "services/app_menu_gen.hpp"
#include "services/app_menu_keys.hpp"
#include "services/app_menu_runner.hpp"
#include "services/app_menu_scanner.hpp"
#include "services/app_menu_snapshot.hpp"
#include "services/internal_menu.hpp"
#include "shell_ui/bar/menu_pill.hpp"

#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr uint32_t kMacroOpenTimeoutMs = 1800;
constexpr uint32_t kScanOpenTimeoutMs = 1500;
constexpr uint32_t kGenPollMs = 200;
constexpr uint32_t kKeysDelayMs = 30;
constexpr uint32_t kControlL = 0xffe3u;
constexpr uint32_t kAltL = 0xffe9u;
constexpr uint32_t kShiftL = 0xffe1u;
constexpr uint32_t kSuperL = 0xffebu;
}  // namespace

// The app's name as the launcher has it, else its id's last part, capitalised.
std::string Interface::appMenuName() const {
    const Window *f = world.focused();
    if (!f) return {};
    if (const auto cat = apps_ ? apps_->get() : nullptr)
        if (const svc::AppEntry *app = cat->findLoose(f->appId); app && !app->name.empty()) return app->name;
    std::string id = f->appId;
    if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) id.resize(id.size() - 8);
    id = id.substr(id.rfind('.') == std::string::npos ? 0 : id.rfind('.') + 1);
    if (id.empty()) return f->title.empty() ? "App" : f->title;
    id[0] = char(std::toupper(static_cast<unsigned char>(id[0])));
    return id;
}

void Interface::appMenuStoreEnsure() {
    if (!appMenuStore_.configDir().empty()) return;
    const std::string base = stillwater::account::configHome() + "/stillwater/app-menus";
    appMenuStore_.setConfigDir(base);
    appMenuStore_.setClassDir(base + "/classes");
}

const Interface::InternalAppMenu *Interface::internalMenuForFocused() const {
    const Window *f = world.focused();
    if (!f || f->pid == 0) return nullptr;
    const auto it = internalMenus_.find(uint32_t(f->pid));
    return it == internalMenus_.end() ? nullptr : &it->second;
}

bool Interface::internalMenuCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd != "APP_MENU_STATE" && cmd != "APP_MENU_CLEAR") return false;
    const auto cit = clients_.find(conn);
    if (cit == clients_.end()) return true;
    const uint32_t connPid = cit->second.peerPid ? cit->second.peerPid : cit->second.pid;
    if (connPid == 0) return true;
    if (cmd == "APP_MENU_CLEAR") {
        if (auto it = internalMenus_.find(connPid); it != internalMenus_.end() && it->second.conn == conn) {
            internalMenus_.erase(it);
            appMenuDirty_ = true;
            paletteNativeMenu();
            if ((skiaMenu_ && skiaMenu_->shown()) || stripShows_) skiaBarSync();
        }
        return true;
    }
    std::string payload;
    std::getline(args >> std::ws, payload);
    svc::InternalMenuState st;
    if (!svc::parseInternalMenuState(payload, st)) return true;
    // Security: a helper connection may only register menus for its own PID.
    if (st.pid && st.pid != connPid) return true;
    st.pid = connPid;
    InternalAppMenu entry;
    entry.conn = conn;
    entry.pid = connPid;
    entry.tree = svc::buildInternalMenuTree(st, entry.actionIds);
    entry.state = std::move(st);
    internalMenus_[connPid] = std::move(entry);
    appMenuDirty_ = true;
    paletteNativeMenu();
    if ((skiaMenu_ && skiaMenu_->shown()) || stripShows_) skiaBarSync();
    return true;
}

void Interface::internalMenuClientGone(ms_handle conn) {
    bool removed = false;
    for (auto it = internalMenus_.begin(); it != internalMenus_.end();) {
        if (it->second.conn == conn) {
            it = internalMenus_.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    if (removed) {
        appMenuDirty_ = true;
        paletteNativeMenu();
        if ((skiaMenu_ && skiaMenu_->shown()) || stripShows_) skiaBarSync();
    }
}

bool Interface::internalMenuSendAction(int id) {
    const InternalAppMenu *m = internalMenuForFocused();
    if (!m || id < svc::kInternalMenuFirstId) return false;
    const size_t idx = size_t(id - svc::kInternalMenuFirstId);
    if (idx >= m->actionIds.size() || m->actionIds[idx].empty()) return false;
    reply(m->conn, "EVENT:APP_MENU_ACTION " + m->actionIds[idx]);
    return true;
}

bool Interface::internalMenuSendFilter(std::string_view query) {
    const InternalAppMenu *m = internalMenuForFocused();
    if (!m || !m->state.filter.supported) return false;
    std::string clean(query);
    for (char &c : clean)
        if (c == '\n' || c == '\r') c = ' ';
    reply(m->conn, "EVENT:APP_MENU_FILTER " + clean);
    return true;
}

// From what the readers have now. True if it changed.
bool Interface::appMenuBuild() {
    appMenuStoreEnsure();
    const Window *f = world.focused();
    if (appMenuOf_ != (f ? f->id : 0)) {
        if (appMenuRunner_.active()) appMenuRunner_.cancel();
        if (appMenuScanner_.active()) appMenuScanner_.cancel();
        appMenuOf_ = f ? f->id : 0;
        appMenu_.reset();
        appMenuCfg_.reset();
        appMenuDirty_ = true;
    }
    if (!appMenuDirty_) return false;  // asked with every bar sync, and Calc's has 750 entries
    appMenuDirty_ = false;
    // Internal helper connection wins over dbusmenu / AT-SPI / AI-generated configs.
    if (const InternalAppMenu *im = internalMenuForFocused()) {
        appMenuCfg_.reset();
        svc::AppMenuSources from;
        from.dbus = &im->tree;
        from.appName = appMenuName();
        from.canOpen = false;
        return appMenu_.build(from);
    }
    svc::AppMenuSources from;
    from.dbus = &menuTree_;
    if (f && atspiTree_.pid == uint32_t(f->pid)) from.atspi = &atspiTree_;
    from.appName = appMenuName();
    from.canOpen = host.canPopupsDismiss();
    if (f && !f->appId.empty()) {
        appMenuCfg_ = appMenuStore_.get(f->appId, "", from.dbus, from.atspi, true);
        from.config = appMenuCfg_.get();
    }
    if (const auto known = atspiLearned_.find(f ? f->appId : std::string()); known != atspiLearned_.end())
        from.learned = [&known = known->second](const svc::AtspiItem &it) {
            const auto k = known.find(it.role + '\n' + it.label);
            return k == known.end() ? svc::AtspiOutcome::None : k->second;
        };
    return appMenu_.build(from);
}

std::string Interface::appMenuSendKeys(std::string_view keys) {
    const Window *f = world.focused();
    if (!f) return "no focused window";
    std::vector<svc::KeyStroke> strokes = svc::parseShortcutSequence(keys);
    if (strokes.empty()) return "invalid shortcut: " + std::string(keys);
    if (appMenuKeysTimer_) host.timerCancel(appMenuKeysTimer_);
    pendingAppMenuKeys_ = {f->id, std::move(strokes)};
    appMenuKeysTimer_ = host.timerStart(kKeysDelayMs, false);
    return {};
}

bool Interface::appMenuKeysTimer(ms_handle t) {
    if (!t || t != appMenuKeysTimer_) return false;
    appMenuKeysTimer_ = 0;
    const Window *f = world.focused();
    if (!f || f->id != pendingAppMenuKeys_.windowId) {
        pendingAppMenuKeys_ = {};
        return true;
    }
    for (const svc::KeyStroke &k : pendingAppMenuKeys_.strokes) {
        if (k.ctrl) host.remoteInput(MS_REMOTE_KEYSYM, kControlL, true);
        if (k.alt) host.remoteInput(MS_REMOTE_KEYSYM, kAltL, true);
        if (k.shift) host.remoteInput(MS_REMOTE_KEYSYM, kShiftL, true);
        if (k.super) host.remoteInput(MS_REMOTE_KEYSYM, kSuperL, true);
        host.remoteInput(MS_REMOTE_KEYSYM, k.keysym, true);
        host.remoteInput(MS_REMOTE_KEYSYM, k.keysym, false);
        if (k.super) host.remoteInput(MS_REMOTE_KEYSYM, kSuperL, false);
        if (k.shift) host.remoteInput(MS_REMOTE_KEYSYM, kShiftL, false);
        if (k.alt) host.remoteInput(MS_REMOTE_KEYSYM, kAltL, false);
        if (k.ctrl) host.remoteInput(MS_REMOTE_KEYSYM, kControlL, false);
    }
    pendingAppMenuKeys_ = {};
    return true;
}

// Shortcuts found in an app (the scan below; the agent, web_agent_glue.cpp) into its menu's file: new ones added, known ones brought up to date.
void Interface::appMenuKeepShortcuts(const std::string &appId, const std::vector<svc::AppMenuShortcutItem> &found, const char *by) {
    appMenuStoreEnsure();
    const Window *wf = world.focused();
    const svc::AtspiTree *atspi = (wf && atspiTree_.pid == uint32_t(wf->pid)) ? &atspiTree_ : nullptr;
    svc::AppMenuConfig cfg;
    const std::string path = appMenuStore_.pathForApp(appId);
    if (!path.empty() && svc::loadAppMenuConfig(path, cfg)) {
        // Keep existing config entries, update/append scanned shortcuts.
    } else {
        const std::string cls = svc::classifyAppMenu(appId, "", &menuTree_, atspi);
        const auto tmpl = appMenuStore_.classTemplate(cls);
        cfg = svc::generateDefaultAppMenuConfig(appId, cls, &menuTree_, atspi, *tmpl);
        cfg.appId = svc::normalizeAppMenuId(appId);
        cfg.appClass = cls;
        cfg.generated = true;
    }
    std::map<std::string, size_t> pos;
    for (size_t i = 0; i < cfg.shortcuts.size(); ++i)
        pos[cfg.shortcuts[i].path + '\n' + svc::plainLabel(cfg.shortcuts[i].label)] = i;
    for (const svc::AppMenuShortcutItem &sc : found) {
        const std::string k = sc.path + '\n' + svc::plainLabel(sc.label);
        if (auto it = pos.find(k); it != pos.end()) cfg.shortcuts[it->second] = sc;
        else {
            pos[k] = cfg.shortcuts.size();
            cfg.shortcuts.push_back(sc);
        }
    }
    cfg.shortcutsTrusted = true;
    if (by) cfg.generatedBy = by;
    if (!path.empty()) svc::saveAppMenuConfig(path, cfg);
    appMenuStore_.clearCache();
    appMenuDirty_ = true;
    appMenuBuild();
    paletteNativeMenu();
    host.info(std::string("appmenu ") + (by ? by : "scan") + ": saved " + std::to_string(found.size()) + " shortcuts for " + appId);
}

std::string Interface::appMenuScanStart(bool deep) {
#ifdef MYSHELL_HAVE_SDBUS
    appMenuStoreEnsure();
    const Window *f = world.focused();
    if (!f) return "no focused window";
    if (!atspiBus_ || !host.canPopupsDismiss()) return "menu scanning unavailable";
    if (atspiTree_.pid != uint32_t(f->pid) || atspiTree_.items.empty()) return "no AT-SPI controls read yet (run `appmenu read` first)";
    const std::string appId = f->appId;
    const uint64_t winId = f->id;
    svc::AppMenuScannerOps ops;
    ops.open = [this](const svc::AtspiItem &it) -> bool {
        const Window *wf = world.focused();
        if (!atspiBus_ || !wf || !host.canPopupsDismiss()) return false;
        appMenuOpenIn_ = wf->id;
        atspiBus_->open(it);
        return true;
    };
    ops.closePopup = [this] {
        if (appMenuOpenIn_) host.popupsDismiss(std::exchange(appMenuOpenIn_, 0));
        if (atspiBus_) atspiBus_->forget();
    };
    ops.armTimeout = [this] {
        if (appMenuScanTimer_) host.timerCancel(appMenuScanTimer_);
        appMenuScanTimer_ = host.timerStart(kScanOpenTimeoutMs, false);
    };
    ops.cancelTimeout = [this] {
        if (appMenuScanTimer_) host.timerCancel(appMenuScanTimer_), appMenuScanTimer_ = 0;
    };
    ops.onDone = [this, appId](std::vector<svc::AppMenuShortcutItem> found, std::string error) {
        if (!error.empty() || found.empty()) {
            if (!error.empty()) host.info("appmenu scan: " + error);
            return;
        }
        appMenuKeepShortcuts(appId, found, nullptr);
    };
    return appMenuScanner_.start(winId, &atspiTree_, ops, deep ? 2 : 1, 40);
#else
    (void)deep;
    return "no accessibility bus";
#endif
}

bool Interface::appMenuScanTimer(ms_handle t) {
    if (!t || t != appMenuScanTimer_) return false;
    appMenuScanTimer_ = 0;
    appMenuScanner_.onTimeout();
    return true;
}

std::string Interface::appMenuGenerateStart() {
#ifdef MYSHELL_HAVE_SDBUS
    appMenuStoreEnsure();
    appMenuBuild();
    const Window *f = world.focused();
    if (!f) return "no focused window";
    if (appMenuGen_.active()) return "already generating menu for " + appMenuGenJob_.appName;
    const svc::AtspiTree *atspi = (atspiTree_.pid == uint32_t(f->pid)) ? &atspiTree_ : nullptr;
    const bool hasSources = svc::appMenuSourcesHaveContent(&menuTree_, atspi);

    // Freeze the target app's snapshot & trees now so switching windows while agy runs can't mis-target.
    appMenuGenJob_ = {};
    appMenuGenJob_.appId = f->appId;
    appMenuGenJob_.appName = appMenuName();
    appMenuGenJob_.shortcutsOnly = !hasSources;
    appMenuGenJob_.dbus = menuTree_;
    if (atspi) appMenuGenJob_.atspi = *atspi;
    if (appMenuCfg_) {
        appMenuGenJob_.prevShortcuts = appMenuCfg_->shortcuts;
        appMenuGenJob_.prevTrusted = appMenuCfg_->shortcutsTrusted;
    }

    std::string err;
    if (hasSources) {
        svc::AppMenuSnapshotInput in;
        in.appId = f->appId;
        in.appName = appMenuGenJob_.appName;
        in.appClass = appMenuCfg_ ? appMenuCfg_->appClass : std::string();
        in.windowTitle = f->title;
        in.windowW = f->rect.w;
        in.windowH = f->rect.h;
        in.dbus = &appMenuGenJob_.dbus;
        in.atspi = atspi ? &appMenuGenJob_.atspi : nullptr;
        in.config = appMenuCfg_.get();
        err = appMenuGen_.start(f->appId, svc::buildAppMenuSnapshotJson(in));
    } else {
        // No accessibility tree or dbusmenu (e.g., Blender): build purely from keyboard shortcuts
        // plus any safe plain-text keymap files under $XDG_CONFIG_HOME.
        const std::string hints = svc::findAppKeymapHints(f->appId, appMenuGenJob_.appName, stillwater::account::configHome());
        const std::string prompt = svc::buildAppMenuShortcutPrompt(f->appId, appMenuGenJob_.appName, f->title, hints);
        err = appMenuGen_.startWithPrompt(f->appId, prompt);
    }
    if (!err.empty()) {
        appMenuGenJob_ = {};
        notifyLocal("Stillwater", "Menu generation failed", err, "dialog-warning");
        return err;
    }
    if (appMenuGenTimer_) host.timerCancel(appMenuGenTimer_);
    appMenuGenTimer_ = host.timerStart(kGenPollMs, true);
    notifyLocal("Stillwater", "Generating menu…",
                (hasSources ? "Building curated menu for " : "Building shortcut menu for ") + appMenuGenJob_.appName,
                "preferences-desktop");
    paletteNativeMenu();
    return {};
#else
    return "no accessibility bus";
#endif
}

bool Interface::appMenuGenTimer(ms_handle t) {
    if (!t || t != appMenuGenTimer_) return false;
    svc::AppMenuGenResult res;
    if (!appMenuGen_.take(res)) return true;
    host.timerCancel(appMenuGenTimer_);
    appMenuGenTimer_ = 0;

    const std::string appId = appMenuGenJob_.appId;
    const std::string appName = appMenuGenJob_.appName;
    if (!res.ok) {
        const std::string msg = res.error.empty() ? "generation failed" : res.error;
        host.info("appmenu generate: " + msg);
        notifyLocal("Stillwater", "Menu generation failed", appName + ": " + msg.substr(0, 140), "dialog-warning");
        appMenuGenJob_ = {};
        paletteNativeMenu();
        return true;
    }
    const std::string jsonText = svc::extractJsonObject(res.output);
    svc::AppMenuConfig cfg;
    std::string err;
    if (jsonText.empty() || !svc::parseAppMenuConfig(jsonText, cfg, &err)) {
        const std::string msg = jsonText.empty() ? "no JSON object in model output" : err;
        host.info("appmenu generate: " + msg);
        notifyLocal("Stillwater", "Menu generation failed", appName + ": " + msg, "dialog-warning");
        appMenuGenJob_ = {};
        paletteNativeMenu();
        return true;
    }
    const svc::AppMenuValidationStats st = svc::validateAppMenuConfig(
        cfg, appId, &appMenuGenJob_.dbus, &appMenuGenJob_.atspi, appMenuGenJob_.prevShortcuts);
    if (st.keptMenus == 0) {
        const std::string msg = "no valid menu items matched " + appName + " (dropped=" + std::to_string(st.droppedItems) + ")";
        host.info("appmenu generate: " + msg);
        notifyLocal("Stillwater", "Menu generation rejected", msg, "dialog-warning");
        appMenuGenJob_ = {};
        paletteNativeMenu();
        return true;
    }
    if (cfg.shortcuts.empty() && !appMenuGenJob_.prevShortcuts.empty()) {
        cfg.shortcuts = appMenuGenJob_.prevShortcuts;
        cfg.shortcutsTrusted = appMenuGenJob_.prevTrusted;
    }
    if (appMenuGenJob_.shortcutsOnly && !cfg.shortcuts.empty()) cfg.shortcutsTrusted = true;
    cfg.generated = true;
    cfg.generatedBy = appMenuGenJob_.shortcutsOnly ? "llm-shortcuts" : "llm";

    const std::string path = appMenuStore_.pathForApp(appId);
    if (path.empty() || !svc::saveAppMenuConfig(path, cfg)) {
        notifyLocal("Stillwater", "Menu generation failed", "Could not save " + path, "dialog-warning");
        appMenuGenJob_ = {};
        paletteNativeMenu();
        return true;
    }
    appMenuStore_.clearCache();
    appMenuGenJob_ = {};
    if (const Window *f = world.focused(); f && f->appId == appId) {
        appMenuDirty_ = true;
        appMenuBuild();
    }
    paletteNativeMenu();
    const std::string summary = std::to_string(st.keptMenus) + " menus, " + std::to_string(st.keptItems) +
                                " items" + (!cfg.shortcuts.empty() ? ", " + std::to_string(cfg.shortcuts.size()) + " shortcuts" : "") +
                                (st.droppedItems ? " (" + std::to_string(st.droppedItems) + " dropped)" : "");
    host.info("appmenu generate: saved " + summary + " for " + appId + " -> " + path);
    notifyLocal("Stillwater", "Menu ready for " + appName, summary, "preferences-desktop");
    return true;
}

std::string Interface::appMenuShellAction(std::string_view action) {
    if (action == "appmenu.scan") return appMenuScanStart(false);
    if (action == "appmenu.scan.deep") return appMenuScanStart(true);
    if (action == "appmenu.learn") return webAgentLearn();
    if (action == "appmenu.generate") return appMenuGenerateStart();
    if (action == "overview.toggle") {
        toggleOverview();
        return {};
    }
    if (action == "settings.open") {
        openSettingsApp("");
        return {};
    }
    if (action == "media.toggle" || action == "media.play-pause" || action == "media.next" || action == "media.previous") {
        svc::Command::Kind kind = svc::Command::MediaPlayPause;
        const char *fallback = "playerctl play-pause";
        if (action == "media.next") kind = svc::Command::MediaNext, fallback = "playerctl next";
        else if (action == "media.previous") kind = svc::Command::MediaPrevious, fallback = "playerctl previous";
        if (uiService_ && !uiStatus_.media.active.empty()) {
            svc::Command c;
            c.kind = kind;
            c.target = uiStatus_.media.active;
            uiService_->send(c);
        } else {
            spawnUser(fallback);
        }
        return {};
    }
    const Window *f = world.focused();
    if (!f) return "no focused window";
    if (action == "window.new") {
        launchApp(f->appId, "", true);
        return {};
    }
    if (action == "window.minimize") {
        host.setMinimized(f->id, true);
        return {};
    }
    if (action == "window.close") {
        closeWindow(f->id);
        return {};
    }
    if (action == "window.quit") {
        std::vector<uint64_t> ids;
        for (const auto &[id, w] : world.windows)
            if (w.mapped() && w.appId == f->appId) ids.push_back(id);
        for (uint64_t id : ids) closeWindow(id);
        return {};
    }
    if (action == "capture.hide") return captureHideWindow(f->id, true) ? "" : "couldn't hide window";
    if (action == "capture.show") return captureHideWindow(f->id, false) ? "" : "couldn't show window";
    if (action == "tabs.new") {
        if (!browserTabs_) return "browser tabs bridge unavailable";
        const auto tabs = browserTabs_->tabsForWindow(f->title, true);
        if (tabs.empty()) return "no connected browser window";
        browserTabs_->newTab(tabs.front().windowId);
        return {};
    }
    return "unknown shell action: " + std::string(action);
}

std::string Interface::appMenuScrollAction(std::string_view action) {
    const Window *f = world.focused();
    if (!f) return "no focused window";
    if (f->rect.w <= 0 || f->rect.h <= 0) return "window has no geometry";
    double dx = 0, dy = 0;
    if (action == "up") dy = -320;
    else if (action == "down") dy = 320;
    else if (action == "left") dx = -320;
    else if (action == "right") dx = 320;
    else if (action == "top") dy = -4000;
    else if (action == "bottom") dy = 4000;
    else return "unknown scroll action: " + std::string(action);
    const double x = double(f->rect.w) / 2.0;
    const double y = double(f->rect.h) / 2.0;
    if (!host.windowScroll(f->id, x, y, dx, dy, false, false)) return "scroll refused";
    return {};
}

void Interface::appMenuMacroUpdated() {
#ifdef MYSHELL_HAVE_SDBUS
    const Window *f = world.focused();
    const svc::AtspiTree *atspi = (f && atspiTree_.pid == uint32_t(f->pid)) ? &atspiTree_ : nullptr;
    if (appMenuScanner_.onTreeUpdated(f ? f->id : 0, atspi)) return;
    appMenuRunner_.onTreeUpdated(f ? f->id : 0, &menuTree_, atspi);
#endif
}

bool Interface::appMenuMacroTimer(ms_handle t) {
    if (!t || t != appMenuMacroTimer_) return false;
    appMenuMacroTimer_ = 0;
    appMenuRunner_.onTimeout();
    return true;
}

// Runs an entry by its id. "" or why not.
std::string Interface::appMenuRun(int id, bool allowConfirm) {
    if (id >= svc::kInternalMenuFirstId && id < (1 << 29)) {
        return internalMenuSendAction(id) ? "" : "no internal app menu connection";
    }
#ifdef MYSHELL_HAVE_SDBUS
    const svc::AppMenuHow how = appMenu_.how(id);
    const Window *f = world.focused();
    switch (how.kind) {
    case svc::AppMenuHow::Dbus:
        if (!menuBus_) return "no menu bus";
        menuBus_->activate(how.dbusId ? how.dbusId : id);
        return {};
    case svc::AppMenuHow::Press:
        if (!atspiBus_ || !f) return "no accessibility bus";
        atspiPressedIn_ = f->appId;
        appMenuOpenIn_ = 0;  // its menu closes as it is picked
        atspiBus_->activate(how.item);
        return {};
    case svc::AppMenuHow::Open: return appMenuOpen(id) ? "" : "can't open it";
    case svc::AppMenuHow::Leave:
        appMenuOpenIn_ = 0;
        if (atspiBus_) atspiBus_->forget();
        return {};
    case svc::AppMenuHow::Shell: return appMenuShellAction(how.action);
    case svc::AppMenuHow::Keys: return appMenuSendKeys(how.keys);
    case svc::AppMenuHow::Macro: {
        if (!f) return "no focused window";
        svc::AppMenuRunnerOps ops;
        ops.press = [this](const svc::AppMenuHow &t) -> std::string {
            const Window *wf = world.focused();
            if (t.kind == svc::AppMenuHow::Dbus) {
                if (!menuBus_) return "no menu bus";
                menuBus_->activate(t.dbusId);
                return {};
            }
            if (!atspiBus_ || !wf) return "no accessibility bus";
            atspiPressedIn_ = wf->appId;
            appMenuOpenIn_ = 0;
            atspiBus_->activate(t.item);
            return {};
        };
        ops.open = [this](const svc::AppMenuHow &t) -> bool {
            const Window *wf = world.focused();
            if (!atspiBus_ || !wf || !host.canPopupsDismiss()) return false;
            appMenuOpenIn_ = wf->id;
            atspiBus_->open(t.item);
            return true;
        };
        ops.closePopup = [this] { appMenuClose(); };
        ops.shell = [this](std::string_view act) { return appMenuShellAction(act); };
        ops.scroll = [this](std::string_view act) { return appMenuScrollAction(act); };
        ops.keys = [this](std::string_view keys) { return appMenuSendKeys(keys); };
        ops.armTimeout = [this] {
            if (appMenuMacroTimer_) host.timerCancel(appMenuMacroTimer_);
            appMenuMacroTimer_ = host.timerStart(kMacroOpenTimeoutMs, false);
        };
        ops.cancelTimeout = [this] {
            if (appMenuMacroTimer_) host.timerCancel(appMenuMacroTimer_), appMenuMacroTimer_ = 0;
        };
        const svc::AtspiTree *atspi = atspiTree_.pid == uint32_t(f->pid) ? &atspiTree_ : nullptr;
        return appMenuRunner_.start(how.steps, how.safety, f->id, &menuTree_, atspi, ops, allowConfirm);
    }
    case svc::AppMenuHow::None: break;
    }
#else
    (void)id;
    (void)allowConfirm;
#endif
    return "nothing to run there";
}

// Opens the menu behind an entry in the app, to list it. False: it isn't such an entry.
bool Interface::appMenuOpen(int id) {
#ifdef MYSHELL_HAVE_SDBUS
    const svc::AppMenuHow how = appMenu_.how(id);
    const Window *f = world.focused();
    if (how.kind != svc::AppMenuHow::Open || !atspiBus_ || !f) return false;
    appMenuOpenIn_ = f->id;
    atspiBus_->open(how.item);
    return true;
#else
    (void)id;
    return false;
#endif
}

// Out of it with nothing picked: what was opened in the app closes there too.
void Interface::appMenuClose() {
#ifdef MYSHELL_HAVE_SDBUS
    if (!appMenuOpenIn_) return;
    // Still opening: once it has (atspiBusReady).
    for (const svc::AtspiLevel &l : atspiTree_.levels)
        if (l.state == svc::AtspiLevel::Opening) {
            appMenuCloseDue_ = true;
            return;
        }
    appMenuCloseDue_ = false;
    host.popupsDismiss(std::exchange(appMenuOpenIn_, 0));
    if (atspiBus_) atspiBus_->forget();
#endif
}

void Interface::appMenuPill(const ui::MenuAction &a) {
    switch (a.kind) {
    case ui::MenuAction::Revealed: paletteAtspiRead(); return;
    case ui::MenuAction::Builtin: return;
    case ui::MenuAction::Activate: appMenuRun(a.id); return;
    default: break;
    }
#ifdef MYSHELL_HAVE_SDBUS
    const svc::AppMenuHow h = appMenu_.how(a.id);
    if (h.kind == svc::AppMenuHow::Dbus) {
        if (!menuBus_) return;
        const int dbusId = h.dbusId ? h.dbusId : a.id;
        if (a.kind == ui::MenuAction::AboutToShow) menuBus_->aboutToShow(dbusId);
        else if (a.kind == ui::MenuAction::Opened) menuBus_->opened(dbusId);
        else menuBus_->closed(dbusId);
        return;
    }
    if (a.kind == ui::MenuAction::Opened) {
        appMenuCloseDue_ = false;
        appMenuOpen(a.id);
    } else if (a.kind == ui::MenuAction::Closed && !a.picked) {
        appMenuClose();
    }
#endif
}

// msg plugin appmenu [read|run ID [confirm]|open ID|close|show|search Q|config|reset|macro [status|cancel]|scan [deep|status|cancel]]
std::string Interface::appMenuMsg(std::string_view args) {
    const size_t sp = args.find(' ');
    const std::string_view what = args.substr(0, sp);
    const std::string_view rest = sp == std::string_view::npos ? std::string_view{} : args.substr(sp + 1);
    const int id = rest.empty() ? 0 : std::atoi(std::string(rest).c_str());
    if (what == "read") {
        paletteAtspiRead();
        return "reading";
    }
    if (what == "run") {
        const size_t sp2 = rest.find(' ');
        const bool confirm = sp2 != std::string_view::npos && rest.substr(sp2 + 1) == "confirm";
        const std::string why = appMenuRun(id, confirm);
        return why.empty() ? "done" : why;
    }
    if (what == "open") {
        return appMenuOpen(id) ? "done" : "it opens nothing";
    }
    if (what == "close") {
        appMenuClose();
        return "done";
    }
    if (what == "macro") {
        if (rest == "cancel") {
            appMenuRunner_.cancel();
            return "cancelled";
        }
        return appMenuRunner_.statusText();
    }
    if (what == "scan") {
        if (rest == "cancel") {
            appMenuScanner_.cancel();
            return "cancelled";
        }
        if (rest == "status") return appMenuScanner_.statusText();
        const std::string why = appMenuScanStart(rest == "deep");
        return why.empty() ? "scanning" : why;
    }
    if (what == "generate") {
        if (rest == "cancel") {
            appMenuGen_.cancel();
            if (appMenuGenTimer_) host.timerCancel(appMenuGenTimer_), appMenuGenTimer_ = 0;
            appMenuGenJob_ = {};
            return "cancelled";
        }
        if (rest == "status") return appMenuGen_.statusText();
        const std::string why = appMenuGenerateStart();
        return why.empty() ? "generating for " + appMenuGenJob_.appName : why;
    }
    if (what == "show") {
        if (!skiaMenu_) return "no pill";
        const ms_rect b = skiaMenu_->box();
        return std::string(skiaMenu_->shown() ? "shown" : "hidden") + (skiaMenu_->isOpen() ? ", a menu open" : "") + " " + std::to_string(b.x) + "," +
               std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) + "\n" + skiaMenu_->layout();
    }
    if (what == "search") {
        appMenuBuild();
        std::string out;
        for (const svc::AppMenuIndexItem &it : appMenu_.search(rest, 25)) {
            out += "[" + std::to_string(it.id) + "] " + it.label;
            if (!it.path.empty()) out += "  (" + it.path + ")";
            if (!it.shortcut.empty()) out += "  " + it.shortcut;
            out += it.curated ? "  [curated]\n" : "  [" + it.source + "]\n";
        }
        return out.empty() ? "no matches" : out;
    }
    if (what == "dump") {
        appMenuBuild();
        const Window *f = world.focused();
        if (!f) return "no focused window";
        svc::AppMenuSnapshotInput in;
        in.appId = f->appId;
        in.appName = appMenuName();
        in.appClass = appMenuCfg_ ? appMenuCfg_->appClass : std::string();
        in.windowTitle = f->title;
        in.windowW = f->rect.w;
        in.windowH = f->rect.h;
        in.dbus = &menuTree_;
        in.atspi = (atspiTree_.pid == uint32_t(f->pid)) ? &atspiTree_ : nullptr;
        in.config = appMenuCfg_.get();
        if (!rest.empty()) {
            const std::string outPath(rest);
            return svc::saveAppMenuSnapshot(outPath, in) ? "wrote " + outPath : "failed to write " + outPath;
        }
        return svc::buildAppMenuSnapshotJson(in);
    }
    if (what == "import") {
        appMenuBuild();
        const Window *f = world.focused();
        if (!f) return "no focused window";
        if (rest.empty()) return "usage: appmenu import FILE";
        std::ifstream in(std::string(rest), std::ios::binary);
        if (!in) return "cannot read " + std::string(rest);
        std::ostringstream ss;
        ss << in.rdbuf();
        const std::string jsonText = svc::extractJsonObject(ss.str());
        if (jsonText.empty()) return "no JSON object found in " + std::string(rest);
        svc::AppMenuConfig cfg;
        std::string err;
        if (!svc::parseAppMenuConfig(jsonText, cfg, &err)) return "invalid config JSON: " + err;

        // Preserve any previously scanned shortcuts if the imported file omitted them.
        const std::vector<svc::AppMenuShortcutItem> prevSc = appMenuCfg_ ? appMenuCfg_->shortcuts : std::vector<svc::AppMenuShortcutItem>{};
        const bool prevTrusted = appMenuCfg_ && appMenuCfg_->shortcutsTrusted;
        const svc::AtspiTree *atspi = (atspiTree_.pid == uint32_t(f->pid)) ? &atspiTree_ : nullptr;
        const svc::AppMenuValidationStats st = svc::validateAppMenuConfig(cfg, f->appId, &menuTree_, atspi, prevSc);
        if (st.keptMenus == 0) return "rejected: no valid menu items matched this app (dropped=" + std::to_string(st.droppedItems) + ")";
        if (cfg.shortcuts.empty() && !prevSc.empty()) {
            cfg.shortcuts = prevSc;
            cfg.shortcutsTrusted = prevTrusted;
        }
        cfg.generated = true;
        if (cfg.generatedBy.empty()) cfg.generatedBy = "llm";

        const std::string path = appMenuStore_.pathForApp(f->appId);
        if (path.empty() || !svc::saveAppMenuConfig(path, cfg)) return "failed to save " + path;
        appMenuStore_.clearCache();
        appMenuDirty_ = true;
        appMenuBuild();
        paletteNativeMenu();
        return "imported " + std::to_string(st.keptMenus) + " menus, " + std::to_string(st.keptItems) +
               " items (dropped items=" + std::to_string(st.droppedItems) +
               ", menus=" + std::to_string(st.droppedMenus) +
               ", bad_keys=" + std::to_string(st.droppedInvalidKeys) + ") -> " + path;
    }
    if (what == "filter") {
        return internalMenuSendFilter(rest) ? "done" : "focused app does not support menu filter";
    }
    if (what == "config") {
        appMenuBuild();
        const Window *f = world.focused();
        if (!f) return "no focused window";
        if (const InternalAppMenu *im = internalMenuForFocused()) {
            return "app=" + f->appId + " mode=internal context=" + im->state.context +
                   " filter=" + (im->state.filter.supported ? "yes" : "no") +
                   " indexed=" + std::to_string(appMenu_.index().size());
        }
        const std::string path = appMenuStore_.pathForApp(f->appId);
        return "app=" + f->appId + " path=" + path + " curated=" + (appMenu_.curated() ? "yes" : "no") +
               " class=" + (appMenuCfg_ ? appMenuCfg_->appClass : std::string("none")) +
               " generated=" + (appMenuCfg_ && appMenuCfg_->generated ? "yes" : "no") +
               " by=" + (appMenuCfg_ && !appMenuCfg_->generatedBy.empty() ? appMenuCfg_->generatedBy : std::string("none")) +
               " shortcuts=" + std::to_string(appMenuCfg_ ? appMenuCfg_->shortcuts.size() : 0) +
               " trusted=" + (appMenuCfg_ && appMenuCfg_->shortcutsTrusted ? "yes" : "no") +
               " indexed=" + std::to_string(appMenu_.index().size());
    }
    if (what == "reset") {
        appMenuStoreEnsure();
        const Window *f = world.focused();
        if (!f) return "no focused window";
        const bool removed = appMenuStore_.resetApp(f->appId);
        appMenuCfg_.reset();
        appMenuDirty_ = true;
        return removed ? "reset (removed config)" : "reset (no config file)";
    }
    if (!what.empty()) return "usage: appmenu [read|run ID [confirm]|open ID|close|show|search Q|dump [FILE]|import FILE|generate [status|cancel]|config|reset|macro [status|cancel]|scan [deep|status|cancel]]";
    appMenuBuild();
    const std::string t = appMenu_.text();
    return "menu of " + (world.focused() ? appMenuName() : std::string("nothing")) + '\n' + t;
}

}  // namespace stillwater::iface
