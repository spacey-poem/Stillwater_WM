#include "plugin_registry.hpp"
#include "pages.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <limits.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace settings {
namespace {

using CreateSettingsPluginFn = SettingsPlugin *(*)();

bool isSafeId(const std::string &s, size_t maxLen = 64) {
    if (s.empty() || s.size() > maxLen) return false;
    for (unsigned char c : s) {
        if (!std::isalnum(c) && c != '_' && c != '-') return false;
    }
    return true;
}

bool isSafeSvg(const std::string &svg) {
    if (svg.empty()) return true;
    if (svg.size() > 65536) return false;
    size_t i = 0;
    while (i < svg.size() && std::isspace(static_cast<unsigned char>(svg[i]))) ++i;
    if (svg.compare(i, 4, "<svg") != 0) return false;
    if (svg.find("<!DOCTYPE") != std::string::npos || svg.find("<!ENTITY") != std::string::npos) {
        return false;
    }
    return true;
}

bool groupExists(const std::string &groupId) {
    for (const auto &g : groups()) {
        if (g.id == canonicalGroup(groupId)) return true;
    }
    return false;
}

bool pageIdExists(const std::string &pageId) {
    for (const auto &g : groups()) {
        for (const auto &p : g.pages) {
            if (p.id == pageId) return true;
        }
    }
    return false;
}

bool isTrustedPluginFile(const std::filesystem::path &soPath, std::string &reason) {
    struct stat dirSt{};
    const std::string dirStr = soPath.parent_path().string();
    if (::lstat(dirStr.c_str(), &dirSt) != 0 || !S_ISDIR(dirSt.st_mode)) {
        reason = "Directory is not accessible or is a symlink";
        return false;
    }
    const uid_t me = ::getuid();
    if (dirSt.st_uid != 0 && dirSt.st_uid != me) {
        reason = "Directory has untrusted owner";
        return false;
    }
    if ((dirSt.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        reason = "Directory is writable by group or others";
        return false;
    }

    struct stat fileSt{};
    const std::string fileStr = soPath.string();
    if (::lstat(fileStr.c_str(), &fileSt) != 0 || !S_ISREG(fileSt.st_mode)) {
        reason = "Plugin is not a regular file (symlinks rejected)";
        return false;
    }
    if (fileSt.st_uid != 0 && fileSt.st_uid != me) {
        reason = "Plugin file has untrusted owner";
        return false;
    }
    if ((fileSt.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        reason = "Plugin file is writable by group or others";
        return false;
    }
    return true;
}

void tryLoadPlugin(PluginRegistry &reg, SettingsHost &host, const std::filesystem::path &soPath,
                   std::unordered_set<std::string> &seen, std::vector<PluginRecord> &records) {
    std::error_code ec;
    auto canon = std::filesystem::weakly_canonical(soPath, ec);
    const std::string key = ec ? soPath.string() : canon.string();
    if (!seen.insert(key).second) return;

    const std::string stem = soPath.stem().string();
    if (PluginRegistry::isPluginDisabled(stem)) {
        PluginRecord rec;
        rec.id = stem;
        rec.title = stem;
        rec.path = key;
        rec.disabled = true;
        rec.statusReason = "Disabled by user configuration";
        records.push_back(std::move(rec));
        return;
    }

    std::string trustReason;
    if (!isTrustedPluginFile(soPath, trustReason)) {
        std::fprintf(stderr, "stillwater-settings: skipping %s: %s\n", key.c_str(), trustReason.c_str());
        PluginRecord rec;
        rec.id = stem;
        rec.title = stem;
        rec.path = key;
        rec.statusReason = "Rejected: " + trustReason;
        records.push_back(std::move(rec));
        return;
    }

    void *handle = ::dlopen(key.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char *err = ::dlerror();
        std::fprintf(stderr, "stillwater-settings: failed to load %s: %s\n", key.c_str(), err ? err : "unknown");
        PluginRecord rec;
        rec.id = stem;
        rec.title = stem;
        rec.path = key;
        rec.statusReason = std::string("dlopen failed: ") + (err ? err : "unknown");
        records.push_back(std::move(rec));
        return;
    }
    auto *createFn = reinterpret_cast<CreateSettingsPluginFn>(
        ::dlsym(handle, "stillwater_settings_plugin_create"));
    if (!createFn) {
        std::fprintf(stderr, "stillwater-settings: %s missing stillwater_settings_plugin_create\n", key.c_str());
        ::dlclose(handle);
        PluginRecord rec;
        rec.id = stem;
        rec.title = stem;
        rec.path = key;
        rec.statusReason = "Missing stillwater_settings_plugin_create symbol";
        records.push_back(std::move(rec));
        return;
    }
    std::unique_ptr<SettingsPlugin> plugin(createFn());
    if (!reg.add(std::move(plugin), host, key)) {
        ::dlclose(handle);
    }
}

void scanTrustedDir(PluginRegistry &reg, SettingsHost &host, const std::filesystem::path &dir,
                    std::unordered_set<std::string> &seen, std::vector<PluginRecord> &records) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".so") {
            tryLoadPlugin(reg, host, entry.path(), seen, records);
        }
    }
}

std::filesystem::path selfExePath() {
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    return std::filesystem::path(buf);
}

std::unordered_set<std::string> readDisabledSet() {
    std::unordered_set<std::string> out;
    std::ifstream in(PluginRegistry::disabledFilePath());
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (!line.empty() && line[0] != '#') out.insert(line);
    }
    return out;
}

} // namespace

