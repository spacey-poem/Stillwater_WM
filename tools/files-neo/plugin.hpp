#pragma once

#include "fs_model.hpp"
#include "ui/kit/ui.hpp"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace files {

namespace kit = stillwater::ui::kit;

struct MenuItem {
    std::string id;
    std::string label;
    std::string icon;
    std::string shortcut;
    bool destructive = false;
    bool separator = false;
    bool checked = false;
};

// A folder on disk a plugin names (a vault's mount point): the address bar shows its name and the
// folders inside ("Vault (me@example.com) › Taxes"), the navigation tree a root of its own. API v2.
struct NamedRoot {
    std::string path;  // the folder, no trailing slash
    std::string name;
    std::string icon;  // a Material symbol name
};

struct SettingsPage {
    std::string id;
    std::string title;
    std::string icon;
};

class FilesPlugin {
public:
    // v2 appended namedRoots(); v1 plugins still load (the host asks them nothing past v1).
    static constexpr int kApiVersion = 2;
    static constexpr int kMinApiVersion = 1;

    virtual ~FilesPlugin() = default;

    // Identity & versioning
    virtual std::string id() const = 0;
    virtual std::string displayName() const = 0;
    virtual std::string version() const { return "1.0.0"; }
    virtual int apiVersion() const { return kApiVersion; }

    // Wake / Redraw callback from host
    void setWakeCallback(std::function<void()> wake) { wake_ = std::move(wake); }
    void wake() { if (wake_) wake_(); }

    // Navigation callback from host
    void setNavigateCallback(std::function<void(const std::string &path)> nav) { navigate_ = std::move(nav); }
    void navigate(const std::string &path) { if (navigate_) navigate_(path); }

    // Sidebar integration
    virtual std::string sidebarSection() const { return "Cloud"; }
    virtual std::vector<PlaceItem> sidebarPlaces() { return {}; }

    // Navigation & virtual/special path handling
    virtual bool canHandle(const std::string &path) const { return false; }
    virtual bool load(const std::string &path, bool showHidden) { return false; }
    virtual const std::vector<FileItem> &items() const {
        static const std::vector<FileItem> empty;
        return empty;
    }
    virtual std::vector<Crumb> crumbs(const std::string &path) const { return {}; }
    virtual bool refresh() { return false; }

    // Detail panel extras (rendered in details panel below metadata)
    virtual void panelExtras(kit::Ui &ui, const FileItem &item, float &y, float panelX, float pad, float innerW) {}

    // Context menu items
    virtual std::vector<MenuItem> contextMenuItems(const std::vector<std::string> &paths, const std::string &currentDir) { return {}; }

    // Action execution (from context menu or panel interaction)
    virtual bool executeAction(const std::string &actionId, const std::vector<std::string> &paths, const std::string &currentDir) { return false; }

    // Per-frame tick (for asynchronous updates / auth callbacks)
    virtual void tick() {}

    // Service startup hook (called once by --service at session start)
    virtual void onServiceStart() {}

    // Settings page support
    virtual std::vector<SettingsPage> settingsPages() const { return {}; }
    virtual void renderSettingsPage(kit::Ui &ui, const std::string &pageId, kit::Box b, float scrollY) {}
    virtual bool handleSettingsEvent(const kit::Event &e, const std::string &pageId) { return false; }
    virtual bool settingsKey(uint32_t sym, uint32_t mods, const std::string &utf8, const std::string &pageId) { return false; }
    virtual bool settingsTextInput(const std::string &text, const std::string &pageId) { return false; }

    // Modal Overlay support (e.g. Vault PIN unlock dialog)
    virtual bool hasOverlay() const { return false; }
    virtual void renderOverlay(kit::Ui &ui, float winW, float winH) {}
    virtual bool handleOverlayEvent(const kit::Event &e, bool down) { return false; }
    virtual bool key(uint32_t sym, uint32_t mods, const std::string &utf8) { return false; }
    virtual bool textInput(const std::string &text) { return false; }

    // ── API v2 (keep new virtuals below here, appended: a v1 plugin's vtable ends above) ──

    // The folders on disk this plugin names now (mounted vaults): cheap, asked every frame.
    virtual std::vector<NamedRoot> namedRoots() const { return {}; }

protected:
    std::function<void()> wake_;
    std::function<void(const std::string &path)> navigate_;
};

} // namespace files

// Export macro for external runtime-loaded files-neo plugins (.so).
// Built plugins are discovered from ~/.local/share/stillwater/files-plugins/
// and /usr/local/lib/stillwater/files-plugins/.
#define STILLWATER_FILES_PLUGIN(ClassName)                                         \
    extern "C" __attribute__((visibility("default")))                              \
    files::FilesPlugin *stillwater_files_plugin_create() {                         \
        return new ClassName();                                                    \
    }
