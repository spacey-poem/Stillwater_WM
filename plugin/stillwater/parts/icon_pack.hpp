// A bar's icons for the apps (manifest barStyles[].sealed.appIcons; docs/plugins.md "App icons"): which picture an app has while that
// bar is in use. A list in the package's assets/:
//
//   { "format": 1,
//     "tile": { "corner": 0.225, "margin": 0.05, "icon": 0.68, "light": "#fafafa", "dark": "#333336" },
//     "icons": { "firefox.svg": ["firefox", "org.mozilla.firefox"], ... } }     pictures beside the list, the names each stands for
//
// An app is looked for by its id, then by the name of its icon, in any case. What isn't there is never a gap: with "tile", the app's own icon
// on a tile like the others (as it is if it's one already); without, or when that can't be made, its own icon as it is; with none of its
// own, "", and who draws it puts its letter there (kit::letterIcon). A picture that is missing, too large, can't be read or
// shows nothing counts as not there.
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace stillwater::iface {

class IconPack {
public:
    // Null and `why`: not a list. Tiles are kept in `cache` (a folder made when it's needed).
    static std::shared_ptr<IconPack> load(const std::string &packageDir, const std::string &file, const std::string &cache, std::string &why);

    // As setIconStandIn asks (util/icons.hpp): "" the app's own. On any thread.
    std::string pathFor(const std::string &appId, const std::string &iconName, const std::string &own);

    // The names it has, for `msg`.
    size_t size() const { return names_.size(); }

private:
    struct Tile {
        float corner = 0.225f, margin = 0.05f, icon = 0.68f;  // parts of the picture's side, but corner: of the tile's
        uint32_t light = 0xfffafafa, dark = 0xff333336;       // argb; dark for an icon that is light itself
    };
    std::string listed(const std::string &name);
    std::string tiled(const std::string &own) const;

    std::map<std::string, std::string> names_;  // lowered -> file
    std::optional<Tile> tile_;
    std::string cache_, look_;                  // look_: what of the tile a kept picture was made with
    std::mutex mu_;
    std::map<std::string, bool> good_;          // file -> it shows something
};

}  // namespace stillwater::iface
