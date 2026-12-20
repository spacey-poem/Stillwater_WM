// The command palette's native providers (services/palette_native.hpp): each one owns a group,
// pushes its rows as the shell's providers did, and acts on its own picks. The shell's line for
// an owned group is dropped (paletteNativeOwns), so its Qt provider goes quiet without a change
// on its side; once every group is owned, the shell's SHELL_PALETTE pushes carry nothing.
//
//   Running Apps  (apps/runningappsprovider.cpp)  Switch to / Close / Force Exit per window
//   AppLauncher   (apps/internalappprovider.cpp)  every app; Open, its actions, Details
//   Chrome Tabs   (tools/chrome-tabs: the extension and its host) the extension's tabs (services/browser_tabs.cpp)
//   Plugins' own  each enabled plugin's group (sdk/wit/palette.wit; the scratchpad's is one):
//                 glue/ext_glue.cpp, asked after the palette has answered, timed
//   Settings      (system/settingsmodule.cpp): ipc/palette_settings.cpp
//   Downloads     (system/downloadsprovider.cpp): ipc/palette_library.cpp
//   This App      (system/appmenuprovider.cpp)    the focused app's window items and its
//                 dbusmenu tree (services/dbusmenu.hpp); only while the menu reader runs (the
//                 Skia menu pill's), the shell's AppMenu otherwise
//
// A provider with an `active` test owns its group only while it holds: the shell's line for the
// group is kept as it comes (paletteNativeShellLine), and the two are swapped as it turns.
//
// Recent is the plugin's too (paletteRecentRecord): a pick of a native row isn't sent to the
// shell at all; one of a group the shell still serves (a conditional provider that is off) is,
// as `palette activate`, for the shell's provider to carry out.
//
// Rows are rebuilt when the palette opens, when the shell resets, and (Running Apps) when a
// window comes, goes or is renamed.
//
//   msg plugin palette native   each native provider, its group and item count
#include "interface.hpp"

#include "services/palette_native.hpp"
#include "util/config.hpp"
#include "util/i18n.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <cctype>
#include <csignal>
#include <unistd.h>

