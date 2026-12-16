// The helpers the Skia UI's theme reader (plugin/myshell/ui/bar_theme.cpp)
// takes from the interface layer: $XDG_CONFIG_HOME/myshell/<file>. The lock
// only reads, so it creates nothing. It has one account (its environment), so
// the account's path (util/account.hpp) is the same file.
#include "util/config.hpp"

#include <cstdlib>

namespace stillwater::iface {

std::string configPath(std::string_view file) {
    std::string base;
    if (const char *x = std::getenv("XDG_CONFIG_HOME"); x && *x) base = x;
    else if (const char *home = std::getenv("HOME"); home && *home) base = std::string(home) + "/.config";
    else return {};
    return base + "/stillwater/" + std::string(file);
}

std::string accountConfigPath(std::string_view file) { return configPath(file); }

}  // namespace stillwater::iface
