// An app's icon file, for the core's icon nodes (host.appIcon): the
// freedesktop lookup, simplified. The app's .desktop file (by app id, also
// lowercased and its last dotted part) gives Icon=; an absolute path is
// used as is, a name is looked up in the icon themes (breeze, Adwaita,
// hicolor and what they inherit) at
// scalable, then the largest raster size, then /usr/share/pixmaps. The shell's own answer (SET_APP_ICON_FD) carries its
// pixels in a passed fd, which the core's line sockets don't take.

#include "util/icons.hpp"
#include "util/session_apps.hpp"
#include "util/account.hpp"
#include "util/pe_icon.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <set>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

namespace stillwater::iface {

namespace fs = std::filesystem;

namespace {
std::vector<std::string> dataDirs() {
    std::vector<std::string> out;
    const stillwater::account::Paths acct = stillwater::account::current();
    if (!acct.data.empty()) out.push_back(acct.data);
    if (!acct.home.empty()) out.push_back(acct.home + "/.local/share/flatpak/exports/share");
    out.emplace_back("/var/lib/flatpak/exports/share");
    const char *dirs = std::getenv("XDG_DATA_DIRS");
    std::string all = dirs && *dirs ? dirs : "/usr/local/share:/usr/share";
    size_t start = 0;
    while (start <= all.size()) {
        size_t end = all.find(':', start);
        if (end == std::string::npos) end = all.size();
        if (end > start) out.push_back(all.substr(start, end - start));
        start = end + 1;
    }
    return out;
}

bool exists(const std::string &p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

// Icon= of the app's desktop entry ("" if none found).
std::string desktopIcon(const std::string &appId, const std::vector<std::string> &dirs) {
    std::string lower = appId;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    const std::string last = appId.substr(appId.rfind('.') == std::string::npos ? 0 : appId.rfind('.') + 1);
    for (const std::string &name : {appId, lower, last}) {
        for (const std::string &d : dirs) {
            std::ifstream f(d + "/applications/" + name + ".desktop");
            if (!f) continue;
            std::string line;
            bool entry = false;
            while (std::getline(f, line)) {
                if (!line.empty() && line[0] == '[') entry = line == "[Desktop Entry]";
                else if (entry && line.rfind("Icon=", 0) == 0) return line.substr(5);
            }
        }
    }
    return "";
}

// The roots icon themes live in: the shell's bundled set first (the shell
// searches it first too), then each data dir's icons/.
std::vector<std::string> iconRoots(const std::vector<std::string> &dirs) {
    std::vector<std::string> out{"/usr/local/share/telemetry-service/icons"};
    if (const std::string h = stillwater::account::home(); !h.empty()) out.push_back(h + "/.icons");
    for (const std::string &d : dirs) out.push_back(d + "/icons");
    return out;
}

struct ThemeDir { std::string path; bool scalable; int size; };

// A theme's application-icon directories under each root, scalable first,
// then the largest (index.theme's Directories with Context=Applications;
// symbolic and @2x ones skipped). As the spec has it, the first root with
// the theme's index.theme describes it and its directories are searched
// under every root: /usr/local/share/icons/hicolor, where the MyShell apps
// install their icons, has no index.theme of its own.
std::vector<ThemeDir> appDirs(const std::string &theme, const std::vector<std::string> &roots, std::string *inherits, const char *context = "Applications") {
    std::vector<ThemeDir> out;
    std::string index;
    for (const std::string &root : roots)
        if (exists(root + "/" + theme + "/index.theme")) {
            index = root + "/" + theme + "/index.theme";
            break;
        }
    if (index.empty()) return out;

    // Parse index.theme in a single pass instead of re-opening it per directory.
    std::string list;
    struct DirMeta {
        std::string context;
        bool scalable = false;
        int size = 0;
    };
    std::map<std::string, DirMeta> meta;
    {
        std::ifstream f(index);
        std::string line, section;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            if (line[0] == '[') {
                const size_t close = line.find(']');
                section = close != std::string::npos ? line.substr(1, close - 1) : line.substr(1);
                continue;
            }
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string key = line.substr(0, eq);
            const std::string val = line.substr(eq + 1);
            if (section == "Icon Theme") {
                if (key == "Inherits" && inherits && inherits->empty()) *inherits = val;
                else if (key == "Directories") list = val;
            } else if (!section.empty()) {
                DirMeta &dm = meta[section];
                if (key == "Context") dm.context = val;
                else if (key == "Type") dm.scalable = (val == "Scalable");
                else if (key == "Size") dm.size = val.empty() ? 0 : std::atoi(val.c_str());
            }
        }
    }

    std::vector<ThemeDir> dirs;
    size_t start = 0;
    while (start <= list.size()) {
        size_t end = list.find(',', start);
        if (end == std::string::npos) end = list.size();
        const std::string dir = list.substr(start, end - start);
        start = end + 1;
        if (dir.empty() || dir.find("symbolic") != std::string::npos || dir.find('@') != std::string::npos) continue;
        auto it = meta.find(dir);
        if (it == meta.end() || it->second.context != context) continue;
        dirs.push_back({dir, it->second.scalable, it->second.size});
    }
    for (const std::string &root : roots) {
        std::error_code ec;
        const std::string base = root + "/" + theme;
        if (!fs::is_directory(base, ec)) continue;
        for (const ThemeDir &d : dirs) out.push_back({base + "/" + d.path, d.scalable, d.size});
    }
    std::stable_sort(out.begin(), out.end(), [](const ThemeDir &a, const ThemeDir &b) {
        return a.scalable != b.scalable ? a.scalable : a.size > b.size;
    });
    return out;
}

// The theme order: breeze, Adwaita, hicolor, then what those inherit.
// Never just any installed theme: one picked by directory order gave Files
// another desktop's file-manager icon.
std::string themeLookup(const std::string &icon, const std::vector<std::string> &dirs, const char *context = "Applications") {
    const std::vector<std::string> roots = iconRoots(dirs);
    std::vector<std::string> chain{"breeze", "Adwaita", "hicolor"};
    std::set<std::string> seen;
    for (size_t i = 0; i < chain.size(); ++i) {
        if (!seen.insert(chain[i]).second) continue;
        std::string inherits;
        for (const ThemeDir &d : appDirs(chain[i], roots, &inherits, context))
            for (const char *ext : {".svg", ".png"})
                if (exists(d.path + "/" + icon + ext)) return d.path + "/" + icon + ext;
        size_t start = 0;
        while (start < inherits.size()) {
            size_t end = inherits.find(',', start);
            if (end == std::string::npos) end = inherits.size();
            if (end > start) chain.push_back(inherits.substr(start, end - start));
            start = end + 1;
        }
    }
    for (const std::string &d : dirs)
        for (const char *ext : {".svg", ".png"})
            if (exists(d + "/pixmaps/" + icon + ext)) return d + "/pixmaps/" + icon + ext;
    return "";
}
}  // namespace

std::string iconPathLocal(const std::string &appId);

namespace {
std::string lowered(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

// Icon= of the desktop entry whose StartupWMClass is the app id (any case), in any folder under
// applications/: an X11 app's id is its WM_CLASS, which names no file. Wine's own menu entries
// (applications/wine/Programs/…, StartupWMClass=notepad.exe) are found this way. The index is
// built once per change of the installed entries (iconsChanged, a session app list change).
std::string wmClassIcon(const std::string &appId, const std::vector<std::string> &dirs) {
    static std::mutex mu;
    static std::map<std::string, std::string> index;
    static std::string builtFor;
    const std::string key = std::to_string(stillwater::account::generation()) + '\n' + std::to_string(iconEpoch()) + '\n' +
                            std::to_string(sessionAppsVersion());
    std::lock_guard<std::mutex> lk(mu);
    if (builtFor != key) {
        builtFor = key;
        index.clear();
        // Later (lower-priority) dirs first, so the account's own entries win
        for (auto d = dirs.rbegin(); d != dirs.rend(); ++d) {
            std::error_code ec;
            fs::recursive_directory_iterator it(*d + "/applications", fs::directory_options::skip_permission_denied, ec), end;
            for (int n = 0; !ec && it != end && n < 20000; it.increment(ec), ++n) {
                if (it.depth() > 6) { it.disable_recursion_pending(); continue; }
                if (it->path().extension() != ".desktop") continue;
                std::ifstream f(it->path());
                std::string line, cls, icon;
                bool entry = false;
                while (std::getline(f, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty() && line[0] == '[') entry = line == "[Desktop Entry]";
                    else if (entry && line.rfind("StartupWMClass=", 0) == 0) cls = line.substr(15);
                    else if (entry && line.rfind("Icon=", 0) == 0) icon = line.substr(5);
                }
                if (!cls.empty() && !icon.empty()) index[lowered(cls)] = icon;
            }
        }
    }
    auto it = index.find(lowered(appId));
    return it == index.end() ? std::string() : it->second;
}

std::mutex exeMu;
std::map<std::string, uint32_t> exeProcesses;  // lowered app id -> pid (setExeProcess)

// The icon of `proc` (a /proc/<pid> folder) when its program is `want` (lowered "foo.exe"): its
// Windows path mapped through its prefix (WINEPREFIX's dosdevices), the icon read out of the exe.
std::string exeIconOf(const fs::path &proc, const std::string &want) {
    std::ifstream c(proc / "cmdline", std::ios::binary);
    std::string arg0;
    std::getline(c, arg0, '\0');
    const size_t cut = arg0.find_last_of("\\/");
    if (arg0.empty() || lowered(cut == std::string::npos ? arg0 : arg0.substr(cut + 1)) != want) return "";
    std::string onDisk = arg0;
    if (arg0.size() > 3 && std::isalpha(static_cast<unsigned char>(arg0[0])) && arg0[1] == ':' && arg0[2] == '\\') {
        // C:\Program Files\Foo\foo.exe → <prefix>/dosdevices/c:/Program Files/Foo/foo.exe
        std::ifstream e(proc / "environ", std::ios::binary);
        std::string var, prefix;
        while (std::getline(e, var, '\0'))
            if (var.rfind("WINEPREFIX=", 0) == 0) prefix = var.substr(11);
        if (prefix.empty()) {
            const char *h = std::getenv("HOME");
            prefix = std::string(h ? h : "") + "/.wine";
        }
        std::string rest = arg0.substr(3);
        std::replace(rest.begin(), rest.end(), '\\', '/');
        onDisk = prefix + "/dosdevices/" + char(std::tolower(static_cast<unsigned char>(arg0[0]))) + ":/" + rest;
    }
    if (onDisk.empty() || onDisk[0] != '/') return "";
    return stillwater::pe::cachedIconPng(onDisk);
}

// A Windows program's window (Wine / Proton, through XWayland: its app id is the exe's name,
// "notepad.exe"): the process behind it when known (setExeProcess), else a running process of
// this account with that name.
std::string runningExeIcon(const std::string &appId) {
    const std::string want = lowered(appId);
    if (want.size() < 5 || want.compare(want.size() - 4, 4, ".exe") != 0) return "";
    uint32_t known = 0;
    {
        std::lock_guard<std::mutex> lk(exeMu);
        if (auto it = exeProcesses.find(want); it != exeProcesses.end()) known = it->second;
    }
    if (known)
        if (std::string png = exeIconOf("/proc/" + std::to_string(known), want); !png.empty()) return png;
    const uid_t me = ::getuid();
    std::error_code ec;
    for (fs::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string pid = it->path().filename().string();
        if (pid.empty() || !std::all_of(pid.begin(), pid.end(), ::isdigit)) continue;
        struct stat st{};
        if (::stat(it->path().c_str(), &st) != 0 || st.st_uid != me) continue;
        if (std::string png = exeIconOf(it->path(), want); !png.empty()) return png;
    }
    return "";
}

struct AgentIcons {
    std::mutex mu;
    bool on = false;
    std::map<std::pair<std::string, std::string>, std::string> answers;  // (kind, name) -> path
    std::set<std::pair<std::string, std::string>> asked;
    std::vector<std::pair<std::string, std::string>> queue;
    std::atomic<uint64_t> epoch{1};
};
AgentIcons &agentIcons() {
    static AgentIcons a;
    return a;
}
// What the agent said, or "" after queueing the question (once per name).
std::string askAgent(const std::string &kind, const std::string &name) {
    AgentIcons &a = agentIcons();
    std::lock_guard<std::mutex> lk(a.mu);
    if (!a.on || name.empty()) return "";
    const auto key = std::make_pair(kind, name);
    if (auto it = a.answers.find(key); it != a.answers.end()) return it->second;
    if (a.asked.insert(key).second) a.queue.push_back(key);
    return "";
}
}  // namespace

void setExeProcess(const std::string &appId, uint32_t pid) {
    std::lock_guard<std::mutex> lk(exeMu);
    if (exeProcesses.size() > 256) exeProcesses.clear();
    exeProcesses[lowered(appId)] = pid;
}

void setIconAgentMode(bool on) {
    AgentIcons &a = agentIcons();
    std::lock_guard<std::mutex> lk(a.mu);
    a.on = on;
    a.answers.clear(), a.asked.clear(), a.queue.clear();
    a.epoch.fetch_add(1);
}

void iconAgentAnswer(const std::string &kind, const std::string &name, const std::string &path) {
    AgentIcons &a = agentIcons();
    std::lock_guard<std::mutex> lk(a.mu);
    if (!a.on) return;
    a.answers[{kind, name}] = path;
    if (!path.empty()) a.epoch.fetch_add(1);
}

std::vector<std::pair<std::string, std::string>> iconAgentTake() {
    AgentIcons &a = agentIcons();
    std::lock_guard<std::mutex> lk(a.mu);
    std::vector<std::pair<std::string, std::string>> out;
    out.swap(a.queue);
    return out;
}

uint64_t iconEpoch() { return agentIcons().epoch.load(); }

void iconsChanged() { agentIcons().epoch.fetch_add(1); }

namespace {
std::mutex ownMu;
std::map<std::string, std::string> &ownIcons() {
    static std::map<std::string, std::string> m;
    return m;
}
std::string ownIcon(const std::string &appId) {
    std::lock_guard<std::mutex> lk(ownMu);
    auto it = ownIcons().find(appId);
    return it == ownIcons().end() ? std::string() : it->second;
}
}  // namespace

void setOwnIcon(const std::string &appId, const std::string &path) {
    if (appId.empty()) return;
    {
        std::lock_guard<std::mutex> lk(ownMu);
        auto &m = ownIcons();
        auto it = m.find(appId);
        if (path.empty()) {
            if (it == m.end()) return;
            m.erase(it);
        } else {
            if (it != m.end() && it->second == path) return;
            m[appId] = path;
        }
    }
    iconsChanged();
}

std::string iconNameOf(const std::string &appId) {
    if (SessionApp a; appId.empty() || findSessionApp(appId, a)) return "";
    const auto dirs = dataDirs();
    const std::string icon = desktopIcon(appId, dirs);
    return icon.empty() ? wmClassIcon(appId, dirs) : icon;
}

namespace {
std::mutex standInMu;
std::shared_ptr<const IconStandIn> standIn;
}  // namespace

void setIconStandIn(IconStandIn f) {
    {
        std::lock_guard<std::mutex> lk(standInMu);
        standIn = f ? std::make_shared<const IconStandIn>(std::move(f)) : nullptr;
    }
    iconsChanged();
}

std::string iconPathFor(const std::string &appId) {
    std::string own = iconPathOwn(appId);
    std::shared_ptr<const IconStandIn> f;
    {
        std::lock_guard<std::mutex> lk(standInMu);
        f = standIn;
    }
    if (!f || appId.empty()) return own;
    static std::mutex mu;
    static std::map<std::string, std::string> had;
    const std::string key = std::to_string(stillwater::account::generation()) + '\n' + std::to_string(iconEpoch()) + '\n' + appId + '\n' + own;
    {
        std::lock_guard<std::mutex> lk(mu);
        if (auto it = had.find(key); it != had.end()) return it->second;
    }
    if (const std::string p = (*f)(appId, iconNameOf(appId), own); !p.empty()) own = p;
    std::lock_guard<std::mutex> lk(mu);
    if (had.size() > 4000) had.clear();
    return had[key] = own;
}

std::string iconPathOwn(const std::string &appId) {
    if (appId.empty()) return "";
    static std::mutex mu;
    static std::map<std::string, std::string> cache;
    const std::string key = std::to_string(stillwater::account::generation()) + '\n' + std::to_string(iconEpoch()) + '\n' +
                            std::to_string(sessionAppsVersion()) + '\n' + appId;
    {
        std::lock_guard<std::mutex> lk(mu);
        if (auto it = cache.find(key); it != cache.end()) return it->second;
    }
    std::string p = iconPathLocal(appId);
    if (p.empty()) p = askAgent("app", appId);
    if (p.empty()) p = ownIcon(appId);  // the window's own, when nothing installed names one
    std::lock_guard<std::mutex> lk(mu);
    cache[key] = p;
    return p;
}

std::string iconPathLocal(const std::string &appId) {
    if (appId.empty()) return "";
    // A plugin app (util/session_apps.hpp): its own icon file, nothing in the themes.
    if (SessionApp a; findSessionApp(appId, a)) return exists(a.icon) ? a.icon : std::string();
    const auto dirs = dataDirs();
    std::string icon = desktopIcon(appId, dirs);
    if (icon.empty()) icon = wmClassIcon(appId, dirs);
    if (icon.empty()) {
        // No entry: a theme icon by the id itself, else (a Windows program) the exe's own
        if (std::string p = themeLookup(appId, dirs); !p.empty()) return p;
        return runningExeIcon(appId);
    }
    if (icon[0] == '/') {
        if (exists(icon)) return icon;
        // An absolute path into the account's real home, which this process may not read (another
        // account, the compositor's own since phase 7): the same file in its mirror.
        const size_t at = icon.find("/.local/share/");
        if (at != std::string::npos) {
            const std::string m = stillwater::account::dataHome() + icon.substr(at + 13);
            if (exists(m)) return m;
        }
        return "";
    }
    return themeLookup(icon, dirs);
}

std::string themeIconPath(const std::string &name, const char *context) {
    if (name.empty()) return "";
    if (name[0] == '/') return exists(name) ? name : "";
    // Theme lookups read index.theme files: kept for the process (a theme change shows after a reload).
    static std::mutex mu;
    static std::map<std::string, std::string> cache;
    // Per account too: its own ~/.icons and data dir (util/account.hpp).
    const std::string key = std::to_string(stillwater::account::generation()) + '\n' + std::to_string(iconEpoch()) + '\n' + context + '\n' + name;
    {
        std::lock_guard<std::mutex> lk(mu);
        if (auto it = cache.find(key); it != cache.end()) return it->second;
    }
    std::string path = themeLookup(name, dataDirs(), context);
    if (path.empty()) path = askAgent(context, name);
    std::lock_guard<std::mutex> lk(mu);
    cache[key] = path;
    return path;
}

}  // namespace stillwater::iface

namespace stillwater::iface {

std::string actionIconPath(const std::string &name) {
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const std::string &d : dataDirs()) {
        for (const char *rel : {"/icons/Adwaita/symbolic/ui/", "/icons/Adwaita/scalable/ui/", "/icons/hicolor/scalable/actions/"})
            if (fs::is_regular_file(d + rel + name + ".svg", ec)) return d + rel + name + ".svg";
        for (const auto &t : fs::directory_iterator(d + "/icons", ec)) {
            for (const char *size : {"scalable", "24", "22", "16"}) {
                for (const std::string &sub : {std::string("/actions/") + size + "/", std::string("/") + size + "/actions/"}) {
                    const std::string p = t.path().string() + sub + name + ".svg";
                    if (fs::is_regular_file(p, ec)) return p;
                }
            }
        }
    }
    return "";
}

}  // namespace stillwater::iface