namespace stillwater::iface {

namespace {
constexpr const char *kRunningPid = "plugin.running", *kRunningGroup = "Running Apps";
constexpr const char *kAppsPid = "plugin.apps", *kAppsGroup = "AppLauncher";
constexpr const char *kMenuPid = "plugin.appmenu", *kMenuGroup = "This App";
constexpr uint64_t kPrimeMs = 2000;  // submenus filled in this soon after the palette opened are asked too

// What the palette shows of a menu: no separators, nothing hidden, disabled or unlabelled.
bool menuShown(const svc::MenuItem &m) { return m.type != "separator" && m.visible && m.enabled && !m.label.empty(); }

// A check or radio item shows its state as its icon; else its own, or a submenu's or an action's.
std::string menuIcon(const svc::MenuItem &m) {
    if (m.toggleType == "checkmark") return m.toggleState == 1 ? "symbol:check_box" : "symbol:check_box_outline_blank";
    if (m.toggleType == "radio") return m.toggleState == 1 ? "symbol:radio_button_checked" : "symbol:radio_button_unchecked";
    if (!m.icon.empty()) return m.icon;
    return m.submenu ? "symbol:menu_open" : "symbol:bolt";
}

// Rows for a menu's items, their submenus' rows into `children` as it goes.
std::vector<svc::NativeEntry> menuRows(const std::vector<svc::MenuItem> &items, std::map<std::string, std::vector<svc::NativeEntry>> &children) {
    std::vector<svc::NativeEntry> out;
    for (const svc::MenuItem &m : items) {
        if (!menuShown(m)) continue;
        const std::string key = "m:" + std::to_string(m.id);
        if (m.submenu) {
            std::vector<svc::NativeEntry> sub = menuRows(m.items, children);
            // Not filled in yet (it is on AboutToShow): still a branch, so Enter descends.
            if (sub.empty()) sub.push_back({key + ":empty", "Nothing here yet", "", "symbol:hourglass_empty", ""});
            children[key] = std::move(sub);
            out.push_back({key, m.label, "", menuIcon(m), ""});
        } else {
            out.push_back({key, m.label, m.shortcut, menuIcon(m), "menu:" + std::to_string(m.id)});
        }
    }
    return out;
}

uint64_t toId(const std::string &s) { return std::strtoull(s.c_str(), nullptr, 10); }

std::string lower(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isBookmarkableChromeTitle(std::string_view title) {
    std::string t(title);
    for (const std::string_view suffix : {" - Google Chrome", " - Chromium", " - Brave"}) {
        if (const size_t pos = t.rfind(suffix); pos != std::string::npos) {
            t.resize(pos);
            break;
        }
    }
    while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
    if (t.empty()) return false;
    const std::string lt = lower(t);
    for (const std::string_view skip : {"settings", "extensions", "history", "downloads", "bookmarks", "new tab", "untitled"}) {
        if (lt == skip || lt.rfind(std::string(skip) + " - ", 0) == 0) return false;
    }
    return true;
}

bool hasAtspiBookmarkAction(const svc::AtspiTree &tree) {
    if (!tree.available) return false;
    for (const svc::AtspiItem &it : tree.items) {
        const std::string ln = lower(it.name);
        if (ln.rfind("bookmark this tab", 0) == 0 || ln.rfind("edit bookmark", 0) == 0) return true;
    }
    return false;
}

}  // namespace

void Interface::paletteNativeInit() {
    if (!paletteNatives_.empty()) return;
    auto add = [this](const char *pid, const char *group, std::function<svc::NativeRows()> build,
                      std::function<void(const std::string &)> activate, std::function<bool()> active = {}) {
        NativePalette n;
        n.pid = pid;
        n.group = group;
        n.build = std::move(build);
        n.activate = [activate = std::move(activate)](const std::string &, const std::string &a) { activate(a); };
        n.active = std::move(active);
        paletteNatives_.push_back(std::move(n));
    };
    add(kRunningPid, kRunningGroup, [this] { return paletteRunningRows(); }, [this](const std::string &a) { paletteRunningActivate(a); });
    add(kAppsPid, kAppsGroup, [this] { return paletteAppsRows(); }, [this](const std::string &a) { paletteAppsActivate(a); });
    add(svc::BrowserTabs::kPalettePid, "Chrome Tabs", [this] { return browserTabs_ ? browserTabs_->paletteRows() : svc::NativeRows{}; },
        [this](const std::string &a) { browserTabsPaletteActivate(a); });
    add("plugin.settings", "Settings", [this] { return paletteSettingsRows(); }, [](const std::string &) {});
    paletteNatives_.back().activate = [this](const std::string &item, const std::string &a) { paletteSettingsActivate(item, a); };
    add("plugin.downloads", "Downloads", [this] { return paletteDownloadsRows(); }, [this](const std::string &a) { paletteDownloadsActivate(a); });
    add(kMenuPid, kMenuGroup, [this] { return paletteAppMenuRows(); }, [this](const std::string &a) { paletteAppMenuActivate(a); },
        [this] { return menuBus_ != nullptr; });
    // Third-party plugins' commands (glue/ext_glue.cpp).
    add("plugin.ext", "Plugins", [this] { return extPaletteRows(); }, [this](const std::string &a) { extPaletteActivate(a); });
    add("plugin.languages", "Languages & Input", [this] { return paletteLanguageRows(); },
        [this](const std::string &a) { paletteLanguageActivate(a); });
}

bool Interface::paletteNativeOwns(const std::string &group) const {
    for (const NativePalette &n : paletteNatives_)
        if (n.group == group && (!n.active || n.active())) return true;
    return false;
}

bool Interface::paletteNativeShellLine(const std::string &group, const std::string &pid, std::string_view line) {
    for (NativePalette &n : paletteNatives_)
        if (n.group == group) {
            n.shell = std::string(line);
            n.shellPid = pid;
            return !n.active || n.active();
        }
    return false;
}

void Interface::paletteNativeRefresh(const std::string &pid) {
    paletteNativeInit();
    paletteEnsure();
    bool changed = false;
    for (NativePalette &n : paletteNatives_) {
        if (!pid.empty() && n.pid != pid) continue;
        if (n.active && !n.active()) {
            if (!n.on) continue;
            // Turned off: its rows go, the shell's (as it last sent them) come back.
            n.on = false;
            n.last.clear();
            changed = paletteModel_->feed("drop " + svc::paletteEnc(n.pid)) || changed;
            if (!n.shell.empty()) changed = paletteModel_->feed(n.shell) || changed;
            continue;
        }
        if (!n.on) {
            // Turned on (or first push): the shell's rows for the group go.
            n.on = true;
            if (!n.shellPid.empty()) changed = paletteModel_->feed("drop " + svc::paletteEnc(n.shellPid)) || changed;
        }
        const std::string line = svc::paletteProviderLine(n.pid, n.group, n.build());
        if (line == n.last) continue;  // the search re-runs on a push: only for a change
        n.last = line;
        changed = paletteModel_->feed(line) || changed;
    }
    if (!changed) return;
    palette_->modelChanged();
    paletteUiRefresh();
}

bool Interface::paletteNativeActivate(const std::string &pid, const std::string &item, const std::string &action) {
    if (pid.rfind("ext.", 0) == 0) {  // a plugin's own group (glue/ext_glue.cpp)
        extPalettePick(pid.substr(4), item, action);
        return true;
    }
    for (NativePalette &n : paletteNatives_)
        if (n.pid == pid) {
            n.activate(item, action);
            return true;
        }
    return false;
}

// A window came, went, changed its title or took the focus: Running Apps and This App follow.
void Interface::paletteNativeWindows() {
    if (!palette_) return;
    paletteNativeRefresh(kRunningPid);  // a push only when its rows changed
    paletteNativeRefresh(kMenuPid);
}

void Interface::paletteNativeOpened() {
    paletteNativeRefresh("");
    extPaletteSchedule();  // the plugins' groups, once this answer is out
    paletteOpenedAt_ = host.timeMs();
    const svc::AppAutomationMode mode = focusedAutomationMode();
    if (mode != svc::AppAutomationMode::DbusMenuPreload) paletteMenuPrimed_.clear();
    paletteMenuPrime(menuTree_.menus);
#ifdef MYSHELL_HAVE_SDBUS
    if (mode == svc::AppAutomationMode::AtspiScoped && atspiBus_) atspiBus_->refresh();
#endif
}

void Interface::paletteMenuPrime(const std::vector<svc::MenuItem> &items) {
#ifdef MYSHELL_HAVE_SDBUS
    if (!menuBus_) return;
    for (const svc::MenuItem &m : items) {
        if (!m.submenu || !menuShown(m)) continue;
        if (paletteMenuPrimed_.insert(m.id).second) menuBus_->aboutToShow(m.id);
        paletteMenuPrime(m.items);
    }
#else
    (void)items;
#endif
}

void Interface::paletteNativeMenu() {
    if (!palette_) return;
    paletteNativeRefresh(kMenuPid);
    // Submenus the first round filled in have their own to fill.
    if (paletteOpenedAt_ && host.timeMs() - paletteOpenedAt_ < kPrimeMs) paletteMenuPrime(menuTree_.menus);
}

// The app list was rescanned (services/apps.cpp's thread): AppLauncher follows.
void Interface::paletteNativeAppsPoll() {
    if (!apps_) apps_ = std::make_unique<svc::Apps>();  // the bar's when it's on; the palette's own otherwise
    if ( apps_->version() == paletteAppsVersion_) return;
    paletteAppsVersion_ = apps_->version();
    paletteNativeRefresh(kAppsPid);
}

std::string Interface::paletteNativeMsg() {
    paletteNativeInit();
    std::string o;
    for (const NativePalette &n : paletteNatives_) {
        if (n.active && !n.active()) {
            o += n.pid + " (" + n.group + "): off (the shell's rows)\n";
            continue;
        }
        size_t items = 0;
        if (!n.last.empty()) {
            const size_t a = n.last.find(' ', n.last.find(' ', n.last.find(' ') + 1) + 1);
            const std::string list = n.last.substr(a + 1, n.last.find(' ', a + 1) - a - 1);
            items = list == "-" ? 0 : size_t(std::count(list.begin(), list.end(), ';') + 1);
        }
        o += n.pid + " (" + n.group + "): " + std::to_string(items) + " items" + (n.last.empty() ? ", not pushed yet" : "") + '\n';
    }
    if (const Window *f = world.focused()) {
        o += "This App (" + f->appId + "): mode=" + svc::appAutomationModeName(focusedAutomationMode()) +
             ", primed=" + std::to_string(paletteMenuPrimed_.size()) + '\n';
    }
    return o + extPaletteMsg();
}

// ── Running Apps ── (as the shell's: one Switch to / Close / Force Exit row each per window)

svc::NativeRows Interface::paletteRunningRows() {
    svc::NativeRows r;
    std::set<uint32_t> components;
    for (auto &[name, c] : components_)
        if (c.pid) components.insert(c.pid);
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped() || w.pid == uint32_t(getpid()) || components.count(w.pid)) continue;
        const std::string sid = std::to_string(id), title = !w.title.empty() ? w.title : w.appId;
        r.items.push_back({"switch_" + sid, stillwater::i18n::tr("palette.running.switchTo", "Switch to") + ": " + title,
                           w.minimized() ? stillwater::i18n::tr("palette.running.switchMin", "Switch to window (minimized)")
                                         : stillwater::i18n::tr("palette.running.switchDetail", "Switch to window"),
                           w.appId, "switch:" + sid});
        r.items.push_back({"close_" + sid, stillwater::i18n::tr("common.close", "Close") + ": " + title,
                           stillwater::i18n::tr("palette.running.closeDetail", "Close window"), w.appId, "close:" + sid});
        r.items.push_back({"kill_" + sid, stillwater::i18n::tr("palette.running.forceExit", "Force Exit") + ": " + title,
                           stillwater::i18n::tr("palette.running.forceDetail", "Force exit application"), w.appId, "kill:" + sid});
    }
    return r;
}

