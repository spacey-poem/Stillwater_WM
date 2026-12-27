#include "desktop_apps.hpp"
#include "spawn.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_set>

namespace files {

namespace fs = std::filesystem;

namespace {

std::string trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

std::vector<std::string> splitSemicolon(std::string_view s) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find(';', start);
        std::string part = trim((end == std::string::npos) ? s.substr(start) : s.substr(start, end - start));
        if (!part.empty()) out.push_back(std::move(part));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return out;
}

// XDG_CURRENT_DESKTOP's names, lower-cased for <desktop>-mimeapps.list, as given for OnlyShowIn
std::vector<std::string> currentDesktops(bool lower) {
    std::vector<std::string> out;
    const char *env = std::getenv("XDG_CURRENT_DESKTOP");
    std::string cur;
    for (char c : std::string(env ? env : "") + ":") {
        if (c != ':') { cur += lower ? char(std::tolower(static_cast<unsigned char>(c))) : c; continue; }
        if (!cur.empty()) out.push_back(cur);
        cur.clear();
    }
    return out;
}

// OnlyShowIn= / NotShowIn=: an entry meant for another desktop isn't offered here
bool shownHere(const std::string &only, const std::string &notIn) {
    const auto here = currentDesktops(false);
    auto any = [&](const std::string &list) {
        for (const auto &d : splitSemicolon(list))
            if (std::find(here.begin(), here.end(), d) != here.end()) return true;
        return false;
    };
    if (!trim(only).empty() && !any(only)) return false;
    return !any(notIn);
}

std::string withDesktopSuffix(const std::string &id) {
    if (id.size() >= 8 && id.compare(id.size() - 8, 8, ".desktop") == 0) return id;
    return id + ".desktop";
}

}  // namespace

DesktopApps &DesktopApps::instance() {
    static DesktopApps inst;
    return inst;
}

DesktopApps::DesktopApps() {
    const char *home = std::getenv("HOME");
    if (home) {
        appDirs_.push_back(std::string(home) + "/.local/share/applications");
        appDirs_.push_back(std::string(home) + "/.local/share/flatpak/exports/share/applications");
    }
    appDirs_.push_back("/usr/local/share/applications");
    appDirs_.push_back("/usr/share/applications");
    appDirs_.push_back("/var/lib/flatpak/exports/share/applications");
}

void DesktopApps::reloadAssociations() {
    defaults_.clear();
    added_.clear();
    removed_.clear();
    cache_.clear();
    appCache_.clear();
    associationsLoaded_ = false;
    loadAssociations();
}

void DesktopApps::loadAssociations() {
    if (associationsLoaded_) return;
    associationsLoaded_ = true;

    // 1. Parse mimeinfo.cache in all application directories
    for (const auto &dir : appDirs_) {
        std::ifstream f(dir + "/mimeinfo.cache");
        if (!f.is_open()) continue;
        std::string line;
        bool inCache = false;
        while (std::getline(f, line)) {
            std::string t = trim(line);
            if (t.empty() || t[0] == '#') continue;
            if (t == "[MIME Cache]") { inCache = true; continue; }
            if (t[0] == '[') { inCache = false; continue; }
            if (!inCache) continue;

            size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            std::string mime = trim(t.substr(0, eq));
            std::string ids = trim(t.substr(eq + 1));
            for (const auto &id : splitSemicolon(ids)) {
                cache_[mime].push_back(withDesktopSuffix(id));
            }
        }
    }

    // 2. Parse mimeapps.list files (user config first, then system; in each, the current
    // desktop's own list before the generic one)
    std::vector<std::string> listFiles;
    const auto desktops = currentDesktops(true);
    auto addDir = [&](const std::string &dir) {
        for (const auto &d : desktops) listFiles.push_back(dir + "/" + d + "-mimeapps.list");
        listFiles.push_back(dir + "/mimeapps.list");
    };
    const char *config = std::getenv("XDG_CONFIG_HOME");
    const char *home = std::getenv("HOME");
    if (config && *config) addDir(config);
    else if (home) addDir(std::string(home) + "/.config");
    addDir("/etc/xdg");
    for (const auto &dir : appDirs_) addDir(dir);

    for (const auto &file : listFiles) {
        std::ifstream f(file);
        if (!f.is_open()) continue;
        std::string line;
        std::string currentGroup;
        while (std::getline(f, line)) {
            std::string t = trim(line);
            if (t.empty() || t[0] == '#') continue;
            if (t.front() == '[' && t.back() == ']') {
                currentGroup = t.substr(1, t.size() - 2);
                continue;
            }
            size_t eq = t.find('=');
            if (eq == std::string::npos) continue;
            std::string mime = trim(t.substr(0, eq));
            std::string ids = trim(t.substr(eq + 1));

            if (currentGroup == "Default Applications") {
                for (const auto &id : splitSemicolon(ids)) {
                    defaults_[mime].push_back(withDesktopSuffix(id));
                }
            } else if (currentGroup == "Added Associations") {
                for (const auto &id : splitSemicolon(ids)) {
                    added_[mime].push_back(withDesktopSuffix(id));
                }
            } else if (currentGroup == "Removed Associations") {
                for (const auto &id : splitSemicolon(ids)) {
                    removed_[mime].push_back(withDesktopSuffix(id));
                }
            }
        }
    }
}

