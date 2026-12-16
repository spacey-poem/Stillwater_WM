#pragma once

#include "plugin.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace settings {

struct PluginRecord {
    std::string id;
    std::string title;
    std::string version;
    std::string path;
    std::string pageId;
    std::string groupId;
    int position = 100;
    uint32_t requiredCaps = 0;
    bool loaded = false;
    bool disabled = false;
    std::string statusReason;
};

class PluginRegistry {
public:
    PluginRegistry() = default;
    ~PluginRegistry() = default;

    PluginRegistry(const PluginRegistry &) = delete;
    PluginRegistry &operator=(const PluginRegistry &) = delete;
    PluginRegistry(PluginRegistry &&) = default;
    PluginRegistry &operator=(PluginRegistry &&) = default;

    // Validates spec + API version and registers the plugin if safe.
    bool add(std::unique_ptr<SettingsPlugin> plugin, SettingsHost &host, const std::string &sourcePath = {});

    SettingsPlugin *findByPageId(const std::string &pageId) const;
    const std::vector<std::unique_ptr<SettingsPlugin>> &plugins() const { return plugins_; }
    const std::vector<PluginRecord> &records() const { return records_; }

    // Loads external .so plugins from trusted directories with strict ownership/permission checks.
    void loadTrustedPlugins(SettingsHost &host);

    static std::string disabledFilePath();
    static bool isPluginDisabled(const std::string &idOrStem);
    static bool setPluginDisabled(const std::string &idOrStem, bool disabled);

private:
    std::vector<std::unique_ptr<SettingsPlugin>> plugins_;
    std::unordered_map<std::string, SettingsPlugin *> byPageId_;
    std::vector<PluginRecord> records_;
};

} // namespace settings
