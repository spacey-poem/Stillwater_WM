#include "util/file_attribution.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace stillwater::attribution {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::string trim(const std::string &s) {
    const auto b = s.find_first_not_of(" \t\r");
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r") - b + 1);
}

std::string home() { return stillwater::account::home(); }

std::string dataHome() { return stillwater::account::dataHome(); }

std::string baseName(const std::string &p) {
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

struct Index {
    std::unordered_map<std::string, App> byId;    // lowered file name ("x.desktop")
    std::unordered_map<std::string, App> byName;  // lowered Name
    std::chrono::steady_clock::time_point builtAt{};
    bool built = false;
};

// [Desktop Entry] Name, Icon, Hidden.
bool readEntry(const std::string &path, App &app) {
    std::ifstream in(path);
    if (!in) return false;
    bool inEntry = false, hidden = false;
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') {
            if (inEntry) break;
            inEntry = line == "[Desktop Entry]";
            continue;
        }
        if (!inEntry) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(line.substr(0, eq)), value = trim(line.substr(eq + 1));
        if (key == "Name") app.name = value;
        else if (key == "Icon") app.icon = value;
        else if (key == "Hidden") hidden = lower(value) == "true";
    }
    return !hidden && !app.name.empty();
}

Index &index() {
    static Index idx;
    const auto now = std::chrono::steady_clock::now();
    if (idx.built && now - idx.builtAt < std::chrono::seconds(30)) return idx;
    idx = Index{};
    idx.built = true;
    idx.builtAt = now;
    for (const std::string &dir : applicationDirs()) {
        DIR *d = ::opendir(dir.c_str());
        if (!d) continue;
        while (dirent *e = ::readdir(d)) {
            const std::string file = e->d_name;
            if (file.size() <= 8 || file.compare(file.size() - 8, 8, ".desktop") != 0) continue;
            const std::string key = lower(file);
            if (idx.byId.count(key)) continue;  // the first folder wins
            App app;
            app.id = file;
            if (!readEntry(dir + "/" + file, app)) continue;
            idx.byName.emplace(lower(app.name), app);
            idx.byId.emplace(key, std::move(app));
        }
        ::closedir(d);
    }
    return idx;
}

}  // namespace

std::vector<std::string> applicationDirs() {
    std::vector<std::string> dirs{dataHome() + "/applications"};
    const char *data = std::getenv("XDG_DATA_DIRS");
    std::stringstream list(data && *data ? data : "/usr/local/share:/usr/share");
    for (std::string dir; std::getline(list, dir, ':');)
        if (!dir.empty()) dirs.push_back(dir + "/applications");
    for (const std::string &d : {dataHome() + "/flatpak/exports/share/applications", std::string("/var/lib/flatpak/exports/share/applications")})
        if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    return dirs;
}

std::optional<App> findApp(const std::string &id) {
    if (id.empty()) return std::nullopt;
    static std::mutex mu;
    std::lock_guard lock(mu);
    const Index &idx = index();
    const std::string l = lower(id);
    const std::string want = l.size() > 8 && l.compare(l.size() - 8, 8, ".desktop") == 0 ? l : l + ".desktop";
    if (auto it = idx.byId.find(want); it != idx.byId.end()) return it->second;
    if (auto it = idx.byName.find(l); it != idx.byName.end()) return it->second;
    return std::nullopt;
}

std::string firefoxPwaSiteId(const std::string &profileUlid) {
    std::ifstream in(home() + "/.local/share/firefoxpwa/config.json", std::ios::binary);
    if (!in || profileUlid.empty()) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    const json::Value cfg = json::parse(ss.str());
    const json::Value *profiles = cfg.isObject() ? cfg.get("profiles") : nullptr;
    const json::Value *profile = profiles ? profiles->get(profileUlid) : nullptr;
    const json::Value *sites = profile ? profile->get("sites") : nullptr;
    if (!sites || sites->kind != json::Value::Array || sites->a.empty() || sites->a[0].kind != json::Value::String) return {};
    return sites->a[0].s;
}

std::optional<App> writerApp(const json::Value &entry) {
    if (!entry.isObject()) return std::nullopt;
    // A PWA shares its browser's binary (and often its profile): only its launch args, or
    // firefoxpwa's profile, name it. Exact desktop ids, never a guess.
    if (const std::string chrome = entry.str("chrome_app_id"); !chrome.empty())
        if (auto app = findApp("chrome-" + chrome + "-" + entry.str("chrome_profile_dir") + ".desktop")) return app;
    if (const std::string ulid = entry.str("firefox_profile_ulid"); !ulid.empty())
        if (const std::string site = firefoxPwaSiteId(ulid); !site.empty())
            if (auto app = findApp("FFPWA-" + site + ".desktop")) return app;
    // The browser's own download history named it (after the PWA ids, so a renamed PWA entry
    // still isn't credited to the browser).
    if (auto app = findApp(entry.str("desktop_id"))) return app;
    if (const std::string flatpak = entry.str("flatpak_id"); !flatpak.empty()) return findApp(flatpak);
    const std::string exe = baseName(entry.str("exe"));
    if (exe.size() >= 3) return findApp(exe);
    return std::nullopt;
}

std::string fallbackName(const json::Value &entry) {
    const std::string flatpak = entry.str("flatpak_id");
    return flatpak.empty() ? entry.str("app_name") : flatpak;
}

Writer describe(const json::Value &entry) {
    Writer w;
    if (!entry.isObject()) return w;
    if (auto app = writerApp(entry)) {
        w.name = app->name;
        w.icon = app->icon;
    }
    if (w.name.empty()) {
        w.name = fallbackName(entry);
        if (!w.name.empty()) w.name[0] = char(std::toupper(static_cast<unsigned char>(w.name[0])));
    }
    w.sourceUrl = entry.str("source_url");
    w.timeMs = parseIsoMs(entry.str("timestamp"));
    return w;
}

int64_t parseIsoMs(const std::string &iso) {
    int y, mo, d, h, mi, s;
    int consumed = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d%n", &y, &mo, &d, &h, &mi, &s, &consumed) != 6) return 0;
    std::tm tm{};
    tm.tm_year = y - 1900, tm.tm_mon = mo - 1, tm.tm_mday = d, tm.tm_hour = h, tm.tm_min = mi, tm.tm_sec = s;
    std::string rest = iso.substr(size_t(consumed));
    if (!rest.empty() && rest[0] == '.') rest.erase(0, rest.find_first_not_of("0123456789", 1));  // fractions
    if (rest.empty()) {
        tm.tm_isdst = -1;
        return int64_t(std::mktime(&tm)) * 1000;
    }
    int64_t t = int64_t(timegm(&tm));
    int oh = 0, om = 0;
    if ((rest[0] == '+' || rest[0] == '-') && std::sscanf(rest.c_str() + 1, "%d:%d", &oh, &om) >= 1) t -= (rest[0] == '+' ? 1 : -1) * (oh * 3600 + om * 60);
    return t * 1000;
}

std::string hostOf(const std::string &url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return {};
    std::string host = url.substr(scheme + 3);
    host = host.substr(0, host.find_first_of("/?#"));
    if (const size_t at = host.rfind('@'); at != std::string::npos) host.erase(0, at + 1);
    return host;
}

}  // namespace stillwater::attribution
