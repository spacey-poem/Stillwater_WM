#include "util/session_apps.hpp"

#include "util/icons.hpp"

#include <atomic>
#include <mutex>

namespace stillwater::iface {

namespace {
std::mutex mu;
std::vector<SessionApp> list;
std::atomic<uint64_t> version{1};

bool same(const SessionApp &a, const SessionApp &b) {
    return a.id == b.id && a.name == b.name && a.comment == b.comment && a.icon == b.icon && a.exec == b.exec;
}
}  // namespace

void setSessionApps(std::vector<SessionApp> apps) {
    std::lock_guard<std::mutex> lk(mu);
    bool changed = apps.size() != list.size();
    for (size_t i = 0; !changed && i < apps.size(); ++i) changed = !same(apps[i], list[i]);
    if (!changed) return;
    list = std::move(apps);
    version.fetch_add(1);
    // The icon caches (ui::AppIcons, window frames, the core's app icons) look again only at a new
    // iconEpoch(): an app whose icon came or changed (a glyph tile drawn after a reload) is shown.
    iconsChanged();
}

std::vector<SessionApp> sessionApps() {
    std::lock_guard<std::mutex> lk(mu);
    return list;
}

uint64_t sessionAppsVersion() { return version.load(); }

bool findSessionApp(const std::string &id, SessionApp &out) {
    if (id.rfind("sw.", 0) != 0) return false;
    std::string key = id;
    if (key.size() > 8 && key.compare(key.size() - 8, 8, ".desktop") == 0) key.resize(key.size() - 8);
    std::lock_guard<std::mutex> lk(mu);
    for (const SessionApp &a : list)
        if (a.id == key) {
            out = a;
            return true;
        }
    return false;
}

}  // namespace stillwater::iface
