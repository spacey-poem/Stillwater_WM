#include "plugin_registry.hpp"

#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef FILES_HAVE_VAULT
#include "plugins/vault_plugin.hpp"
#endif

namespace files {
namespace {

using CreatePluginFn = FilesPlugin *(*)();

void loadPluginSo(PluginRegistry &reg, const std::filesystem::path &soPath,
                  std::unordered_set<std::string> &loaded) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(soPath, ec);
    const std::string key = ec ? soPath.string() : canon.string();
    if (!loaded.insert(key).second) return;

    void *handle = ::dlopen(key.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::fprintf(stderr, "files-neo: failed to load plugin %s: %s\n",
                     key.c_str(), ::dlerror());
        return;
    }
    auto *createFn = reinterpret_cast<CreatePluginFn>(
        ::dlsym(handle, "stillwater_files_plugin_create"));
    if (!createFn) {
        std::fprintf(stderr, "files-neo: %s missing stillwater_files_plugin_create\n",
                     key.c_str());
        ::dlclose(handle);
        return;
    }
    std::unique_ptr<FilesPlugin> plugin(createFn());
    if (!plugin) {
        ::dlclose(handle);
        return;
    }
    reg.add(std::move(plugin));
    // Keep handle open for the process lifetime so vtables remain valid.
}

void scanPluginDir(PluginRegistry &reg, const std::filesystem::path &dir,
                   std::unordered_set<std::string> &loaded) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec) && !entry.is_symlink(ec)) continue;
        if (entry.path().extension() == ".so") {
            loadPluginSo(reg, entry.path(), loaded);
        }
    }
}

void loadExternalPlugins(PluginRegistry &reg) {
    std::unordered_set<std::string> loaded;
    if (const char *env = std::getenv("STILLWATER_FILES_PLUGINS"); env && *env) {
        std::string s(env);
        size_t pos = 0;
        while (pos < s.size()) {
            size_t colon = s.find(':', pos);
            std::string item = (colon == std::string::npos) ? s.substr(pos) : s.substr(pos, colon - pos);
            if (!item.empty()) {
                std::filesystem::path p(item);
                std::error_code ec;
                if (std::filesystem::is_directory(p, ec)) scanPluginDir(reg, p, loaded);
                else if (std::filesystem::is_regular_file(p, ec)) loadPluginSo(reg, p, loaded);
            }
            if (colon == std::string::npos) break;
            pos = colon + 1;
        }
    }

    if (const char *xdgData = std::getenv("XDG_DATA_HOME"); xdgData && *xdgData) {
        scanPluginDir(reg, std::filesystem::path(xdgData) / "stillwater" / "files-plugins", loaded);
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        scanPluginDir(reg, std::filesystem::path(home) / ".local" / "share" / "stillwater" / "files-plugins", loaded);
    }
    scanPluginDir(reg, "/usr/local/lib/stillwater/files-plugins", loaded);
    scanPluginDir(reg, "/usr/lib/stillwater/files-plugins", loaded);
}

} // namespace

PluginRegistry createPluginRegistry() {
    PluginRegistry reg;
#ifdef FILES_HAVE_VAULT
    reg.add(std::make_unique<VaultPlugin>());
#endif
    loadExternalPlugins(reg);
    return reg;
}

} // namespace files
