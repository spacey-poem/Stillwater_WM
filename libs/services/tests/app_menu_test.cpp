// The menu made for an app (services/app_menu.hpp): from its own menu bar, and from controls alone.
// The samples are what LibreOffice Calc, VS Code, Chrome and Nautilus gave.

#include "services/app_menu.hpp"
#include "services/app_menu_config.hpp"
#include "services/app_menu_gen.hpp"
#include "services/app_menu_keys.hpp"
#include "services/app_menu_runner.hpp"
#include "services/app_menu_scanner.hpp"
#include "services/app_menu_snapshot.hpp"
#include "services/internal_menu.hpp"
#include "util/json.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace stillwater::svc;

namespace {
int failures = 0;
void check(bool ok, const char *what) {
    if (!ok) std::printf("FAIL %s\n", what), ++failures;
}
#define CHECK(c) check((c), #c)

AtspiItem ctl(const char *label, const char *role = "button", const char *keys = "", bool popup = false, const char *within = "") {
    static int n = 0;
    AtspiItem it;
    it.bus = ":1.5", it.path = "/" + std::to_string(++n);
    it.name = it.label = label, it.role = role, it.shortcut = keys, it.popup = popup, it.within = within;
    return it;
}
AtspiMenuNode node(const char *label, const char *role, std::vector<AtspiMenuNode> kids = {}, const char *keys = "") {
    AtspiMenuNode n;
    n.item = ctl(label, role, keys);
    n.items = std::move(kids);
    return n;
}
const MenuItem *find(const std::vector<MenuItem> &in, std::initializer_list<const char *> path) {
    const std::vector<MenuItem> *at = &in;
    const MenuItem *m = nullptr;
    for (const char *p : path) {
        m = nullptr;
        for (const MenuItem &i : *at)
            if (i.label == p) m = &i;
        if (!m) return nullptr;
        at = &m->items;
    }
    return m;
}
std::string titles(const MenuTree &t) {
    std::string o;
    for (const MenuItem &m : t.menus) o += (o.empty() ? "" : ",") + m.label;
    return o;
}

void testHomes() {
    CHECK(menuHomeOf("button", "Neu", "Ctrl+N") == MenuHome::File);  // by its keys, in any language
    CHECK(menuHomeOf("button", "New Folder", "") == MenuHome::File);
    CHECK(menuHomeOf("button", "Newton", "") == MenuHome::Controls);
    CHECK(menuHomeOf("button", "Search", "") == MenuHome::Edit);
    CHECK(menuHomeOf("button", "Back", "") == MenuHome::Go);
    CHECK(menuHomeOf("button", "View Options", "") == MenuHome::View);
    CHECK(menuHomeOf("button", "Main Menu", "F10") == MenuHome::App);
    CHECK(menuHomeOf("page tab", "Close reading", "") == MenuHome::Tabs);
    CHECK(menuHomeOf("button", "7", "") == MenuHome::Controls);
    CHECK(plainLabel("Open…") == "open" && plainLabel("Open...") == "open");
}

// A menu bar read whole: kept as it is, the toolbar's own copies of it left out.
void testBar() {
    AtspiTree a;
    AtspiMenuNode sep;
    sep.separator = true;
    AtspiMenuNode bold = node("Bold", "check menu item", {}, "Ctrl+B");
    bold.toggle = 1;
    AtspiMenuNode off = node("Paste", "menu item");
    off.enabled = false;
    a.menuBar = {node("File", "menu", {node("New", "menu", {node("Spreadsheet", "menu item", {}, "Ctrl+N")}), sep, node("Save", "menu item", {}, "Ctrl+S")}),
                 node("Edit", "menu", {off, bold})};
    a.items = {ctl("Save"), ctl("Print Preview"), ctl("Sheet 1", "page tab")};
    AppMenuSources from;
    from.atspi = &a;
    AppMenu m;
    CHECK(m.build(from));
    CHECK(!m.build(from));
    CHECK(titles(m.tree()) == "File,Edit,Tabs,Controls");
    CHECK(titles(m.own()) == "File,Edit");
    const MenuItem *s = find(m.tree().menus, {"File", "New", "Spreadsheet"});
    CHECK(s && s->shortcut == "Ctrl+N" && m.how(s->id).kind == AppMenuHow::Press && m.how(s->id).item.name == "Spreadsheet");
    CHECK(find(m.tree().menus, {"File"})->items[1].type == "separator");
    CHECK(find(m.tree().menus, {"Edit", "Bold"})->toggleState == 1);
    CHECK(!find(m.tree().menus, {"Edit", "Paste"})->enabled);
    CHECK(!find(m.tree().menus, {"Controls", "Save"}) && find(m.tree().menus, {"Controls", "Print Preview"}));
    // The same control keeps its id when others come before it.
    const int id = s->id;
    a.menuBar[0].items.insert(a.menuBar[0].items.begin(), node("Wizards", "menu item"));
    CHECK(m.build(from) && find(m.tree().menus, {"File", "New", "Spreadsheet"})->id == id);
}

// dbusmenu: its ids are its own, also one where ours start.
void testDbus() {
    MenuTree d;
    d.available = true;
    MenuItem file, tab;
    file.id = 7, file.label = "File", file.submenu = true;
    tab.id = 1 << 29, tab.label = "New tab";
    file.items = {tab};
    d.menus = {file};
    AtspiTree a;
    a.items = {ctl("New Tab"), ctl("Reload"), ctl("Tab search", "button", "", true)};
    AppMenuSources from;
    from.dbus = &d, from.atspi = &a;
    AppMenu m;
    m.build(from);
    CHECK(titles(m.tree()) == "File,Controls");
    CHECK(m.how(1 << 29).kind == AppMenuHow::Dbus);
    const MenuItem *r = find(m.tree().menus, {"Controls", "Reload"});
    CHECK(r && r->id != 1 << 29 && m.how(r->id).kind == AppMenuHow::Press);
    CHECK(!find(m.tree().menus, {"Controls", "New Tab"}));
}

// No menu bar: ours, always in the same order; a menu is filled once it was opened.
void testMade() {
    AtspiTree a;
    const AtspiItem menu = ctl("Main Menu", "button", "F10", true), sort = ctl("View Options", "button", "", true);
    a.items = {ctl("Search"), ctl("Close", "button", "", false, "Home"), menu, sort, ctl("Back"), ctl("Star")};
    AppMenuSources from;
    from.atspi = &a, from.appName = "Files";
    AppMenu m;
    m.build(from);
    CHECK(titles(m.tree()) == "Menu,File,Edit,View,Go,Controls");
    CHECK(!m.own().available);
    CHECK(find(m.tree().menus, {"File", "Close (Home)"}));
    const int id = find(m.tree().menus, {"Menu"})->id;
    CHECK(m.how(id).kind == AppMenuHow::Open && find(m.tree().menus, {"Menu", "Opening…"}));
    a.levels = {{AtspiLevel::Menu, menu.key(), {ctl("Preferences", "menu item", "Ctrl+,")}}};
    CHECK(m.build(from) && find(m.tree().menus, {"Menu"})->id == id && find(m.tree().menus, {"Menu", "Preferences"})->shortcut == "Ctrl+,");
    a.levels[0].state = AtspiLevel::Unreadable;
    m.build(from);
    CHECK(m.how(find(m.tree().menus, {"Menu", "Continue in Files"})->id).kind == AppMenuHow::Leave);
    from.canOpen = false;  // an older core: pressed, not listed
    m.build(from);
    CHECK(m.how(find(m.tree().menus, {"Menu", "Main Menu"})->id).kind == AppMenuHow::Press);
    from.canOpen = true;
    from.learned = [](const AtspiItem &it) { return it.label == "Star" ? AtspiOutcome::Dialog : AtspiOutcome::None; };
    m.build(from);
    CHECK(find(m.tree().menus, {"Controls", "Star…"}));
}

// Electron's: the titles are there, the menus once they open.
void testTitles() {
    AtspiTree a;
    AtspiItem f = ctl("File", "menu item"), g = ctl("Go", "menu item");
    f.title = g.title = true;
    a.items = {f, g, ctl("Search")};
    AppMenuSources from;
    from.atspi = &a;
    AppMenu m;
    m.build(from);
    CHECK(titles(m.tree()) == "File,Go,Controls");
    CHECK(m.how(m.tree().menus[0].id).kind == AppMenuHow::Open);
    CHECK(!m.own().available);
}

void testConfigRoundTrip() {
    const AppMenuConfig tmpl = builtInAppMenuTemplate("browser");
    CHECK(!tmpl.empty() && tmpl.appClass == "browser");
    const std::string json = dumpAppMenuConfig(tmpl);
    AppMenuConfig parsed;
    std::string err;
    CHECK(parseAppMenuConfig(json, parsed, &err));
    CHECK(parsed.appClass == "browser");
    CHECK(parsed.menus.size() == tmpl.menus.size());
    CHECK(parsed == tmpl);

    CHECK(normalizeAppMenuId("org.gnome.Nautilus.desktop") == "org.gnome.nautilus");
    CHECK(normalizeAppMenuId("../Evil/App") == "evil_app");
}

void testClassifyAndStore() {
    CHECK(classifyAppMenu("google-chrome.desktop", "", nullptr, nullptr) == "browser");
    CHECK(classifyAppMenu("org.gnome.Nautilus", "", nullptr, nullptr) == "file-manager");
    CHECK(classifyAppMenu("libreoffice-calc.desktop", "", nullptr, nullptr) == "office");
    CHECK(classifyAppMenu("custom.app", "Network;WebBrowser;", nullptr, nullptr) == "browser");
    CHECK(classifyAppMenu("unknown.app", "", nullptr, nullptr) == "generic");

    AtspiTree a;
    a.items = {ctl("New Folder", "button", "Ctrl+Shift+N"), ctl("Back", "button", "Alt+Left"),
               ctl("Main Menu", "button", "F10", true), ctl("Search", "button", "Ctrl+F"), ctl("Star")};

    const std::string dir = "/tmp/sw-app-menu-test-" + std::to_string(::getpid());
    std::filesystem::remove_all(dir);
    AppMenuStore store;
    store.setConfigDir(dir);
    store.setClassDir(dir + "/classes");

    bool generated = false;
    auto cfg = store.get("org.gnome.Nautilus.desktop", "System;FileManager;", nullptr, &a, true, &generated);
    CHECK(cfg && generated && cfg->generated && cfg->appClass == "file-manager");
    CHECK(std::filesystem::exists(store.pathForApp("org.gnome.Nautilus.desktop")));

    // Second read uses cache / file and does not regenerate.
    bool gen2 = false;
    auto cfg2 = store.get("org.gnome.Nautilus.desktop", "", nullptr, &a, true, &gen2);
    CHECK(cfg2 && !gen2);

    // User edits are never overwritten.
    {
        AppMenuConfig custom = *cfg;
        custom.generated = false;
        custom.menus.resize(1);
        custom.menus[0].title = "Custom";
        CHECK(saveAppMenuConfig(store.pathForApp("org.gnome.Nautilus.desktop"), custom));
    }
    store.clearCache();
    auto cfg3 = store.get("org.gnome.Nautilus.desktop", "", nullptr, &a, true, &gen2);
    CHECK(cfg3 && !gen2 && !cfg3->generated && cfg3->menus.size() == 1 && cfg3->menus[0].title == "Custom");

    CHECK(store.resetApp("org.gnome.Nautilus.desktop"));
    CHECK(!std::filesystem::exists(store.pathForApp("org.gnome.Nautilus.desktop")));
    std::filesystem::remove_all(dir);
}

void testCuratedAndSearch() {
    // Office stress test: 750+ native menu bar items -> compact curated bar + full fast search index.
    AtspiTree a;
    std::vector<AtspiMenuNode> extra;
    for (int i = 0; i < 750; ++i) extra.push_back(node(("Extra Command " + std::to_string(i)).c_str(), "menu item"));
    extra.push_back(node("Pivot Table", "menu item"));
    a.menuBar = {
        node("File", "menu", {node("Open", "menu item", {}, "Ctrl+O"), node("Save", "menu item", {}, "Ctrl+S"),
                              node("Export as PDF", "menu item")}),
        node("Edit", "menu", {node("Undo", "menu item", {}, "Ctrl+Z"), node("Copy", "menu item", {}, "Ctrl+C")}),
        node("View", "menu", {node("Freeze Rows and Columns", "menu item"), node("Full Screen", "menu item", {}, "F11")}),
        node("Data", "menu", extra),
        node("Help", "menu", {node("About LibreOffice", "menu item")}),
    };
    a.items = {ctl("Unlisted Toolbar Button")};

    const AppMenuConfig tmpl = builtInAppMenuTemplate("office");
    const AppMenuConfig cfg = generateDefaultAppMenuConfig("libreoffice-calc", "office", nullptr, &a, tmpl);
    AppMenuSources from;
    from.atspi = &a;
    from.config = &cfg;
    AppMenu m;
    CHECK(m.build(from));
    CHECK(m.curated());
    CHECK(titles(m.tree()) == "File,Edit,View,Data,Help");  // no Controls/More bucket
    CHECK(!find(m.tree().menus, {"Controls"}));
    CHECK(m.index().size() > 750);

    const auto t0 = std::chrono::steady_clock::now();
    const auto hits = m.search("pivot", 10);
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(!hits.empty() && hits[0].label == "Pivot Table");
    CHECK(us < 16000);  // well within the 16 ms palette latency ceiling

    const auto toolbarHits = m.search("unlisted toolbar", 10);
    CHECK(!toolbarHits.empty() && toolbarHits[0].label == "Unlisted Toolbar Button");

    const auto keyHits = m.search("ctrl+s", 5);
    CHECK(!keyHits.empty() && keyHits[0].label == "Save");
}

void testCuratedDbusAndMacro() {
    MenuTree d;
    d.available = true;
    MenuItem file, newTab, reload;
    file.id = 1, file.label = "File", file.submenu = true;
    newTab.id = 42, newTab.label = "New Tab", newTab.shortcut = "Ctrl+T";
    reload.id = 43, reload.label = "Reload", reload.shortcut = "Ctrl+R";
    file.items = {newTab, reload};
    d.menus = {file};

    const AppMenuConfig tmpl = builtInAppMenuTemplate("browser");
    const AppMenuConfig cfg = generateDefaultAppMenuConfig("google-chrome", "browser", &d, nullptr, tmpl);
    AppMenuSources from;
    from.dbus = &d;
    from.config = &cfg;
    AppMenu m;
    CHECK(m.build(from));
    const MenuItem *curNew = find(m.tree().menus, {"File", "New Tab"});
    CHECK(curNew && m.how(curNew->id).kind == AppMenuHow::Dbus && m.how(curNew->id).dbusId == 42);
    // Same dbus target is not duplicated in index().
    int newTabCount = 0;
    for (const AppMenuIndexItem &it : m.index())
        if (plainLabel(it.label) == "new tab") ++newTabCount;
    CHECK(newTabCount == 1);

    // Macro entry in file-manager template resolves when its target control exists.
    AtspiTree fm;
    fm.items = {ctl("Main Menu", "button", "F10", true), ctl("New Folder", "button", "Ctrl+Shift+N")};
    const AppMenuConfig fmCfg = generateDefaultAppMenuConfig("org.gnome.Nautilus", "file-manager", nullptr, &fm,
                                                             builtInAppMenuTemplate("file-manager"));
    AppMenuSources fmFrom;
    fmFrom.atspi = &fm;
    fmFrom.config = &fmCfg;
    AppMenu fmMenu;
    CHECK(fmMenu.build(fmFrom));
    const MenuItem *macro = find(fmMenu.tree().menus, {"Help", "Main Menu"});
    CHECK(macro && fmMenu.how(macro->id).kind == AppMenuHow::Macro);
    CHECK(fmMenu.how(macro->id).steps.size() == 1 && fmMenu.how(macro->id).steps[0].op == AppMenuStep::Open);
}

void testMacroRunner() {
    AppMenuRunner runner;
    std::vector<std::string> log;
    bool timerArmed = false;
    int closeCount = 0;

    AppMenuRunnerOps ops;
    ops.press = [&](const AppMenuHow &t) -> std::string {
        log.push_back(t.kind == AppMenuHow::Dbus ? "dbus:" + std::to_string(t.dbusId) : "press:" + t.item.label);
        return {};
    };
    ops.open = [&](const AppMenuHow &t) -> bool {
        log.push_back("open:" + t.item.label);
        return true;
    };
    ops.closePopup = [&] { ++closeCount; };
    ops.shell = [&](std::string_view a) -> std::string {
        log.push_back("shell:" + std::string(a));
        return {};
    };
    ops.scroll = [&](std::string_view a) -> std::string {
        log.push_back("scroll:" + std::string(a));
        return {};
    };
    ops.armTimeout = [&] { timerArmed = true; };
    ops.cancelTimeout = [&] { timerArmed = false; };

    // 1. Multi-step async Open -> Press inside newly opened level.
    AtspiTree a;
    const AtspiItem menuBtn = ctl("Main Menu", "button", "F10", true);
    a.items = {menuBtn};
    AppMenuStep sOpen, sPress;
    sOpen.op = AppMenuStep::Open;
    sOpen.match.alt = {"Main Menu"};
    sPress.op = AppMenuStep::Press;
    sPress.match.alt = {"Keyboard Shortcuts"};
    CHECK(runner.start({sOpen, sPress}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    CHECK(runner.active() && timerArmed && log.size() == 1 && log[0] == "open:Main Menu");

    a.levels = {{AtspiLevel::Menu, menuBtn.key(), {ctl("Keyboard Shortcuts", "menu item")}}};
    CHECK(runner.onTreeUpdated(10, nullptr, &a));
    CHECK(!runner.active() && !timerArmed && closeCount == 0);
    CHECK(log.size() == 2 && log[1] == "press:Keyboard Shortcuts");

    // 2. Last-step Open leaves popup open (no timer, no closePopup).
    log.clear();
    CHECK(runner.start({sOpen}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    CHECK(!runner.active() && !timerArmed && closeCount == 0 && log.size() == 1 && log[0] == "open:Main Menu");

    // 3. Confirm safety gate refuses without allowConfirm, runs with allowConfirm = true.
    AppMenuStep sShell;
    sShell.op = AppMenuStep::Shell;
    sShell.action = "window.quit";
    CHECK(runner.start({sShell}, AppMenuSafety::Confirm, 10, nullptr, &a, ops, false) == "confirmation required");
    log.clear();
    CHECK(runner.start({sShell}, AppMenuSafety::Confirm, 10, nullptr, &a, ops, true).empty());
    CHECK(log.size() == 1 && log[0] == "shell:window.quit");

    // 4. Shell + Scroll sequence runs synchronously.
    AppMenuStep sScroll;
    sScroll.op = AppMenuStep::Scroll;
    sScroll.action = "top";
    log.clear();
    CHECK(runner.start({sScroll, sShell}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    CHECK(log.size() == 2 && log[0] == "scroll:top" && log[1] == "shell:window.quit");

    // 5. Timeout cancels and closes popup.
    a.levels.clear();
    CHECK(runner.start({sOpen, sPress}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    CHECK(runner.active() && timerArmed);
    runner.onTimeout();
    CHECK(!runner.active() && closeCount == 1 && runner.lastError() == "timed out waiting for menu");

    // 6. Focus change mid-macro cancels and closes popup.
    CHECK(runner.start({sOpen, sPress}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    CHECK(runner.onTreeUpdated(99, nullptr, &a));
    CHECK(!runner.active() && closeCount == 2 && runner.lastError() == "cancelled");

    // 7. Nested Open -> Open -> Press.
    log.clear();
    a.levels.clear();
    const AtspiItem subBtn = ctl("More Tools", "menu item", "", true);
    AppMenuStep sOpenSub, sPressLeaf;
    sOpenSub.op = AppMenuStep::Open;
    sOpenSub.match.alt = {"More Tools"};
    sPressLeaf.op = AppMenuStep::Press;
    sPressLeaf.match.alt = {"Inspect"};
    CHECK(runner.start({sOpen, sOpenSub, sPressLeaf}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    a.levels = {{AtspiLevel::Menu, menuBtn.key(), {subBtn}}};
    CHECK(runner.onTreeUpdated(10, nullptr, &a));
    CHECK(runner.active() && log.size() == 2 && log[1] == "open:More Tools");
    a.levels.push_back({AtspiLevel::Menu, subBtn.key(), {ctl("Inspect", "menu item")}});
    CHECK(runner.onTreeUpdated(10, nullptr, &a));
    CHECK(!runner.active() && log.size() == 3 && log[2] == "press:Inspect");

    // 8. Keys step dispatches shortcut sequence.
    ops.keys = [&](std::string_view k) -> std::string {
        log.push_back("keys:" + std::string(k));
        return {};
    };
    AppMenuStep sKeys;
    sKeys.op = AppMenuStep::Keys;
    sKeys.action = "Ctrl+K Ctrl+O";
    log.clear();
    CHECK(runner.start({sKeys}, AppMenuSafety::Navigate, 10, nullptr, &a, ops).empty());
    CHECK(log.size() == 1 && log[0] == "keys:Ctrl+K Ctrl+O");
}

void testShortcutParserAndScanner() {
    // Parser & canonicalization.
    CHECK(canonicalShortcut("ctrl+s") == "Ctrl+S");
    CHECK(canonicalShortcut("Ctrl+K Ctrl+O") == "Ctrl+K Ctrl+O");
    CHECK(canonicalShortcut("Ctrl++") == "Ctrl++");
    CHECK(canonicalShortcut("Ctrl+Alt+-") == "Ctrl+Alt+-");
    CHECK(canonicalShortcut("f11") == "F11");
    CHECK(canonicalShortcut("Ctrl+,") == "Ctrl+,");
    CHECK(parseShortcutSequence("Ctrl+K Ctrl+O").size() == 2);
    CHECK(parseShortcutSequence("Ctrl+Bogus").empty());
    CHECK(parseShortcutSequence("").empty());

    // Scanner walks VS Code-like lazy title menus (depth 1 and depth 2).
    AtspiTree code;
    AtspiItem f = ctl("File", "menu item"), v = ctl("View", "menu item");
    f.title = v.title = true;
    code.items = {f, v};

    std::vector<std::string> opened;
    int closed = 0;
    bool timer = false;
    std::vector<AppMenuShortcutItem> harvested;
    std::string scanErr;

    AppMenuScanner scanner;
    AppMenuScannerOps sops;
    sops.open = [&](const AtspiItem &it) {
        opened.push_back(it.label);
        return true;
    };
    sops.closePopup = [&] { ++closed; };
    sops.armTimeout = [&] { timer = true; };
    sops.cancelTimeout = [&] { timer = false; };
    sops.onDone = [&](std::vector<AppMenuShortcutItem> out, std::string err) {
        harvested = std::move(out);
        scanErr = std::move(err);
    };

    const AtspiItem openRecent = ctl("Open Recent", "menu item", "", true);
    CHECK(scanner.start(7, &code, sops, 2, 10).empty());
    CHECK(scanner.active() && timer && opened.size() == 1 && opened[0] == "File");

    AtspiItem fOpens = f;
    fOpens.popup = true;
    code.levels = {{AtspiLevel::Menu, fOpens.key(),
                    {ctl("New Text File", "menu item", "Ctrl+N"),
                     ctl("Open Folder…", "menu item", "Ctrl+K Ctrl+O"),
                     ctl("No Shortcut", "menu item"),
                     openRecent}}};
    CHECK(scanner.onTreeUpdated(7, &code));
    CHECK(closed == 1 && opened.size() == 2 && opened[1] == "View");

    AtspiItem vOpens = v;
    vOpens.popup = true;
    code.levels = {{AtspiLevel::Menu, vOpens.key(),
                    {ctl("Command Palette…", "menu item", "Ctrl+Shift+P"),
                     ctl("Invalid Key", "menu item", "Ctrl+BogusKey")}}};
    CHECK(scanner.onTreeUpdated(7, &code));
    // Submenu Open Recent queued at depth 2.
    CHECK(scanner.active() && opened.size() == 3 && opened[2] == "Open Recent");

    code.levels = {{AtspiLevel::Menu, openRecent.key(),
                    {ctl("Reopen Closed Editor", "menu item", "Ctrl+Shift+T")}}};
    CHECK(scanner.onTreeUpdated(7, &code));
    CHECK(!scanner.active() && !timer && scanErr.empty() && closed == 3);
    CHECK(harvested.size() == 4);

    // Config round-trip + AppMenu resolves closed menus from scanned shortcuts.
    AppMenuConfig cfg = builtInAppMenuTemplate("generic");
    cfg.shortcutsTrusted = true;
    cfg.shortcuts = harvested;
    AppMenuConfig parsed;
    CHECK(parseAppMenuConfig(dumpAppMenuConfig(cfg), parsed));
    CHECK(parsed.shortcutsTrusted && parsed.shortcuts.size() == 4);

    AppMenuSources from;
    from.atspi = &code;
    from.config = &parsed;
    AppMenu m;
    CHECK(m.build(from));
    const auto hits = m.search("open folder", 5);
    CHECK(!hits.empty() && hits[0].label == "Open Folder…" && m.how(hits[0].id).kind == AppMenuHow::Keys &&
          m.how(hits[0].id).keys == "Ctrl+K Ctrl+O");
    const auto palHits = m.search("command palette", 5);
    CHECK(!palHits.empty() && m.how(palHits[0].id).kind == AppMenuHow::Keys &&
          m.how(palHits[0].id).keys == "Ctrl+Shift+P");
}

void testSnapshotExport() {
    AtspiTree calc;
    AtspiItem mode = ctl("Basic", "radio button", "");
    mode.description = "Basic calculator mode";
    mode.checked = true;
    mode.selected = true;
    mode.hasBounds = true;
    mode.x = 12, mode.y = 48, mode.w = 90, mode.h = 32;
    mode.actions = {"Click"};

    AtspiItem zoom = ctl("Precision", "spin button", "");
    zoom.hasValue = true;
    zoom.val = 9, zoom.valMin = 0, zoom.valMax = 15, zoom.valStep = 1;

    AtspiItem secret = ctl("Password", "password text", "");
    secret.valueText = "super-secret";

    AtspiItem combo = ctl("Mode", "combo box", "");
    combo.valueText = std::string(180, 'x');  // capped at 120 chars

    calc.items = {mode, zoom, secret, combo};

    AppMenuSnapshotInput in;
    in.appId = "org.gnome.Calculator.desktop";
    in.appName = "Calculator";
    in.windowTitle = "Calculator";
    in.windowW = 360;
    in.windowH = 480;
    in.atspi = &calc;

    const std::string text = buildAppMenuSnapshotJson(in);
    const stillwater::json::Value root = stillwater::json::parse(text);
    CHECK(root.isObject());
    CHECK(root.str("schema") == "stillwater.app-menu-snapshot/v1");
    CHECK(text.find("super-secret") == std::string::npos);      // password omitted
    CHECK(text.find("Basic calculator mode") != std::string::npos);
    CHECK(text.find("\"bounds\": [12, 48, 90, 32]") != std::string::npos);
    CHECK(text.find("\"current\": 9") != std::string::npos);
    CHECK(text.find("\"checked\"") != std::string::npos);
    CHECK(text.find(std::string(121, 'x')) == std::string::npos);  // valueText capped
    CHECK(root.get("target_schema") != nullptr);
    const stillwater::json::Value *ctls = root.get("controls");
    CHECK(ctls && ctls->isArray() && ctls->a.size() == 3);  // secret excluded
}

void testValidateImportedConfig() {
    // Markdown-fenced LLM output with valid items, hallucinated items, bad keys, and bad shell op.
    const std::string raw = R"(Here is your menu:
```json
{
  "version": 1,
  "class": "utility",
  "generated": true,
  "generated_by": "llm",
  "menus": [
    {
      "title": "Mode",
      "items": [
        { "label": "Basic", "match": { "alt": ["Basic"] } },
        { "label": "Imaginary Mode", "match": { "alt": ["Does Not Exist"] } },
        { "type": "separator" },
        { "label": "Advanced", "match": { "alt": ["Advanced"] } }
      ]
    },
    {
      "title": "Edit",
      "items": [
        { "label": "Undo", "match": { "alt": ["Undo"] } },
        { "label": "Bad Macro", "kind": "macro", "steps": [ { "op": "keys", "action": "Ctrl+NotAKey" } ] },
        { "label": "Bad Shell", "kind": "macro", "steps": [ { "op": "shell", "action": "rm.rf" } ] },
        { "label": "Good Scroll", "kind": "macro", "steps": [ { "op": "scroll", "action": "top" } ] }
      ]
    },
    {
      "title": "Empty",
      "items": [
        { "label": "Ghost", "match": { "alt": ["Ghost"] } }
      ]
    }
  ]
}
```
Enjoy!)";

    const std::string extracted = extractJsonObject(raw);
    CHECK(!extracted.empty());
    AppMenuConfig cfg;
    CHECK(parseAppMenuConfig(extracted, cfg));
    CHECK(cfg.generatedBy == "llm");

    AtspiTree calc;
    calc.items = {ctl("Basic", "radio button"), ctl("Advanced", "radio button"), ctl("Undo", "button", "Ctrl+Z")};

    const AppMenuValidationStats st = validateAppMenuConfig(cfg, "org.gnome.Calculator.desktop", nullptr, &calc);
    CHECK(st.keptMenus == 2);
    CHECK(st.droppedMenus == 1);
    CHECK(st.keptItems == 4);  // Basic, Advanced, Undo, Good Scroll
    CHECK(st.droppedItems == 4);  // Imaginary Mode, Bad Macro, Bad Shell, Ghost
    CHECK(st.droppedInvalidKeys == 1);
    CHECK(cfg.appId == "org.gnome.calculator");
    CHECK(cfg.menus[0].title == "Mode" && cfg.menus[0].items.size() == 3);  // Basic, sep, Advanced
}

void testMenuGenHelpers() {
    const stillwater::json::Value schema = stillwater::json::parse(kAppMenuConfigSchema);
    CHECK(schema.isObject() && schema.str("type") == "object");
    const std::string prompt = buildAppMenuPrompt("{\"app\":{\"id\":\"calc\"}}");
    CHECK(prompt.find("STRICT GROUNDING") != std::string::npos);
    CHECK(prompt.find("\"id\":\"calc\"") != std::string::npos);
    const std::string agy = findAgyBinary();
    CHECK(!agy.empty() || !std::filesystem::exists("/home/akhil/.local/bin/agy"));

    std::string unwrapped, err;
    const char *env = R"({"status":"SUCCESS","response":"{\"version\":1}\n","structured_output":{"version":1,"menus":[{"title":"Mode","items":[]}]}})";
    CHECK(unwrapAgyJsonOutput(env, unwrapped, err) && unwrapped.find("\"Mode\"") != std::string::npos);
    const char *envFail = R"({"status":"ERROR","error":"timeout"})";
    CHECK(!unwrapAgyJsonOutput(envFail, unwrapped, err) && err.find("ERROR") != std::string::npos);
    const char *envRespOnly = R"({"status":"SUCCESS","response":"{\"version\":1,\"menus\":[]}"})";
    CHECK(unwrapAgyJsonOutput(envRespOnly, unwrapped, err) && unwrapped.find("\"menus\"") != std::string::npos);
}

void testInternalMenuProtocol() {
    InternalMenuState st;
    st.pid = 4321;
    st.app = "stillwater-files-neo";
    st.context = "folder";
    st.title = "Downloads";
    st.filter = {true, "pdf", "Filter Downloads…"};
    InternalMenuGroup g;
    g.title = "Folder";
    InternalMenuAction sep;
    sep.separator = true;
    g.items = {
        {"menu/newfolder", "New folder…", "create_new_folder", "Ctrl+Shift+N", true, false, false, -1},
        sep,
        {"menu/hidden", "Show hidden files", "visibility", "Ctrl+H", true, false, false, 1},
    };
    st.menus = {g};

    const std::string wire = dumpInternalMenuState(st);
    CHECK(wire.find('\n') == std::string::npos);  // single-line safe for myshell-wm.sock
    InternalMenuState parsed;
    CHECK(parseInternalMenuState(wire, parsed));
    CHECK(parsed == st);

    std::vector<std::string> actionIds;
    const MenuTree tree = buildInternalMenuTree(parsed, actionIds);
    CHECK(tree.available && tree.menus.size() == 1 && tree.menus[0].items.size() == 3);
    CHECK(tree.menus[0].id >= kInternalMenuFirstId);
    CHECK(actionIds[size_t(tree.menus[0].id - kInternalMenuFirstId)] == "");  // top group id
    CHECK(actionIds[size_t(tree.menus[0].items[0].id - kInternalMenuFirstId)] == "menu/newfolder");
    CHECK(tree.menus[0].items[2].toggleState == 1);
    CHECK(isInternalMenuApp("stillwater-files-neo"));
    CHECK(isInternalMenuApp("myshell-files-neo"));
    CHECK(isInternalMenuApp("stillwater-settings"));
    CHECK(!isInternalMenuApp("org.gnome.Calculator"));
}

void testShortcutsOnlyMenu() {
    // 1. Keymap hint discovery reads safe keymap text files and skips secrets/binaries.
    const std::string cfgDir = "/tmp/sw-keymap-test-" + std::to_string(::getpid());
    std::filesystem::remove_all(cfgDir);
    std::filesystem::create_directories(cfgDir + "/blender/4.2/config");
    {
        std::ofstream km(cfgDir + "/blender/4.2/config/my_keymap.py");
        km << "# custom keymap\n('transform.translate', 'G', 'PRESS')\n";
        std::ofstream sec(cfgDir + "/blender/4.2/config/auth_token.json");
        sec << "{\"secret\":\"do-not-leak\"}\n";
    }
    const std::string hints = findAppKeymapHints("org.blender.Blender", "Blender", cfgDir);
    CHECK(hints.find("transform.translate") != std::string::npos);
    CHECK(hints.find("do-not-leak") == std::string::npos);
    std::filesystem::remove_all(cfgDir);

    const std::string prompt = buildAppMenuShortcutPrompt("org.blender.Blender", "Blender", "Blender", hints);
    CHECK(prompt.find("NO accessibility") != std::string::npos);
    CHECK(prompt.find("transform.translate") != std::string::npos);
    CHECK(prompt.find("shortcuts_trusted") != std::string::npos);

    // 2. Shortcuts-only config validates cleanly with zero AT-SPI and zero dbusmenu.
    const char *blenderJson = R"json({
      "version": 1,
      "app_id": "blender",
      "class": "media",
      "generated": true,
      "generated_by": "llm-shortcuts",
      "shortcuts_trusted": true,
      "menus": [
        {
          "title": "File",
          "items": [
            { "label": "Save", "kind": "macro", "steps": [ { "op": "keys", "action": "ctrl+s" } ] }
          ]
        },
        {
          "title": "Object",
          "items": [
            { "label": "Grab / Move", "kind": "macro", "steps": [ { "op": "keys", "action": "G" } ] },
            { "label": "Bad Chord", "kind": "macro", "steps": [ { "op": "keys", "action": "Ctrl+NopeKey" } ] },
            { "label": "Bad Press", "kind": "macro", "steps": [ { "op": "press", "match": { "alt": ["Missing"] } } ] }
          ]
        }
      ],
      "shortcuts": [
        { "label": "Extrude", "path": "Mesh", "keys": "E" },
        { "label": "Render Image", "path": "Render", "keys": "F12" },
        { "label": "Broken", "path": "Mesh", "keys": "Ctrl+Fake" }
      ]
    })json";

    AppMenuConfig cfg;
    CHECK(parseAppMenuConfig(blenderJson, cfg));
    const AppMenuValidationStats st = validateAppMenuConfig(cfg, "org.blender.Blender", nullptr, nullptr);
    CHECK(st.keptMenus == 2);
    CHECK(st.keptItems == 2);   // Save, Grab / Move
    CHECK(st.droppedItems == 2);  // Bad Chord, Bad Press
    CHECK(cfg.shortcuts.size() == 2);  // Extrude, Render Image (Broken dropped)
    CHECK(st.droppedInvalidKeys == 2);

    // 3. AppMenu builds curated tree and searchable shortcut index with zero live sources.
    AppMenuSources from;
    from.config = &cfg;
    AppMenu m;
    CHECK(m.build(from));
    CHECK(m.curated() && titles(m.tree()) == "File,Object");
    const auto renderHits = m.search("render", 5);
    CHECK(!renderHits.empty() && renderHits[0].label == "Render Image" &&
          m.how(renderHits[0].id).kind == AppMenuHow::Keys && m.how(renderHits[0].id).keys == "F12");
    const auto extrudeHits = m.search("extrude", 5);
    CHECK(!extrudeHits.empty() && m.how(extrudeHits[0].id).kind == AppMenuHow::Keys &&
          m.how(extrudeHits[0].id).keys == "E");
}
}  // namespace

int main() {
    testHomes();
    testBar();
    testDbus();
    testMade();
    testTitles();
    testConfigRoundTrip();
    testClassifyAndStore();
    testCuratedAndSearch();
    testCuratedDbusAndMacro();
    testMacroRunner();
    testShortcutParserAndScanner();
    testSnapshotExport();
    testValidateImportedConfig();
    testMenuGenHelpers();
    testInternalMenuProtocol();
    testShortcutsOnlyMenu();
    if (!failures) std::puts("ok");
    return failures ? 1 : 0;
}
