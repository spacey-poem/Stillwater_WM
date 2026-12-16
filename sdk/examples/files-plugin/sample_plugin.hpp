#pragma once

#include "plugin.hpp"
#include "ui/kit/controls.hpp"

#include <string>
#include <vector>

namespace stillwater::sdk {

namespace kit = stillwater::ui::kit;

// Example files-neo plugin (a cloud place with its own scheme):
// - Adds a "Sample Cloud" place under the Cloud sidebar section
// - Serves virtual paths under "sample://"
// - Provides breadcrumbs, details-panel metadata, context menu actions, and a Settings page
class SampleFilesPlugin : public files::FilesPlugin {
public:
    SampleFilesPlugin();
    ~SampleFilesPlugin() override = default;

    std::string id() const override { return "sample-cloud"; }
    std::string displayName() const override { return "Sample Cloud"; }
    std::string version() const override { return "1.0.0"; }
    std::string sidebarSection() const override { return "Cloud"; }

    std::vector<files::PlaceItem> sidebarPlaces() override;
    bool canHandle(const std::string &path) const override;
    bool load(const std::string &path, bool showHidden) override;
    const std::vector<files::FileItem> &items() const override { return items_; }
    std::vector<files::Crumb> crumbs(const std::string &path) const override;
    bool refresh() override;

    void panelExtras(kit::Ui &ui, const files::FileItem &item, float &y,
                     float panelX, float pad, float innerW) override;
    std::vector<files::MenuItem> contextMenuItems(
        const std::vector<std::string> &paths, const std::string &currentDir) override;
    bool executeAction(const std::string &actionId,
                       const std::vector<std::string> &paths,
                       const std::string &currentDir) override;

    void onServiceStart() override;

    std::vector<files::SettingsPage> settingsPages() const override;
    void renderSettingsPage(kit::Ui &ui, const std::string &pageId,
                            kit::Box b, float scrollY) override;
    bool handleSettingsEvent(const kit::Event &e, const std::string &pageId) override;

private:
    std::string lastPath_;
    bool autoConnect_ = true;
    bool showSamplePlace_ = true;
    std::vector<files::FileItem> items_;
};

} // namespace stillwater::sdk
