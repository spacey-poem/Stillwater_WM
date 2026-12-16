#include "sample_plugin.hpp"

#include "ui/kit/paint.hpp"

#include <cstdio>

namespace stillwater::sdk {

namespace {
constexpr const char *kScheme = "sample://";
} // namespace

SampleFilesPlugin::SampleFilesPlugin() = default;

std::vector<files::PlaceItem> SampleFilesPlugin::sidebarPlaces() {
    if (!showSamplePlace_) return {};
    files::PlaceItem place;
    place.id = "sample-cloud/root";
    place.section = sidebarSection();
    place.name = "Sample Cloud";
    place.icon = "cloud";
    place.path = kScheme;
    place.subtitle = "SDK virtual filesystem";
    return {place};
}

bool SampleFilesPlugin::canHandle(const std::string &path) const {
    return path.rfind(kScheme, 0) == 0;
}

bool SampleFilesPlugin::load(const std::string &path, bool showHidden) {
    if (!canHandle(path)) return false;
    lastPath_ = path;
    items_.clear();

    if (path == kScheme || path == "sample:///") {
        files::FileItem docs;
        docs.name = "Documents";
        docs.path = "sample://Documents";
        docs.icon = "folder";
        docs.isDir = true;
        docs.kind = "Folder";
        docs.modified = "Today";
        docs.source = "Sample Cloud";
        items_.push_back(docs);

        files::FileItem note;
        note.name = "welcome.txt";
        note.path = "sample://welcome.txt";
        note.icon = "description";
        note.kind = "Plain text";
        note.mime = "text/plain";
        note.size = "1.2 KB";
        note.sizeBytes = 1200;
        note.modified = "Today";
        note.source = "Sample Cloud";
        items_.push_back(note);
    } else if (path == "sample://Documents") {
        files::FileItem spec;
        spec.name = "sdk-notes.md";
        spec.path = "sample://Documents/sdk-notes.md";
        spec.icon = "description";
        spec.kind = "Markdown document";
        spec.mime = "text/markdown";
        spec.size = "4.8 KB";
        spec.sizeBytes = 4800;
        spec.modified = "Today";
        spec.source = "Sample Cloud";
        items_.push_back(spec);
    }

    if (showHidden) {
        files::FileItem hidden;
        hidden.name = ".sample-meta";
        hidden.path = path + (path.back() == '/' ? "" : "/") + ".sample-meta";
        hidden.icon = "settings";
        hidden.isHidden = true;
        hidden.kind = "Hidden file";
        hidden.size = "128 B";
        hidden.sizeBytes = 128;
        items_.push_back(hidden);
    }
    return true;
}

std::vector<files::Crumb> SampleFilesPlugin::crumbs(const std::string &path) const {
    std::vector<files::Crumb> out;
    out.push_back({"Sample Cloud", kScheme});
    if (path == "sample://Documents") {
        out.push_back({"Documents", "sample://Documents"});
    }
    return out;
}

bool SampleFilesPlugin::refresh() {
    if (lastPath_.empty()) return false;
    return load(lastPath_, false);
}

void SampleFilesPlugin::panelExtras(kit::Ui &ui, const files::FileItem &item, float &y,
                                    float panelX, float pad, float innerW) {
    if (!canHandle(item.path)) return;
    const auto &P = ui.pal();
    kit::text(ui, "Provider: Sample Cloud (SDK)", panelX + pad, y + 14.f,
              kit::type::labelMedium, P.primary);
    y += 26.f;
}

std::vector<files::MenuItem> SampleFilesPlugin::contextMenuItems(
    const std::vector<std::string> &paths, const std::string &currentDir) {
    if (!canHandle(currentDir) && (paths.empty() || !canHandle(paths.front()))) {
        return {};
    }
    return {
        {.id = "sample/refresh", .label = "Sync Sample Cloud", .icon = "refresh"},
    };
}

bool SampleFilesPlugin::executeAction(const std::string &actionId,
                                      const std::vector<std::string> &paths,
                                      const std::string &currentDir) {
    if (actionId == "sample/refresh") {
        refresh();
        wake();
        return true;
    }
    return false;
}

void SampleFilesPlugin::onServiceStart() {
    if (autoConnect_) {
        std::fprintf(stderr, "sample-cloud: service started (auto-connect enabled)\n");
    }
}

std::vector<files::SettingsPage> SampleFilesPlugin::settingsPages() const {
    return {{"sample-cloud", "Sample Cloud", "cloud"}};
}

void SampleFilesPlugin::renderSettingsPage(kit::Ui &ui, const std::string &pageId,
                                             kit::Box b, float scrollY) {
    if (pageId != "sample-cloud") return;
    const auto &P = ui.pal();
    float y = b.y - scrollY;
    const float x = b.x;

    kit::text(ui, "Sample Cloud Plugin", x, y + 22.f, kit::type::titleLarge, P.colorOnSurface);
    y += 38.f;
    kit::text(ui, "Reference external files-neo plugin built with the Stillwater SDK.",
              x, y + 14.f, kit::type::bodyMedium, P.colorOnSurfaceVariant);
    y += 36.f;

    kit::text(ui, "Show in sidebar", x, y + 18.f, kit::type::bodyLarge, P.colorOnSurface);
    kit::toggleSwitch(ui, "sample/settings/show_sidebar", b.x + b.w - kit::kSwitchW, y,
                      showSamplePlace_);
    y += 44.f;

    kit::pillButton(ui, "sample/settings/open", x, y, {
        .text = "Open Sample Cloud",
        .icon = "folder_open",
        .variant = kit::PillVariant::Tonal,
    });
}

bool SampleFilesPlugin::handleSettingsEvent(const kit::Event &e, const std::string &pageId) {
    if (pageId != "sample-cloud") return false;
    if (e.is("sample/settings/show_sidebar")) {
        showSamplePlace_ = !showSamplePlace_;
        wake();
        return true;
    }
    if (e.is("sample/settings/open")) {
        navigate(kScheme);
        return true;
    }
    return false;
}

} // namespace stillwater::sdk

STILLWATER_FILES_PLUGIN(stillwater::sdk::SampleFilesPlugin)
