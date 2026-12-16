// Native palette provider over files on disk (ipc/palette_native.cpp has the registry):
//
//   Downloads  (MyShell repo system/downloadsprovider.cpp) the 50 newest files in ~/Downloads,
//              each with Open / Show in Folder and, when the shell's file tracker attributed it
//              (downloaded_files.json), "Downloaded by <app>" and "From <host>"
//
// Read when the palette opens (rows only matter while it's up); a file is parsed again only when
// its mtime changed.
#include "interface.hpp"
#include "util/account.hpp"

#include "services/desktop_files.hpp"
#include "services/launcher.hpp"
#include "services/palette_native.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace stillwater::iface {

namespace {

std::string home() { return stillwater::account::home(); }

std::string dataHome() { return stillwater::account::dataHome(); }

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int64_t mtimeOf(const std::string &path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : -1;
}

std::string lowerExt(const std::string &name) {
    const size_t dot = name.rfind('.');
    std::string e = dot == std::string::npos ? std::string() : name.substr(dot + 1);
    for (char &c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

// As the shell's humanFileSize: one decimal under 10.
std::string humanSize(int64_t bytes) {
    static const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double size = double(bytes);
    int unit = 0;
    while (size >= 1024.0 && unit < 4) size /= 1024.0, ++unit;
    if (unit == 0) return std::to_string(bytes) + " B";
    char buf[32];
    std::snprintf(buf, sizeof buf, size < 10 ? "%.1f %s" : "%.0f %s", size, units[unit]);
    return buf;
}

// As the shell's humanRelativeTime.
std::string humanAgo(time_t when) {
    const int64_t secs = int64_t(std::time(nullptr)) - int64_t(when);
    if (secs < 60) return "just now";
    const int64_t mins = secs / 60;
    if (mins < 60) return std::to_string(mins) + " min ago";
    const int64_t hours = mins / 60;
    if (hours < 24) return std::to_string(hours) + " hr ago";
    const int64_t days = hours / 24;
    if (days < 7) return std::to_string(days) + " day" + (days == 1 ? "" : "s") + " ago";
    char buf[32];
    struct tm tm{};
    localtime_r(&when, &tm);
    std::strftime(buf, sizeof buf, "%b %-d", &tm);
    return buf;
}

// "https://www.example.com:8080/x" -> "www.example.com" (QUrl::host).
std::string hostOf(const std::string &url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return {};
    std::string h = url.substr(scheme + 3);
    h = h.substr(0, h.find_first_of("/?#"));
    if (const size_t at = h.rfind('@'); at != std::string::npos) h = h.substr(at + 1);
    if (!h.empty() && h[0] != '[') h = h.substr(0, h.find(':'));
    for (char &c : h) c = char(std::tolower(static_cast<unsigned char>(c)));
    return h;
}

std::string baseName(const std::string &p) {
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

}  // namespace

// ── Downloads ──

// The shell's file tracker (system/filetracker.cpp), by canonical path: who wrote each file.
void Interface::paletteTrackerLoad() {
    const std::string path = dataHome() + "/MyShell/TelemetryService/downloaded_files.json";
    const int64_t m = mtimeOf(path);
    if (m == paletteTrackerMtime_) return;
    paletteTrackerMtime_ = m;
    paletteTracker_.clear();
    json::Value v = json::parse(readFile(path));
    if (!v.isObject()) return;
    for (auto &[k, e] : v.o)
        if (e.isObject()) paletteTracker_.emplace(k, std::move(e));
}

// FileAttribution::writerApp, then fallbackName: the app's name, "" if nothing says.
std::string Interface::paletteDownloader(const json::Value &e) {
    std::shared_ptr<const svc::AppCatalog> cat = apps_ ? apps_->get() : nullptr;
    auto find = [&](const std::string &id) -> const svc::AppEntry * { return cat && !id.empty() ? cat->findLoose(id) : nullptr; };
    const svc::AppEntry *app = nullptr;
    if (const std::string chrome = e.str("chrome_app_id"); !chrome.empty()) app = find("chrome-" + chrome + "-" + e.str("chrome_profile_dir") + ".desktop");
    if (!app) {
        if (const std::string ulid = e.str("firefox_profile_ulid"); !ulid.empty()) {
            // firefoxpwa's config.json: a profile's first site names its desktop file.
            const json::Value cfg = json::parse(readFile(dataHome() + "/firefoxpwa/config.json"));
            const json::Value *profiles = cfg.isObject() ? cfg.get("profiles") : nullptr;
            const json::Value *profile = profiles ? profiles->get(ulid) : nullptr;
            const json::Value *sites = profile ? profile->get("sites") : nullptr;
            if (sites && sites->isArray() && !sites->a.empty() && sites->a[0].kind == json::Value::String) app = find("FFPWA-" + sites->a[0].s + ".desktop");
        }
    }
    if (!app) app = find(e.str("desktop_id"));
    const std::string flatpak = e.str("flatpak_id");
    if (!app && !flatpak.empty()) app = find(flatpak);
    if (!app && flatpak.empty()) {
        const std::string exe = baseName(e.str("exe"));
        if (exe.size() >= 3) app = find(exe);
    }
    if (app && !app->name.empty()) return app->name;
    return !flatpak.empty() ? flatpak : e.str("app_name");
}

svc::NativeRows Interface::paletteDownloadsRows() {
    svc::NativeRows r;
    const std::string dir = home() + "/Downloads";
    struct File {
        std::string path, name;
        struct stat st;
    };
    std::vector<File> files;
    if (DIR *d = ::opendir(dir.c_str())) {
        while (dirent *de = ::readdir(d)) {
            if (de->d_name[0] == '.') continue;  // QDir::Files: no hidden files
            File f{dir + "/" + de->d_name, de->d_name, {}};
            if (::stat(f.path.c_str(), &f.st) != 0 || !S_ISREG(f.st.st_mode)) continue;
            files.push_back(std::move(f));
        }
        ::closedir(d);
    }
    std::sort(files.begin(), files.end(), [](const File &a, const File &b) {
        return a.st.st_mtim.tv_sec != b.st.st_mtim.tv_sec ? a.st.st_mtim.tv_sec > b.st.st_mtim.tv_sec : a.st.st_mtim.tv_nsec > b.st.st_mtim.tv_nsec;
    });
    if (files.size() > 50) files.resize(50);
    paletteTrackerLoad();
    for (const File &f : files) {
        const std::string ext = lowerExt(f.name);
        if (ext == "part" || ext == "crdownload") continue;  // in progress: back renamed when done
        // Pictures the palette can decode show as themselves (the shell's thumbnails).
        std::string icon;
        if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "gif" || ext == "bmp") icon = "thumb:" + f.path;
        else icon = svc::fileIconPath(f.path);
        if (icon.empty()) icon = "text-x-generic";
        r.items.push_back({f.path, f.name, humanSize(int64_t(f.st.st_size)) + " · " + humanAgo(f.st.st_mtim.tv_sec), icon, f.path});

        std::vector<svc::NativeEntry> &ctx = r.ctx[f.path];
        ctx.push_back({"open", "Open", "", "open_in_new", f.path});
        ctx.push_back({"reveal", "Show in Folder", "", "folder_open", "reveal:" + f.path});
        char real[PATH_MAX];
        const std::string canonical = ::realpath(f.path.c_str(), real) ? std::string(real) : f.path;
        if (auto it = paletteTracker_.find(canonical); it != paletteTracker_.end()) {
            if (const std::string app = paletteDownloader(it->second); !app.empty()) ctx.push_back({"source", "Downloaded by " + app, "", "download", ""});
            if (const std::string host = hostOf(it->second.str("source_url")); !host.empty()) ctx.push_back({"origin", "From " + host, "", "link", ""});
        }
    }
    return r;
}

void Interface::paletteDownloadsActivate(const std::string &action) {
    if (action.rfind("reveal:", 0) == 0) {
        spawnUser(svc::fileRevealCommand(action.substr(7)));
    } else if (!action.empty() && action[0] == '/') {
        spawnUser(svc::launcher::programCommand("xdg-open", {action}));
    }
}

}  // namespace stillwater::iface
