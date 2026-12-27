#pragma once
// Data-driven configuration for curated per-app menus (services/app_menu.hpp).
// Class templates (data/app-menus/classes/*.json) define the compact File, Edit, View, ...
// skeleton for a class of applications; per-app files (~/.config/stillwater/app-menus/<id>.json)
// are lazily generated from the class template + what the app actually exposes, then loaded and
// cached in memory so command palette searches never touch disk.
//
// Pure C++20, no D-Bus: tests/app_menu_test.cpp.

#include "services/atspi_reader.hpp"
#include "services/dbusmenu.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::svc {

enum class AppMenuSafety {
    Read,
    Navigate,
    Edit,
    Confirm,
};

const char *appMenuSafetyName(AppMenuSafety s);
bool parseAppMenuSafety(std::string_view text, AppMenuSafety &out);

struct AppMenuMatcher {
    std::string source;            // "" (any), "dbusmenu", "menubar", "control", "title", "atspi"
    std::string role;              // optional role filter ("button", "menu item", "page tab", ...)
    std::vector<std::string> alt;  // normalized label / synonyms (exact match preferred)
    std::string keys;              // optional shortcut ("Ctrl+Shift+N"), checked first for locale safety
    std::string within;            // optional container context hint
    std::string path;              // optional breadcrumb hint ("File > Export as PDF")

    bool empty() const {
        return source.empty() && role.empty() && alt.empty() && keys.empty() && within.empty() && path.empty();
    }
    bool operator==(const AppMenuMatcher &) const = default;
};

struct AppMenuStep {
    enum Op { Press, Open, Shell, Scroll, Keys, Unknown };
    Op op = Press;
    AppMenuMatcher match;  // Press, Open
    std::string action;    // Shell ("window.minimize"), Scroll ("top"), or Keys ("Ctrl+K Ctrl+O")
    bool operator==(const AppMenuStep &) const = default;
};

const char *appMenuStepOpName(AppMenuStep::Op op);
bool parseAppMenuStepOp(std::string_view text, AppMenuStep::Op &out);

struct AppMenuEntryDef {
    enum Kind { Item, Separator, Submenu, Macro };
    Kind kind = Item;
    std::string label;
    AppMenuMatcher match;
    bool openNative = false;  // for Submenu: fill dynamically by opening the matched popup/title
    std::vector<AppMenuStep> steps;
    AppMenuSafety safety = AppMenuSafety::Navigate;
    std::vector<AppMenuEntryDef> items;
    bool operator==(const AppMenuEntryDef &) const = default;
};

struct AppMenuGroupDef {
    std::string title;
    std::vector<AppMenuEntryDef> items;
    bool operator==(const AppMenuGroupDef &) const = default;
};

struct AppMenuSearchDef {
    bool includeNativeMenus = true;
    bool includeUnlisted = true;
    int maxResults = 0;  // 0 = unlimited
    bool operator==(const AppMenuSearchDef &) const = default;
};

// An entry discovered by the AT-SPI menu/shortcut map builder (e.g., VS Code's lazy-filled menus).
struct AppMenuShortcutItem {
    std::string label;  // "Open Folder…"
    std::string path;   // "File" or "File > Open Recent"
    std::string keys;   // "Ctrl+K Ctrl+O"
    std::string role;   // "menu item"
    bool operator==(const AppMenuShortcutItem &) const = default;
};

struct AppMenuConfig {
    int version = 1;
    std::string appId;
    std::string appClass;     // "browser", "file-manager", "office", "editor", "terminal", "media", "chat", "generic"
    bool generated = false;
    std::string generatedBy;  // "template", "scan", "llm", "user", or ""
    bool shortcutsTrusted = false;  // true when shortcuts may be dispatched directly via MS_REMOTE_KEYSYM
    AppMenuSearchDef search;
    std::vector<AppMenuGroupDef> menus;
    std::vector<AppMenuShortcutItem> shortcuts;

    bool empty() const { return menus.empty(); }
    bool operator==(const AppMenuConfig &) const = default;
};

struct AppMenuValidationStats {
    int keptMenus = 0;
    int keptItems = 0;
    int droppedMenus = 0;
    int droppedItems = 0;
    int droppedInvalidKeys = 0;
};

