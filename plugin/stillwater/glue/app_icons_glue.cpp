// The apps' icons while a plugin's bar is in use (parts/icon_pack.hpp): which pack is in force. Wherever the shell shows an app it asks
// iconPathFor, so the dock, the launcher, the switcher, a carried window and its flight all change together; the apps themselves
// (Settings' lists) keep the system's.
#include "interface.hpp"
#include "styles/bar_style_registry.hpp"
#include "parts/icon_pack.hpp"
#include "plugins/image.hpp"
#include "plugins/package.hpp"
#include "util/account.hpp"
#include "util/icons.hpp"

#include <algorithm>
#include <sys/stat.h>

namespace stillwater::iface {

void Interface::appIconsLook(bool remake) {
    // Looked at again only when the bar, or something about packages, changed.
    const bool there = barStyles_ && pluginBarStyle(settings_.barStyle) && barStyles_->find(settings_.barStyle);
    std::string seen = there ? settings_.barStyle : std::string();
    const auto add = [&](const std::string &path) {
        struct stat s{};
        if (::stat(path.c_str(), &s) == 0) seen += '\n' + std::to_string(s.st_mtim.tv_sec) + '.' + std::to_string(s.st_mtim.tv_nsec);
    };
    if (there) {
        add(plugins::enabledPath());
        if (!iconsList_.empty()) add(iconsList_);
        if (!iconsPackage_.empty()) add(plugins::settingsPath(iconsPackage_));
        for (const std::string &d : plugins::image::folders()) add(d);
        for (const std::string &d : plugins::packageRoots()) add(d);
    }
    if (seen == iconsSeen_) return;
    iconsSeen_ = seen;

    std::string want, why;
    std::shared_ptr<IconPack> pack;
    const std::string had = iconsPackage_;
    iconsPackage_.clear(), iconsList_.clear();
    if (there)
        for (const auto &p : plugins::discover())
            for (const auto &b : p.manifest.barStyles) {
                std::string id = "ext-" + p.manifest.id;
                std::replace(id.begin(), id.end(), '.', '-');
                if (!p.error.empty() || id + "-" + b.id != settings_.barStyle || b.hints.appIcons.empty()) continue;
                iconsPackage_ = p.manifest.id, iconsList_ = p.dir + "/" + b.hints.appIcons;
                if (!b.hints.appIconsSetting.empty()) {
                    plugins::SettingsStore store(p.manifest, plugins::settingsPath(p.manifest.id));
                    store.load();
                    if (const auto v = store.get(b.hints.appIconsSetting); v && v->kind == plugins::Value::Boolean && !v->b) continue;
                }
                want = p.dir + "\n" + b.hints.appIcons + "\n" + p.manifest.version;
                struct stat s{};
                if (::stat(iconsList_.c_str(), &s) == 0) want += "\n" + std::to_string(s.st_mtim.tv_sec) + "." + std::to_string(s.st_mtim.tv_nsec);
                if (want == iconsInForce_) continue;
                pack = IconPack::load(p.dir, b.hints.appIcons, account::cacheHome() + "/stillwater/app-icons", why);
                if (pack) host.info("app icons: " + p.manifest.id + "'s, " + std::to_string(pack->size()) + " names");
                else host.warn("app icons: " + p.manifest.id + ": " + why + ": the apps keep their own");
            }
    if (iconsPackage_ != had) iconsSeen_ = "-", houseSoon(0);  // its settings are looked at from now on
    if (want == iconsInForce_) return;
    iconsInForce_ = want;
    if (pack) setIconStandIn([pack](const std::string &app, const std::string &icon, const std::string &own) { return pack->pathFor(app, icon, own); });
    else setIconStandIn(nullptr);
    // The core's icon nodes, and a bar that is up, have the old ones.
    iconsSentCheck();
    for (const auto &[id, w] : world.windows)
        if (!w.appId.empty() && !iconsSent_.count(w.appId))
            if (const std::string path = iconPathFor(w.appId); !path.empty()) host.appIcon(w.appId, path), iconsSent_.insert(w.appId);
    if (remake && skiaBar_) skiaBarRemake();
}

}  // namespace stillwater::iface
