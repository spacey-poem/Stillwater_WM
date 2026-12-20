#include "plugin_registry.hpp"
#include "plugins/package.hpp"
#include "plugins/wasm_plugin.hpp"

#include <memory>

#ifdef FILES_HAVE_VAULT
#include "plugins/vault_plugin.hpp"
#endif

namespace files {
namespace {

namespace plugins = stillwater::plugins;

void loadWasmPlugins(PluginRegistry &reg) {
    auto pkgs = plugins::discover();
    plugins::EnabledList enabled;
    enabled.load();
    if (enabled.adoptDefaults(pkgs)) {
        enabled.save();
    }

    for (auto &pkg : pkgs) {
        if (!pkg.error.empty() || pkg.manifest.filesPart.empty()) continue;
        if (!enabled.enabled(pkg.manifest.id)) continue;

        uint32_t perms = pkg.manifest.permissions & enabled.granted(pkg.manifest.id);
        auto hosts = enabled.hosts(pkg.manifest);
        auto p = std::make_unique<WasmFilesPlugin>(std::move(pkg), perms, std::move(hosts));
        if (p->valid()) {
            reg.add(std::move(p));
        }
    }
}

} // namespace

PluginRegistry createPluginRegistry() {
    PluginRegistry reg;
#ifdef FILES_HAVE_VAULT
    reg.add(std::make_unique<VaultPlugin>());
#endif
    loadWasmPlugins(reg);
    return reg;
}

} // namespace files
