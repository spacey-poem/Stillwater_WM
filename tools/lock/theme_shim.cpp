// The helpers the Skia UI's theme reader (libs/ui/ui/bar_theme.cpp) takes from the interface layer:
// <config home>/stillwater/<file>. The lock only reads, so it creates nothing. The account is its own; the login
// screen's is whoever is picked (util/account.hpp, main.cpp's wearLook).
#include "util/account.hpp"
#include "util/config.hpp"

namespace stillwater::iface {

std::string configPath(std::string_view file) {
    const std::string base = account::configHome();
    return base.empty() ? base : base + "/stillwater/" + std::string(file);
}

std::string accountConfigPath(std::string_view file) { return configPath(file); }

}  // namespace stillwater::iface
