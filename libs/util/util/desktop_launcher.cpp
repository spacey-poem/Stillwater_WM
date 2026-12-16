#include "util/desktop_launcher.hpp"
#include "util/icons.hpp"

#include <fstream>
#include <map>
#include <unistd.h>

namespace stillwater::launcher {

namespace {

// [Desktop Entry] keys of a .desktop file (unlocalized ones).
std::map<std::string, std::string> desktopKeys(const std::string &path) {
    std::map<std::string, std::string> out;
    std::ifstream f(path);
    bool entry = false;
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '[') {
            entry = line == "[Desktop Entry]";
            continue;
        }
        if (!entry) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || line.find('[') < eq) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        while (!k.empty() && k.back() == ' ') k.pop_back();
        while (!v.empty() && v.front() == ' ') v.erase(0, 1);
        out.emplace(k, v);
    }
    return out;
}

}  // namespace

std::optional<Launcher> resolve(const std::string &path, const struct stat &st) {
    if (!S_ISREG(st.st_mode) || path.size() <= 8 || path.compare(path.size() - 8, 8, ".desktop") != 0) return std::nullopt;
    if (st.st_uid != ::getuid() || !(st.st_mode & S_IXUSR)) return std::nullopt;
    const auto keys = desktopKeys(path);
    auto get = [&](const char *k) {
        auto it = keys.find(k);
        return it == keys.end() ? std::string() : it->second;
    };
    const std::string type = get("Type");
    if (type != "Application" && type != "Link") return std::nullopt;
    Launcher l;
    l.kind = type == "Application" ? "launcher" : "link";
    l.name = get("Name");
    l.target = get("URL");
    const std::string icon = get("Icon");
    if (!icon.empty()) {
        if (icon[0] == '/') {
            if (::access(icon.c_str(), R_OK) == 0) l.icon = icon;
        } else {
            for (const char *ctx : {"Applications", "Places", "MimeTypes"})
                if (l.icon = iface::themeIconPath(icon, ctx); !l.icon.empty()) break;
        }
    }
    if (l.icon.empty()) l.icon = iface::themeIconPath(type == "Link" ? "text-html" : "application-x-executable", "MimeTypes");
    return l;
}

}  // namespace stillwater::launcher