AppInfo DesktopApps::findApp(const std::string &rawId) {
    if (rawId.empty()) return {};
    std::string id = withDesktopSuffix(rawId);

    auto it = appCache_.find(id);
    if (it != appCache_.end()) return it->second;

    std::string path;
    for (const auto &dir : appDirs_) {
        std::string candidate = dir + "/" + id;
        std::error_code ec;
        if (fs::exists(candidate, ec)) {
            path = candidate;
            break;
        }
    }

    if (path.empty()) {
        appCache_[id] = {};
        return {};
    }

    std::ifstream f(path);
    if (!f.is_open()) {
        appCache_[id] = {};
        return {};
    }

    AppInfo app;
    app.id = id;
    app.desktopPath = path;

    std::string line;
    bool inEntry = false;
    bool noDisplay = false;
    bool hidden = false;
    std::string onlyShowIn, notShowIn;

    while (std::getline(f, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (t == "[Desktop Entry]") { inEntry = true; continue; }
        if (t[0] == '[') { inEntry = false; continue; }
        if (!inEntry) continue;

        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(t.substr(0, eq));
        std::string val = trim(t.substr(eq + 1));

        if (key == "Name" && app.name.empty()) {
            app.name = val;
        } else if (key == "Icon") {
            app.icon = val;
        } else if (key == "Exec") {
            app.exec = val;
        } else if (key == "NoDisplay" && val == "true") {
            noDisplay = true;
        } else if (key == "Hidden" && val == "true") {
            hidden = true;
        } else if (key == "OnlyShowIn") {
            onlyShowIn = val;
        } else if (key == "NotShowIn") {
            notShowIn = val;
        }
    }

    if (noDisplay || hidden || app.name.empty() || !shownHere(onlyShowIn, notShowIn)) {
        appCache_[id] = {};
        return {};
    }

    appCache_[id] = app;
    return app;
}

AppInfo DesktopApps::defaultApp(const std::string &mime, const std::string &filePath) {
    loadAssociations();

    std::vector<std::string> chain = {mime};
    if (mime.rfind("text/", 0) == 0 || mime == "application/json" || mime == "application/xml") {
        chain.push_back("text/plain");
    }

    for (const auto &m : chain) {
        auto dit = defaults_.find(m);
        if (dit != defaults_.end()) {
            for (const auto &id : dit->second) {
                AppInfo a = findApp(id);
                if (!a.name.empty()) {
                    a.isDefault = true;
                    return a;
                }
            }
        }
    }

    // Fallback: check appsFor
    auto apps = appsFor(mime, filePath);
    if (!apps.empty()) return apps.front();
    return {};
}

std::vector<AppInfo> DesktopApps::appsFor(const std::string &mime, const std::string &) {
    loadAssociations();

    std::vector<std::string> chain = {mime};
    if (mime.rfind("text/", 0) == 0 || mime == "application/json" || mime == "application/xml" || mime == "application/x-desktop") {
        if (mime != "text/plain") chain.push_back("text/plain");
    }
    if (mime.rfind("image/", 0) == 0 && mime != "image/*") {
        chain.push_back("image/*");
    }
    if (mime.rfind("video/", 0) == 0 && mime != "video/*") {
        chain.push_back("video/mp4");
    }

    std::string defId;
    for (const auto &m : chain) {
        auto dit = defaults_.find(m);
        if (dit != defaults_.end() && !dit->second.empty()) {
            defId = dit->second.front();
            break;
        }
    }

    std::unordered_set<std::string> removedSet;
    for (const auto &m : chain) {
        auto rit = removed_.find(m);
        if (rit != removed_.end()) {
            for (const auto &id : rit->second) removedSet.insert(id);
        }
    }

    std::vector<std::string> candidateIds;
    if (!defId.empty()) candidateIds.push_back(defId);

    for (const auto &m : chain) {
        auto ait = added_.find(m);
        if (ait != added_.end()) {
            for (const auto &id : ait->second) candidateIds.push_back(id);
        }
        auto cit = cache_.find(m);
        if (cit != cache_.end()) {
            for (const auto &id : cit->second) candidateIds.push_back(id);
        }
    }

    std::vector<AppInfo> result;
    std::unordered_set<std::string> seenIds;
    std::unordered_set<std::string> seenNames;

    for (const auto &rawId : candidateIds) {
        std::string id = withDesktopSuffix(rawId);
        if (seenIds.count(id) || removedSet.count(id)) continue;
        seenIds.insert(id);

        AppInfo a = findApp(id);
        if (a.name.empty() || seenNames.count(a.name)) continue;
        seenNames.insert(a.name);

        a.isDefault = (!defId.empty() && id == defId);
        result.push_back(std::move(a));
    }

    // Ensure default app is at the front
    std::stable_sort(result.begin(), result.end(), [](const AppInfo &a, const AppInfo &b) {
        if (a.isDefault != b.isDefault) return a.isDefault > b.isDefault;
        return a.name < b.name;
    });

    return result;
}

bool DesktopApps::setDefaultApp(const std::string &mime, const std::string &desktopId) {
    if (mime.empty() || desktopId.empty()) return false;
    pid_t pid = fork();
    if (pid == 0) {
        execlp("gio", "gio", "mime", mime.c_str(), desktopId.c_str(), static_cast<char *>(nullptr));
        _exit(1);
    }
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
        reloadAssociations();
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    return false;
}

bool DesktopApps::launch(const std::string &desktopPathOrId, const std::string &filePath) {
    return launch(desktopPathOrId, std::vector<std::string>{filePath});
}

bool DesktopApps::launch(const std::string &desktopPathOrId, const std::vector<std::string> &filePaths) {
    if (desktopPathOrId.empty() || filePaths.empty()) return false;
    return spawnDetached(launchCommand(desktopPathOrId, filePaths));
}

std::vector<std::string> DesktopApps::launchCommand(const std::string &desktopPathOrId, const std::vector<std::string> &filePaths) {
    // gio launch, else gtk-launch (by the desktop id); detached, so no child is left to reap
    std::vector<std::string> argv;
    if (!findExecutable("gio").empty()) {
        argv = {"gio", "launch", desktopPathOrId};
    } else {
        std::string id = desktopPathOrId;
        size_t slash = id.rfind('/');
        if (slash != std::string::npos) id = id.substr(slash + 1);
        argv = {"gtk-launch", id};
    }
    argv.insert(argv.end(), filePaths.begin(), filePaths.end());
    return argv;
}

}  // namespace files