void Interface::paletteRunningActivate(const std::string &action) {
    const size_t c = action.find(':');
    if (c == std::string::npos) return;
    const std::string verb = action.substr(0, c);
    const uint64_t id = toId(action.substr(c + 1));
    if (!world.windows.count(id)) return;
    if (verb == "switch") {
        host.setMinimized(id, false);
        host.activate(id);
    } else if (verb == "close") {
        closeWindow(id);  // watched: an app that ignores it gets the hung card
    } else if (verb == "kill") {
        forceQuitWindow(id);
    }
}

// ── AppLauncher ── (every app of the catalog; the context menu: Open, its actions, Details)

svc::NativeRows Interface::paletteAppsRows() {
    svc::NativeRows r;
    if (!apps_) apps_ = std::make_unique<svc::Apps>();  // owned group: never leave it empty for want of the list
    auto cat = apps_->get();
    if (!cat) return r;
    for (const svc::AppEntry &e : cat->apps) {
        const std::string icon = "image://appicon/" + (e.iconName.empty() ? e.key() : e.iconName);
        r.items.push_back({e.id, e.name, !e.comment.empty() ? e.comment : e.genericName, icon, e.id});
        std::vector<svc::NativeEntry> &ctx = r.ctx[e.id];
        ctx.push_back({"open", stillwater::i18n::tr("common.open", "Open"), "", "open_in_new", e.id});
        for (const svc::AppAction &a : e.actions) ctx.push_back({a.id, a.name, "", "subdirectory_arrow_right", "action:" + a.id + ":" + e.id});
        ctx.push_back({"details", stillwater::i18n::tr("common.details", "Details"), "", "info", "details:" + e.id});
    }
    return r;
}

