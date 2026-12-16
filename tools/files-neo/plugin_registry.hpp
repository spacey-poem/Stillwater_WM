#pragma once

#include "plugin.hpp"
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace files {

class PluginRegistry {
public:
    PluginRegistry() = default;
    ~PluginRegistry() = default;

    PluginRegistry(const PluginRegistry &) = delete;
    PluginRegistry &operator=(const PluginRegistry &) = delete;
    PluginRegistry(PluginRegistry &&) = default;
    PluginRegistry &operator=(PluginRegistry &&) = default;

    void add(std::unique_ptr<FilesPlugin> plugin) {
        if (!plugin) return;
        if (plugin->apiVersion() < FilesPlugin::kMinApiVersion || plugin->apiVersion() > FilesPlugin::kApiVersion) {
            std::fprintf(stderr, "files-neo: skipping plugin '%s' (API v%d, this Files takes v%d..v%d)\n",
                         plugin->id().c_str(), plugin->apiVersion(), FilesPlugin::kMinApiVersion,
                         FilesPlugin::kApiVersion);
            return;
        }
        if (wake_) plugin->setWakeCallback(wake_);
        if (navigate_) plugin->setNavigateCallback(navigate_);
        plugins_.push_back(std::move(plugin));
    }

    void setWakeCallback(std::function<void()> wake) {
        wake_ = std::move(wake);
        for (auto &p : plugins_) {
            p->setWakeCallback(wake_);
        }
    }

    void setNavigateCallback(std::function<void(const std::string &path)> nav) {
        navigate_ = std::move(nav);
        for (auto &p : plugins_) {
            p->setNavigateCallback(navigate_);
        }
    }

    FilesPlugin *findForPath(const std::string &path) const {
        for (const auto &p : plugins_) {
            if (p->canHandle(path)) {
                return p.get();
            }
        }
        return nullptr;
    }

    // Every plugin's named folders (API v2 plugins only)
    std::vector<NamedRoot> namedRoots() const {
        std::vector<NamedRoot> out;
        for (const auto &p : plugins_) {
            if (p->apiVersion() < 2) continue;
            for (NamedRoot &r : p->namedRoots()) {
                while (r.path.size() > 1 && r.path.back() == '/') r.path.pop_back();
                if (!r.path.empty() && r.path[0] == '/') out.push_back(std::move(r));
            }
        }
        return out;
    }

    // The named folder path is in (the innermost), if any
    bool namedRootFor(const std::string &path, NamedRoot *out) const {
        bool found = false;
        for (NamedRoot &r : namedRoots()) {
            if (path != r.path && path.rfind(r.path + "/", 0) != 0) continue;
            if (!found || r.path.size() > out->path.size()) *out = std::move(r);
            found = true;
        }
        return found;
    }

    const std::vector<std::unique_ptr<FilesPlugin>> &plugins() const {
        return plugins_;
    }

    bool empty() const { return plugins_.empty(); }

    std::vector<std::pair<FilesPlugin*, SettingsPage>> allSettingsPages() const {
        std::vector<std::pair<FilesPlugin*, SettingsPage>> res;
        for (const auto &p : plugins_) {
            for (const auto &sp : p->settingsPages()) {
                res.emplace_back(p.get(), sp);
            }
        }
        return res;
    }

    FilesPlugin *findPluginForPage(const std::string &pageId) const {
        for (const auto &p : plugins_) {
            for (const auto &sp : p->settingsPages()) {
                if (sp.id == pageId) return p.get();
            }
        }
        return nullptr;
    }

    void tick() {
        for (auto &p : plugins_) {
            p->tick();
        }
    }

    void onServiceStart() {
        for (auto &p : plugins_) {
            p->onServiceStart();
        }
    }

    bool executeAction(const std::string &actionId, const std::vector<std::string> &paths, const std::string &currentDir) {
        for (auto &p : plugins_) {
            if (p->executeAction(actionId, paths, currentDir)) {
                return true;
            }
        }
        return false;
    }

    bool hasOverlay() const {
        for (const auto &p : plugins_) {
            if (p->hasOverlay()) return true;
        }
        return false;
    }

    void renderOverlay(kit::Ui &ui, float winW, float winH) {
        for (const auto &p : plugins_) {
            if (p->hasOverlay()) {
                p->renderOverlay(ui, winW, winH);
                return;
            }
        }
    }

    bool handleOverlayEvent(const kit::Event &e, bool down) {
        for (const auto &p : plugins_) {
            if (p->hasOverlay()) {
                if (p->handleOverlayEvent(e, down)) return true;
            }
        }
        return false;
    }

    bool key(uint32_t sym, uint32_t mods, const std::string &utf8) {
        for (const auto &p : plugins_) {
            if (p->hasOverlay()) {
                if (p->key(sym, mods, utf8)) return true;
            }
        }
        return false;
    }

    bool textInput(const std::string &text) {
        for (const auto &p : plugins_) {
            if (p->hasOverlay()) {
                if (p->textInput(text)) return true;
            }
        }
        return false;
    }

private:
    std::vector<std::unique_ptr<FilesPlugin>> plugins_;
    std::function<void()> wake_;
    std::function<void(const std::string &path)> navigate_;
};

// Factory declaration
PluginRegistry createPluginRegistry();

} // namespace files
