#include "bar_widget_registry.hpp"
#include "trusted_so.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::bar {
namespace {

using CreateBarWidgetFn = BarWidgetPlugin *(*)();

using trusted::isSafeId;

bool isSafeSvg(const std::string &svg) {
    if (svg.empty()) return true;
    if (svg.size() > 65536) return false;
    size_t i = 0;
    while (i < svg.size() && std::isspace(static_cast<unsigned char>(svg[i]))) ++i;
    if (svg.compare(i, 4, "<svg") != 0) return false;
    if (svg.find("<!DOCTYPE") != std::string::npos || svg.find("<!ENTITY") != std::string::npos) return false;
    return true;
}

void tryLoadWidget(BarWidgetRegistry &reg, BarWidgetHost &host, const std::string &key) {
    void *handle = ::dlopen(key.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::fprintf(stderr, "stillwater-bar: failed to load %s: %s\n", key.c_str(), ::dlerror());
        return;
    }
    auto *createFn = reinterpret_cast<CreateBarWidgetFn>(::dlsym(handle, "stillwater_bar_widget_create"));
    if (!createFn) {
        std::fprintf(stderr, "stillwater-bar: %s missing stillwater_bar_widget_create\n", key.c_str());
        ::dlclose(handle);
        return;
    }
    std::unique_ptr<BarWidgetPlugin> widget(createFn());
    if (!reg.add(std::move(widget), host)) {
        ::dlclose(handle);
    }
}

} // namespace

std::string BarWidgetRegistry::ensureStorageDir(const std::string &widgetId) {
    if (!isSafeId(widgetId)) return {};
    std::filesystem::path base;
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        base = std::filesystem::path(xdg) / "stillwater" / "widgets" / widgetId;
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        base = std::filesystem::path(home) / ".local" / "share" / "stillwater" / "widgets" / widgetId;
    } else {
        return {};
    }
    std::error_code ec;
    std::filesystem::create_directories(base, ec);
    if (ec) return {};
    ::chmod(base.c_str(), 0700);
    return base.string();
}

bool BarWidgetRegistry::add(std::unique_ptr<BarWidgetPlugin> plugin, BarWidgetHost &host) {
    if (!plugin) return false;
    if (plugin->apiVersion() != BarWidgetPlugin::kApiVersion) {
        std::fprintf(stderr, "stillwater-bar: skipping widget '%s' (API v%d != v%d)\n",
                     plugin->id().c_str(), plugin->apiVersion(), BarWidgetPlugin::kApiVersion);
        return false;
    }
    const BarWidgetSpec sp = plugin->spec();
    if (!isSafeId(plugin->id()) || !isSafeId(sp.id) || (!sp.iconName.empty() && !isSafeId(sp.iconName))) {
        std::fprintf(stderr, "stillwater-bar: skipping widget with invalid identifier\n");
        return false;
    }
    if (!isSafeSvg(sp.iconSvg)) {
        std::fprintf(stderr, "stillwater-bar: skipping widget '%s' (unsafe SVG)\n", plugin->id().c_str());
        return false;
    }
    if (findById(sp.id)) return false;

    ensureStorageDir(sp.id);
    plugin->init(host);
    widgets_.push_back(std::move(plugin));
    std::stable_sort(widgets_.begin(), widgets_.end(), [](const auto &a, const auto &b) {
        return a->spec().position < b->spec().position;
    });
    return true;
}

BarWidgetPlugin *BarWidgetRegistry::findById(const std::string &id) const {
    for (const auto &w : widgets_) {
        if (w->spec().id == id) return w.get();
    }
    return nullptr;
}

void BarWidgetRegistry::loadTrustedWidgets(BarWidgetHost &host) {
    trusted::forEachTrustedSo("STILLWATER_BAR_WIDGETS", "bar-widgets", "stillwater-bar",
                              [&](const std::string &path) { tryLoadWidget(*this, host, path); });
}

} // namespace stillwater::bar