// Strips optional markdown code fences or prose around the outermost JSON object.
std::string extractJsonObject(std::string_view text);

// Validates and sanitizes an LLM- or user-generated AppMenuConfig against live sources:
//   - Drops items/macros referencing controls that don't exist in dbus/atspi/shortcuts.
//   - Drops invalid key chord sequences, unknown shell actions, and invalid scroll directions.
//   - Enforces compactness limits (maxMenus, maxItemsPerMenu) and trims stray separators.
AppMenuValidationStats validateAppMenuConfig(AppMenuConfig &cfg, std::string_view appId,
                                             const MenuTree *dbus, const AtspiTree *atspi,
                                             const std::vector<AppMenuShortcutItem> &fallbackShortcuts = {},
                                             int maxMenus = 6, int maxItemsPerMenu = 15);

// Lowercase, strips ".desktop", and removes characters unsafe for a filename.
std::string normalizeAppMenuId(std::string_view appId);

// Parse / serialize a config JSON document (util/json.hpp).
bool parseAppMenuConfig(std::string_view jsonText, AppMenuConfig &out, std::string *error = nullptr);
std::string dumpAppMenuConfig(const AppMenuConfig &cfg);
bool loadAppMenuConfig(const std::string &path, AppMenuConfig &out);
bool saveAppMenuConfig(const std::string &path, const AppMenuConfig &cfg);

// What kind of app this is, using: known app IDs -> .desktop Categories -> exposed control hints -> "generic".
std::string classifyAppMenu(std::string_view appId, std::string_view desktopCategories,
                            const MenuTree *dbus, const AtspiTree *atspi);

// Built-in starter class templates ("browser", "file-manager", "office", "generic").
AppMenuConfig builtInAppMenuTemplate(std::string_view appClass);

// True if there is at least one real menu entry or control to generate a config from.
bool appMenuSourcesHaveContent(const MenuTree *dbus, const AtspiTree *atspi);

// Resolves a class template against the live sources, writing resolved source/role/path hints
// and dropping slots that don't exist in this app (except shell steps).
AppMenuConfig generateDefaultAppMenuConfig(std::string_view appId, std::string_view appClass,
                                           const MenuTree *dbus, const AtspiTree *atspi,
                                           const AppMenuConfig &tmpl);

// Matches one entry's matcher against a candidate label/keys/role/source/within/path.
// Returns 0 for no match, higher for stronger match.
int appMenuMatchScore(const AppMenuMatcher &m, std::string_view source, std::string_view role,
                      std::string_view label, std::string_view keys, std::string_view within,
                      std::string_view path);

// Loads and mtime-caches class templates and per-app JSON configs, lazily creating a default
// per-app file on first read. Designed for O(1) lookups after first load (16 ms palette budget).
class AppMenuStore {
public:
    void setConfigDir(std::string dir);
    void setClassDir(std::string dir);
    const std::string &configDir() const { return configDir_; }
    const std::string &classDir() const { return classDir_; }

    std::string pathForApp(std::string_view appId) const;
    std::string pathForClass(std::string_view appClass) const;

    // Class template from <classDir>/<appClass>.json if present, else built-in fallback.
    std::shared_ptr<const AppMenuConfig> classTemplate(std::string_view appClass);

    // Returns the cached/loaded per-app config. If none exists on disk and `allowGenerate` is true
    // and sources have content, generates and writes a default config file once.
    // Returns nullptr if no config exists and none could be generated.
    std::shared_ptr<const AppMenuConfig> get(std::string_view appId, std::string_view desktopCategories,
                                             const MenuTree *dbus, const AtspiTree *atspi,
                                             bool allowGenerate = true, bool *didGenerate = nullptr);

    // Deletes the per-app JSON file and drops its cache entry so it regenerates next read.
    bool resetApp(std::string_view appId);
    void clearCache();

private:
    struct Cached {
        int64_t stamp = -1;  // -1: unchecked, 0: absent on disk
        std::shared_ptr<const AppMenuConfig> cfg;
    };

    std::string configDir_;
    std::string classDir_;
    std::map<std::string, Cached> apps_;
    std::map<std::string, Cached> classes_;
};

}  // namespace stillwater::svc