void Interface::paletteAppsActivate(const std::string &action) {
    if (action.rfind("action:", 0) == 0) {
        const std::string rest = action.substr(7);
        const size_t sep = rest.find(':');
        if (sep != std::string::npos && sep > 0) launchAppAction(rest.substr(sep + 1), rest.substr(0, sep));
    } else if (action.rfind("details:", 0) == 0) {
        showAppDetails(action.substr(8));
    } else if (!action.empty()) {
        launchApp(action, "");
    }
}

// ── This App ── (as the shell's: the app-name branch with the window items, then its menus)

svc::AppAutomationMode Interface::focusedAutomationMode() {
    if (appAutomation_.iniPath().empty())
        appAutomation_.setIniPath(stillwater::account::configHome() + "/MyShell/TelemetryService.conf");
    appAutomation_.refreshIfNeeded();
    const Window *f = world.focused();
    return f ? appAutomation_.modeFor(f->appId) : svc::AppAutomationMode::DbusMenu;
}

svc::NativeRows Interface::paletteAppMenuRows() {
    svc::NativeRows r;
    const Window *f = world.focused();
    if (!f) {
        r.items.push_back({"none", "No app is focused", "Focus a window to use its menus", "symbol:desktop_windows", ""});
        return r;
    }
    // The app's name, as the menu bar names it.
    const bool shell = lower(f->appId).find("telemetry") != std::string::npos;
    const svc::AppEntry *app = nullptr;
    std::shared_ptr<const svc::AppCatalog> cat = apps_ ? apps_->get() : nullptr;
    if (!shell && cat) app = cat->findLoose(f->appId);
    std::string name = shell ? f->title : app ? app->name : std::string();
    if (name.empty()) {
        std::string id = f->appId;
        if (id.size() > 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) id.resize(id.size() - 8);
        id = id.substr(id.rfind('.') == std::string::npos ? 0 : id.rfind('.') + 1);
        name = id.empty() ? f->title : std::string(1, char(std::toupper(static_cast<unsigned char>(id[0])))) + id.substr(1);
    }
    if (name.empty()) name = shell ? "Settings" : "App";

    std::vector<svc::NativeEntry> &win = r.children["app"];
    if (!shell && app) win.push_back({"win:new", "New Window", "", "symbol:add", "win:new"});
    win.push_back({"win:minimize", "Minimize", "", "symbol:minimize", "win:minimize"});
    win.push_back({"win:close", "Close Window", "", "symbol:close", "win:close"});
    win.push_back({"win:quit", "Quit " + name, "", "symbol:power_settings_new", "win:quit"});
    r.items.push_back({"app", name, "Window", app && !app->iconName.empty() ? app->iconName : "symbol:apps", ""});

    const svc::AppAutomationMode mode = focusedAutomationMode();
    if (mode == svc::AppAutomationMode::Off) {
        r.items.push_back({"nomenu", "Automation off", "Menus disabled for " + name, "symbol:block", ""});
    } else if (mode == svc::AppAutomationMode::AtspiScoped) {
        if (menuTree_.available) {
            for (svc::NativeEntry &e : menuRows(menuTree_.menus, r.children)) r.items.push_back(std::move(e));
        }
        if (atspiTree_.available && !atspiTree_.items.empty()) {
            for (size_t i = 0; i < atspiTree_.items.size(); ++i) {
                const svc::AtspiItem &it = atspiTree_.items[i];
                const std::string desc = it.shortcut.empty() ? it.role : it.role + " · " + it.shortcut;
                r.items.push_back({"a:" + std::to_string(i), it.name, desc, "symbol:bolt", "atspi:" + std::to_string(i)});
            }
        } else if (!menuTree_.available) {
            if (atspiTree_.available) {
                r.items.push_back({"nomenu", "No UI actions", "No accessible actions found for " + name, "symbol:accessibility_new", ""});
            } else {
                r.items.push_back({"nomenu", "AT-SPI unavailable", name + " does not expose an accessibility tree", "symbol:accessibility_new", ""});
            }
        }
        if (svc::BrowserTabs::isBrowser(f->appId) && !hasAtspiBookmarkAction(atspiTree_) && isBookmarkableChromeTitle(f->title)) {
            r.items.push_back({"act:bookmark", "Bookmark This Tab", "Ctrl+D", "symbol:bookmark_add", "shortcut:ctrl+d"});
        }
    } else if (menuTree_.available) {
        for (svc::NativeEntry &e : menuRows(menuTree_.menus, r.children)) r.items.push_back(std::move(e));
    } else {
        r.items.push_back({"nomenu", "No menus", name + " doesn't share its menus", "symbol:menu", ""});
    }
    return r;
}

