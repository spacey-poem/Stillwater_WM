#include "util/config.hpp"
#include "util/account.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>

namespace stillwater::iface {

void migrateDirOnce(std::string_view legacyDir, std::string_view targetDir) {
    if (legacyDir.empty() || targetDir.empty() || legacyDir == targetDir) return;
    std::error_code ec;
    const std::filesystem::path dst(targetDir);
    if (std::filesystem::exists(dst, ec)) return;
    const std::filesystem::path src(legacyDir);
    if (!std::filesystem::is_directory(src, ec)) return;
    std::filesystem::create_directories(dst, ec);
    if (ec) return;
    std::filesystem::copy(src, dst,
                          std::filesystem::copy_options::recursive |
                              std::filesystem::copy_options::copy_symlinks |
                              std::filesystem::copy_options::skip_existing,
                          ec);
}

std::string configPath(std::string_view file) {
    std::string base;
    if (const char *x = std::getenv("XDG_CONFIG_HOME"); x && *x) {
        base = x;
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        base = std::string(home) + "/.config";
    } else {
        return {};
    }
    const std::string dir = base + "/stillwater";
    migrateDirOnce(base + "/myshell", dir);
    ::mkdir(dir.c_str(), 0755);
    return dir + "/" + std::string(file);
}

std::string accountConfigPath(std::string_view file) {
    const std::string cfg = account::configHome();
    if (cfg.empty()) return {};
    const std::string dir = cfg + "/stillwater";
    migrateDirOnce(cfg + "/myshell", dir);
    ::mkdir(cfg.c_str(), 0755);
    ::mkdir(dir.c_str(), 0755);
    return dir + "/" + std::string(file);
}

std::string jsonEscape(std::string_view s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\t': o += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else {
                o += c;
            }
        }
    }
    return o;
}

}  // namespace stillwater::iface
