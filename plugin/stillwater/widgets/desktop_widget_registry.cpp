#include "desktop_widget_registry.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace stillwater::desktop {
namespace {

using CreateDesktopWidgetFn = DesktopWidgetPlugin *(*)();

bool isSafeId(const std::string &s, size_t maxLen = 64) {
    if (s.empty() || s.size() > maxLen) return false;
    for (unsigned char c : s) {
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

bool isTrustedPluginFile(const std::filesystem::path &soPath) {
    struct stat dirSt{};
    const std::string dirStr = soPath.parent_path().string();
    if (::lstat(dirStr.c_str(), &dirSt) != 0 || !S_ISDIR(dirSt.st_mode)) return false;
    const uid_t me = ::getuid();
    if (dirSt.st_uid != 0 && dirSt.st_uid != me) return false;
    if ((dirSt.st_mode & (S_IWGRP | S_IWOTH)) != 0) return false;

    struct stat fileSt{};
    const std::string fileStr = soPath.string();
    if (::lstat(fileStr.c_str(), &fileSt) != 0 || !S_ISREG(fileSt.st_mode)) return false;
    if (fileSt.st_uid != 0 && fileSt.st_uid != me) return false;
    if ((fileSt.st_mode & (S_IWGRP | S_IWOTH)) != 0) return false;
    return true;
}

void tryLoadWidget(DesktopWidgetRegistry &reg, DesktopWidgetHost &host, const std::filesystem::path &soPath,
                   std::unordered_set<std::string> &seen) {
    if (!isTrustedPluginFile(soPath)) {
        std::fprintf(stderr, "stillwater-desktop: skipping untrusted widget %s\n", soPath.c_str());
        return;
    }
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(soPath, ec);
    const std::string key = ec ? soPath.string() : canon.string();
    if (!seen.insert(key).second) return;

    void *handle = ::dlopen(key.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::fprintf(stderr, "stillwater-desktop: failed to load %s: %s\n", key.c_str(), ::dlerror());
        return;
    }
    auto *createFn = reinterpret_cast<CreateDesktopWidgetFn>(::dlsym(handle, "stillwater_desktop_widget_create"));
    if (!createFn) {
        std::fprintf(stderr, "stillwater-desktop: %s missing stillwater_desktop_widget_create\n", key.c_str());
        ::dlclose(handle);
        return;
    }
    std::unique_ptr<DesktopWidgetPlugin> widget(createFn());
    if (!reg.add(std::move(widget), host)) {
        ::dlclose(handle);
    }
}

void scanTrustedDir(DesktopWidgetRegistry &reg, DesktopWidgetHost &host, const std::filesystem::path &dir,
                    std::unordered_set<std::string> &seen) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".so") {
            tryLoadWidget(reg, host, entry.path(), seen);
        }
    }
}

} // namespace

std::string DesktopWidgetRegistry::ensureStorageDir(const std::string &widgetId) {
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

bool DesktopWidgetRegistry::add(std::unique_ptr<DesktopWidgetPlugin> plugin, DesktopWidgetHost &host) {
    if (!plugin) return false;
    if (plugin->apiVersion() != DesktopWidgetPlugin::kApiVersion) {
        std::fprintf(stderr, "stillwater-desktop: skipping widget '%s' (API v%d != v%d)\n",
                     plugin->id().c_str(), plugin->apiVersion(), DesktopWidgetPlugin::kApiVersion);
        return false;
    }
    const DesktopWidgetSpec sp = plugin->spec();
    if (!isSafeId(plugin->id()) || !isSafeId(sp.id) || (!sp.iconName.empty() && !isSafeId(sp.iconName))) {
        std::fprintf(stderr, "stillwater-desktop: skipping widget with invalid identifier\n");
        return false;
    }
    if (findById(sp.id)) return false;

    ensureStorageDir(sp.id);
    plugin->init(host);
    widgets_.push_back(std::move(plugin));
    return true;
}

DesktopWidgetPlugin *DesktopWidgetRegistry::findById(const std::string &id) const {
    for (const auto &w : widgets_) {
        if (w->spec().id == id) return w.get();
    }
    return nullptr;
}

void DesktopWidgetRegistry::loadTrustedWidgets(DesktopWidgetHost &host) {
    std::unordered_set<std::string> seen;

    if (::getauxval(AT_SECURE) == 0 && ::getuid() == ::geteuid()) {
        if (const char *env = std::getenv("STILLWATER_DESKTOP_WIDGETS"); env && *env) {
            std::string s(env);
            size_t pos = 0;
            while (pos < s.size()) {
                size_t colon = s.find(':', pos);
                std::string item = (colon == std::string::npos) ? s.substr(pos) : s.substr(pos, colon - pos);
                if (!item.empty()) {
                    std::filesystem::path p(item);
                    std::error_code ec;
                    if (std::filesystem::is_directory(p, ec)) scanTrustedDir(*this, host, p, seen);
                    else tryLoadWidget(*this, host, p, seen);
                }
                if (colon == std::string::npos) break;
                pos = colon + 1;
            }
        }
    }

    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        scanTrustedDir(*this, host, std::filesystem::path(xdg) / "stillwater" / "desktop-widgets", seen);
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        scanTrustedDir(*this, host, std::filesystem::path(home) / ".local" / "share" / "stillwater" / "desktop-widgets", seen);
    }
    scanTrustedDir(*this, host, "/usr/local/lib/stillwater/desktop-widgets", seen);
    scanTrustedDir(*this, host, "/usr/lib/stillwater/desktop-widgets", seen);
}

} // namespace stillwater::desktop