void Interface::paletteAppMenuActivate(const std::string &action) {
    if (action.rfind("menu:", 0) == 0) {
#ifdef MYSHELL_HAVE_SDBUS
        if (menuBus_) menuBus_->activate(std::atoi(action.c_str() + 5));
#endif
        return;
    }
    if (action.rfind("atspi:", 0) == 0) {
#ifdef MYSHELL_HAVE_SDBUS
        const size_t idx = std::strtoull(action.c_str() + 6, nullptr, 10);
        if (atspiBus_ && idx < atspiTree_.items.size()) {
            const svc::AtspiItem &it = atspiTree_.items[idx];
            atspiBus_->activate(it.bus, it.path, it.actionIndex);
        }
#endif
        return;
    }
    if (action.rfind("shortcut:", 0) == 0) {
        const Window *f = world.focused();
        if (!f) return;
        if (action == "shortcut:ctrl+d") {
            pendingShortcut_ = {f->id, 0x0064u, true};  // XK_d
            paletteShortcutTimer_ = host.timerStart(30, false);
        }
        return;
    }
    const Window *f = world.focused();
    if (!f) return;
    if (action == "win:new") {
        std::shared_ptr<const svc::AppCatalog> cat = apps_ ? apps_->get() : nullptr;
        if (const svc::AppEntry *app = cat ? cat->findLoose(f->appId) : nullptr) launchApp(app->id, "", true);
    } else if (action == "win:minimize") {
        host.setMinimized(f->id, true);
    } else if (action == "win:close") {
        closeWindow(f->id);
    } else if (action == "win:quit") {
        const std::string appId = f->appId;
        std::vector<uint64_t> ids;
        for (const auto &[id, w] : world.windows)
            if (w.mapped() && w.appId == appId) ids.push_back(id);
        for (uint64_t id : ids) closeWindow(id);
    }
}

