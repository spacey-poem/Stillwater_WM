#pragma once

#include "plugin.hpp"
#include "plugins/cloud_mounts.hpp"
#include "plugins/draw.hpp"
#include "plugins/oauth_listener.hpp"
#include "plugins/package.hpp"
#include "stillwater/swr.h"

#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace swapp {
class Net;
}

namespace files {

// A FilesPlugin backed by a sandboxed WebAssembly component (world files-plugin, files.wasm).
class WasmFilesPlugin final : public FilesPlugin, public stillwater::plugins::draw::Owner {
public:
    WasmFilesPlugin(stillwater::plugins::Package pkg,
                    uint32_t grantedPerms,
                    std::vector<stillwater::plugins::NetRule> netRules);
    ~WasmFilesPlugin() override;

    bool valid() const { return plugin_ != nullptr; }
    const std::string &loadError() const { return loadError_; }

    // FilesPlugin
    std::string id() const override { return id_; }
    std::string displayName() const override { return displayName_; }
    std::string version() const override { return pkg_.manifest.version; }
    std::string sidebarSection() const override { return sidebarSection_; }

    std::vector<PlaceItem> sidebarPlaces() override;
    std::vector<NamedRoot> namedRoots() const override;
    bool canHandle(const std::string &path) const override;
    bool load(const std::string &path, bool showHidden) override;
    const std::vector<FileItem> &items() const override { return items_; }
    std::vector<Crumb> crumbs(const std::string &path) const override;
    bool refresh() override;

    void panelExtras(kit::Ui &ui, const FileItem &item, float &y, float panelX, float pad, float innerW) override;
    std::vector<MenuItem> contextMenuItems(const std::vector<std::string> &paths, const std::string &currentDir) override;
    bool executeAction(const std::string &actionId, const std::vector<std::string> &paths, const std::string &currentDir) override;

    void tick() override;
    void onServiceStart() override;

    std::vector<SettingsPage> settingsPages() const override;
    void renderSettingsPage(kit::Ui &ui, const std::string &pageId, kit::Box b, float scrollY) override;
    bool handleSettingsEvent(const kit::Event &e, const std::string &pageId) override;
    bool settingsKey(uint32_t sym, uint32_t mods, const std::string &utf8, const std::string &pageId) override;
    bool settingsTextInput(const std::string &text, const std::string &pageId) override;

    // draw::Owner
    stillwater::plugins::draw::Surface *surface(uint64_t cookie) const override;
    const stillwater::ui::Theme &theme() const override;
    bool blinded() const override { return !pkg_.system; }  // a third party: the reference palette (draw.hpp)
    float windowRadius() const override { return 12.f; }
    float scale() const override { return lastScale_; }
    stillwater::ui::Gpu *gpu() const override { return lastGpu_; }
    uint64_t nowMs() const override;
    swr_status call(const char *what, const std::function<swr_status()> &f) override;
    void log(int severity, const std::string &line) override;
    void frameWanted(stillwater::plugins::draw::Surface &s) override { s.wantsFrame = true; wake(); }
    void closeWanted(stillwater::plugins::draw::Surface &s) override { s.closeAsked = true; }
    void copyText(const std::string &text) override;
    bool openUrl(std::string_view url, std::string &err);
    int32_t handleFilesHost(uint32_t op, const swr_str *args, size_t nArgs, uint32_t limit, swr_out *out, swr_out *err);

private:
    struct Timer {
        uint32_t id = 0;
        uint32_t intervalMs = 0;
        bool repeat = false;
        std::chrono::steady_clock::time_point due;
    };

    struct PageState {
        std::unique_ptr<stillwater::plugins::draw::Surface> surface;
        float contentH = 0.f;
        float lastWidth = 0.f;
    };

    void initHostCallbacks();
    void loadWasm();
    void pumpTimers();
    void pumpHttp();
    void startHelper(const std::string &bin, const std::string &accountId, const std::string &mp, const std::string &tokenJson);
    PageState *ensurePage(const std::string &pageId);

    stillwater::plugins::Package pkg_;
    uint32_t grantedPerms_ = 0;
    std::vector<stillwater::plugins::NetRule> netRules_;
    std::unique_ptr<stillwater::plugins::SettingsStore> settings_;
    std::unique_ptr<swapp::Net> net_;

    swr_host host_{};
    swr_plugin *plugin_ = nullptr;
    std::string loadError_;
    bool inCall_ = false;
    stillwater::ui::Theme defaultTheme_{};
    const stillwater::ui::Theme *lastTheme_ = nullptr;
    float lastScale_ = 1.f;
    stillwater::ui::Gpu *lastGpu_ = nullptr;

    std::string id_;
    std::string displayName_;
    std::string sidebarSection_ = "Cloud";
    std::vector<FileItem> items_;
    std::vector<SettingsPage> cachedPages_;
    std::map<std::string, PageState> pages_;

    // Timers
    std::chrono::steady_clock::time_point startTime_;
    uint32_t nextTimerId_ = 1;
    std::vector<Timer> timers_;

    cloud::OAuthListener oauth_;
    cloud::Claims claims_;  // the accounts this package signed in

    // Mount helper worker state
    std::mutex helperMu_;
    std::set<std::string> helperStarting_;
    std::map<std::string, std::string> helperErrors_;
    std::vector<std::thread> helperThreads_;
    std::atomic<bool> shuttingDown_{false};
    uint8_t kvKey_[32]{};
    bool haveKvKey_ = false;
    uint64_t kvRetryAt_ = 0;
};

} // namespace files