std::string PluginRegistry::disabledFilePath() {
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return (std::filesystem::path(xdg) / "stillwater" / "settings-plugins.disabled").string();
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return (std::filesystem::path(home) / ".config" / "stillwater" / "settings-plugins.disabled").string();
    }
    return {};
}

bool PluginRegistry::isPluginDisabled(const std::string &idOrStem) {
    if (idOrStem.empty()) return false;
    return readDisabledSet().count(idOrStem) > 0;
}

bool PluginRegistry::setPluginDisabled(const std::string &idOrStem, bool disabled) {
    const std::string path = disabledFilePath();
    if (path.empty()) return false;
    auto set = readDisabledSet();
    if (disabled) set.insert(idOrStem);
    else set.erase(idOrStem);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    if (!out) return false;
    for (const auto &item : set) out << item << '\n';
    return true;
}

bool PluginRegistry::add(std::unique_ptr<SettingsPlugin> plugin, SettingsHost &host, const std::string &sourcePath) {
    if (!plugin) return false;
    const PluginPageSpec spec = plugin->pageSpec();
    PluginRecord rec;
    rec.id = plugin->id();
    rec.title = spec.title.empty() ? rec.id : spec.title;
    rec.version = plugin->version();
    rec.path = sourcePath;
    rec.pageId = spec.pageId;
    rec.groupId = spec.groupId;
    rec.position = spec.position;
    rec.requiredCaps = plugin->requiredCaps();

    if (isPluginDisabled(rec.id)) {
        rec.disabled = true;
        rec.statusReason = "Disabled by user configuration";
        records_.push_back(std::move(rec));
        return false;
    }
    if (plugin->apiVersion() != SettingsPlugin::kApiVersion) {
        rec.statusReason = "API version mismatch (v" + std::to_string(plugin->apiVersion()) +
                           " != v" + std::to_string(SettingsPlugin::kApiVersion) + ")";
        std::fprintf(stderr, "stillwater-settings: skipping plugin '%s' (%s)\n", rec.id.c_str(), rec.statusReason.c_str());
        records_.push_back(std::move(rec));
        return false;
    }
    if (!isSafeId(rec.id) || !isSafeId(spec.pageId) || !isSafeId(spec.groupId) ||
        (!spec.iconName.empty() && !isSafeId(spec.iconName))) {
        rec.statusReason = "Rejected: invalid identifier";
        records_.push_back(std::move(rec));
        return false;
    }
    if (!isSafeSvg(spec.iconSvg)) {
        rec.statusReason = "Rejected: unsafe or oversized SVG icon";
        records_.push_back(std::move(rec));
        return false;
    }
    if (!groupExists(spec.groupId)) {
        rec.statusReason = "Unknown target group '" + spec.groupId + "'";
        records_.push_back(std::move(rec));
        return false;
    }
    if (pageIdExists(spec.pageId) || byPageId_.count(spec.pageId)) {
        rec.statusReason = "Page ID '" + spec.pageId + "' already exists";
        records_.push_back(std::move(rec));
        return false;
    }

    plugin->init(host);
    Page pg;
    pg.id = spec.pageId;
    pg.title = spec.title;
    pg.icon = spec.iconName.empty() ? "extension" : spec.iconName;
    pg.subtitle = spec.subtitle;
    pg.ported = true;
    pg.sections = spec.sections;
    pg.order = spec.position;
    pg.iconSvg = spec.iconSvg;
    registerPluginPage(spec.groupId, std::move(pg));

    rec.loaded = true;
    rec.statusReason = "Loaded";
    records_.push_back(std::move(rec));
    byPageId_[spec.pageId] = plugin.get();
    plugins_.push_back(std::move(plugin));
    return true;
}

SettingsPlugin *PluginRegistry::findByPageId(const std::string &pageId) const {
    auto it = byPageId_.find(pageId);
    return it == byPageId_.end() ? nullptr : it->second;
}

void PluginRegistry::loadTrustedPlugins(SettingsHost &host) {
    std::unordered_set<std::string> seen;

    if (::getauxval(AT_SECURE) == 0 && ::getuid() == ::geteuid()) {
        if (const char *env = std::getenv("STILLWATER_SETTINGS_PLUGINS"); env && *env) {
            std::string s(env);
            size_t pos = 0;
            while (pos < s.size()) {
                size_t colon = s.find(':', pos);
                std::string item = (colon == std::string::npos) ? s.substr(pos) : s.substr(pos, colon - pos);
                if (!item.empty()) {
                    std::filesystem::path p(item);
                    std::error_code ec;
                    if (std::filesystem::is_directory(p, ec)) scanTrustedDir(*this, host, p, seen, records_);
                    else tryLoadPlugin(*this, host, p, seen, records_);
                }
                if (colon == std::string::npos) break;
                pos = colon + 1;
            }
        }
    }

    if (auto exe = selfExePath(); !exe.empty()) {
        scanTrustedDir(*this, host, exe.parent_path() / "plugins", seen, records_);
        scanTrustedDir(*this, host, exe.parent_path().parent_path() / "lib" / "stillwater" / "settings-plugins", seen, records_);
    }

    if (const char *xdgData = std::getenv("XDG_DATA_HOME"); xdgData && *xdgData) {
        scanTrustedDir(*this, host, std::filesystem::path(xdgData) / "stillwater" / "settings-plugins", seen, records_);
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        scanTrustedDir(*this, host, std::filesystem::path(home) / ".local" / "share" / "stillwater" / "settings-plugins", seen, records_);
    }
    scanTrustedDir(*this, host, "/usr/local/lib/stillwater/settings-plugins", seen, records_);
    scanTrustedDir(*this, host, "/usr/lib/stillwater/settings-plugins", seen, records_);
}

} // namespace settings