bool Interface::paletteShortcutTimer(ms_handle t) {
    if (!t || t != paletteShortcutTimer_) return false;
    paletteShortcutTimer_ = 0;
    const Window *f = world.focused();
    if (!f || f->id != pendingShortcut_.windowId || pendingShortcut_.keysym == 0) return true;
    constexpr uint32_t kControlL = 0xffe3u;
    if (pendingShortcut_.ctrl) host.remoteInput(MS_REMOTE_KEYSYM, kControlL, true);
    host.remoteInput(MS_REMOTE_KEYSYM, pendingShortcut_.keysym, true);
    host.remoteInput(MS_REMOTE_KEYSYM, pendingShortcut_.keysym, false);
    if (pendingShortcut_.ctrl) host.remoteInput(MS_REMOTE_KEYSYM, kControlL, false);
    pendingShortcut_ = {};
    return true;
}

// ── Recent ── (CommandPaletteManager::recordRecent: newest first, one per row, at most 5; the
// model shows those from the last two days)

void Interface::paletteRecentRecord(const std::string &pid, const std::string &item) {
    paletteRecentFeed();  // loads the file first
    std::erase_if(paletteRecent_, [&](const RecentPick &r) { return r.pid == pid && r.item == item; });
    paletteRecent_.insert(paletteRecent_.begin(), {pid, item, int64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count())});
    if (paletteRecent_.size() > 5) paletteRecent_.resize(5);
    const std::string path = accountConfigPath("palette-recent");
    if (std::ofstream out(path + ".tmp"); out) {
        for (const RecentPick &r : paletteRecent_) out << r.ms << '\t' << svc::paletteEnc(r.pid) << '\t' << svc::paletteEnc(r.item) << '\n';
        out.close();
        std::rename((path + ".tmp").c_str(), path.c_str());
    }
    paletteRecentFeed();
}

// The model's `recent` line from the list (read from the file the first time).
void Interface::paletteRecentFeed() {
    if (!paletteRecentLoaded_) {
        paletteRecentLoaded_ = true;
        std::ifstream in(accountConfigPath("palette-recent"));
        for (std::string line; std::getline(in, line) && paletteRecent_.size() < 5;) {
            const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
            if (b == std::string::npos) continue;
            paletteRecent_.push_back({svc::pctDecodeField(line.substr(a + 1, b - a - 1)), svc::pctDecodeField(line.substr(b + 1)),
                                      std::atoll(line.substr(0, a).c_str())});
        }
    }
    if (!paletteModel_) return;
    std::string recs;
    for (const RecentPick &r : paletteRecent_)
        recs += (recs.empty() ? "" : ";") + svc::paletteEnc(r.pid) + ',' + svc::paletteEnc(r.item) + ',' + std::to_string(r.ms);
    const std::string line = "recent " + (recs.empty() ? std::string("-") : recs);
    if (paletteModel_->feed(line) && palette_) {
        palette_->modelChanged();
        paletteUiRefresh();
    }
}

}  // namespace stillwater::iface
