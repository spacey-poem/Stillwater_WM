#pragma once
// One menu for the focused app, made by us from whatever the app gives up: the menu bar it exports
// (dbusmenu), the one it draws itself (AT-SPI2, read without opening it where the toolkit lists it),
// and its other controls. When a data-driven AppMenuConfig is supplied (services/app_menu_config.hpp),
// tree() stays compact and curated (File, Edit, View, ... with no Controls/More dump) while index()
// keeps every control, native menu entry, and macro searchable in O(N) over pre-folded strings.
//
// Every entry knows how it is run (AppMenuHow). The menu pill shows the tree, the command palette
// lists the curated tree and searches the full index, and `msg plugin appmenu` prints it.
// No D-Bus here: tests/app_menu_test.cpp.

#include "services/app_menu_config.hpp"
#include "services/atspi_reader.hpp"
#include "services/dbusmenu.hpp"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

// "Open…" and "open" are the same command.
std::string plainLabel(std::string_view label);

// Where a control goes in an app that has no menu bar or config. By its keys first (they read the
// same in every language), then by its words.
enum class MenuHome { App, File, Edit, View, Go, Tabs, Help, Controls };
MenuHome menuHomeOf(std::string_view role, std::string_view label, std::string_view keys);
const char *menuHomeTitle(MenuHome h);

struct AppMenuHow {
    enum Kind {
        None,
        Dbus,   // Event "clicked" on the app's dbusmenu
        Press,  // the control's press action, checked again first
        Open,   // it opens a menu in the app: what is in it comes as the submenu's items
        Leave,  // a menu that opened but can't be read: left open for the person
        Macro,  // multi-step recipe defined in AppMenuConfig (pass-1 primitives)
        Shell,  // compositor / window / bridge action ("window.minimize", ...)
        Keys,   // keyboard shortcut chord sequence ("Ctrl+K Ctrl+O")
    } kind = None;
    AtspiItem item;                 // Press, Open
    int dbusId = 0;                 // Dbus (when triggered through a curated alias id)
    std::vector<AppMenuStep> steps; // Macro
    AppMenuSafety safety = AppMenuSafety::Navigate;
    std::string action;             // Shell
    std::string keys;               // Keys
};

// One searchable row for the command palette / search box, pre-folded for fast filtering.
struct AppMenuIndexItem {
    int id = 0;
    std::string label;
    std::string path;      // breadcrumb ("File", "View › Freeze Cells", "Toolbar")
    std::string shortcut;  // "Ctrl+S"
    std::string role;      // "menu item", "button", "macro", "shell"
    std::string within;    // container context for disambiguation
    std::string source;    // "curated", "macro", "dbusmenu", "menubar", "control", "title", "shell"
    bool curated = false;
    bool enabled = true;
    bool submenu = false;
    int toggleState = -1;
    std::string foldLabel;
    std::string foldPath;
    std::string foldKeys;
    bool operator==(const AppMenuIndexItem &) const = default;
};

struct AppMenuSources {
    const MenuTree *dbus = nullptr;
    const AtspiTree *atspi = nullptr;
    const AppMenuConfig *config = nullptr;  // optional: curated mode (no Controls/More menu in tree())
    // What a control turned out to bring up when it was pressed before.
    std::function<AtspiOutcome::Kind(const AtspiItem &)> learned;
    bool canOpen = true;  // the core can close an app's menu again: without that, nothing is opened to be read
    std::string appName;
};

class AppMenu {
public:
    // True if the menu or search index changed. An entry keeps its id for as long as it is the same control.
    bool build(const AppMenuSources &from);
    void reset();  // another window

    const MenuTree &tree() const { return tree_; }                        // curated (when config set) or full fallback
    const MenuTree &own() const { return own_; }                          // only the menus the app has itself
    const std::vector<AppMenuIndexItem> &index() const { return index_; } // every runnable/searchable item
    bool curated() const { return curated_; }

    // Fast in-memory search over index() using pre-folded lowercase fields.
    std::vector<AppMenuIndexItem> search(std::string_view query, size_t limit = 0) const;

    AppMenuHow how(int id) const;
    std::string text() const;  // a line per entry: "[id] File > Save  Ctrl+S  <- atspi"

private:
    int idOf(const std::string &key, const AppMenuHow &how);
    MenuItem item(const AtspiItem &it, const AppMenuSources &from, int depth);
    MenuItem barItem(const AtspiMenuNode &n);
    void buildCurated(const AppMenuConfig &cfg, const AppMenuSources &from, const MenuTree &own, MenuTree &tree);
    void buildIndex(const AppMenuSources &from, const MenuTree &own, const MenuTree &tree);

    MenuTree tree_, own_;
    std::vector<AppMenuIndexItem> index_;
    bool curated_ = false;
    std::map<std::string, int> ids_;    // an entry's key -> its id
    std::map<int, AppMenuHow> hows_;    // of the present tree + index
    std::map<int, bool> dbusIds_;
    int next_ = 0;
};

}  // namespace stillwater::svc
