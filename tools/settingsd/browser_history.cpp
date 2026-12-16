#include "browser_history.hpp"

#include "util/file_attribution.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

namespace settingsd::history {

namespace {

namespace json = stillwater::json;

constexpr int64_t kMtimeSlackMs = 2 * 60 * 1000;
// Chrome's timestamps are microseconds since 1601-01-01.
constexpr int64_t kChromeEpochOffsetMs = 11644473600000LL;

struct ChromiumBrowser {
    const char *configDir;  // under $HOME: one folder per profile
    const char *comm;
    std::vector<std::string> desktopIds;  // the browser's own entry, the first installed wins
    const char *pwaPrefix;                // PWA entries are <prefix>-<app id>-<profile>.desktop
};

struct FirefoxRoot {
    const char *profilesDir;
    const char *comm;
    std::vector<std::string> desktopIds;
    bool appPerProfile;  // firefoxpwa: each profile is one web app
};

const std::vector<ChromiumBrowser> &chromiumBrowsers() {
    static const std::vector<ChromiumBrowser> b = {
        {".config/google-chrome", "chrome", {"google-chrome.desktop"}, "chrome"},
        {".config/google-chrome-beta", "chrome", {"google-chrome-beta.desktop"}, "chrome"},
        {".config/chromium", "chromium", {"chromium-browser.desktop", "chromium.desktop"}, "chromium"},
        {".config/BraveSoftware/Brave-Browser", "brave", {"brave-browser.desktop"}, "brave"},
        {".config/microsoft-edge", "msedge", {"microsoft-edge.desktop"}, "msedge"},
        {".config/vivaldi", "vivaldi-bin", {"vivaldi-stable.desktop"}, "vivaldi"},
        {".var/app/com.google.Chrome/config/google-chrome", "chrome", {"com.google.Chrome.desktop"}, "com.google.Chrome.flextop.chrome"},
        {".var/app/org.chromium.Chromium/config/chromium", "chromium", {"org.chromium.Chromium.desktop"}, "org.chromium.Chromium.flextop.chromium"},
        {".var/app/com.brave.Browser/config/BraveSoftware/Brave-Browser", "brave", {"com.brave.Browser.desktop"}, "com.brave.Browser.flextop.brave"},
    };
    return b;
}

const std::vector<FirefoxRoot> &firefoxRoots() {
    static const std::vector<FirefoxRoot> r = {
        {".local/share/firefoxpwa/profiles", "firefox", {}, true},
        {".mozilla/firefox", "firefox", {"firefox.desktop", "org.mozilla.firefox.desktop"}, false},
        {".var/app/org.mozilla.firefox/.mozilla/firefox", "firefox", {"org.mozilla.firefox.desktop"}, false},
        {".librewolf", "librewolf", {"librewolf.desktop"}, false},
    };
    return r;
}

std::string home() {
    const char *h = std::getenv("HOME");
    return h ? h : "";
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

// The first id that is installed under exactly that name.
std::string installedDesktopId(const std::vector<std::string> &ids) {
    for (const std::string &id : ids)
        if (auto app = stillwater::attribution::findApp(id); app && lower(app->id) == lower(id)) return app->id;
    return {};
}

std::string canonical(const std::string &p) {
    char buf[PATH_MAX];
    return ::realpath(p.c_str(), buf) ? std::string(buf) : std::string();
}

int64_t mtimeMs(const std::string &p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
}

// Profile folders under root holding dbName ("Default", "Profile 3").
std::vector<std::string> profilesWith(const std::string &root, const char *dbName) {
    std::vector<std::string> out;
    DIR *d = ::opendir(root.c_str());
    if (!d) return out;
    while (dirent *e = ::readdir(d)) {
        if (e->d_name[0] == '.') continue;
        struct stat st{};
        if (::stat((root + "/" + e->d_name + "/" + dbName).c_str(), &st) == 0) out.push_back(e->d_name);
    }
    ::closedir(d);
    return out;
}

// A database untouched since before the window opened can't hold a record from inside it:
// most are never opened (or copied).
bool touchedSince(const std::string &db, int64_t sinceMs) {
    int64_t newest = mtimeMs(db);
    for (const char *suffix : {"-wal", "-journal"}) newest = std::max(newest, mtimeMs(db + suffix));
    return newest >= sinceMs - kMtimeSlackMs;
}

// file:///path%20with%20spaces?params
std::string fileUri(const std::string &path, const char *params) {
    std::string uri = "file:";
    for (unsigned char c : path) {
        if (std::isalnum(c) || std::strchr("/-._~", c)) uri += char(c);
        else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", c);
            uri += hex;
        }
    }
    if (params && *params) uri += std::string("?") + params;
    return uri;
}

// A lock the browser holds shows at the first query, not at the open.
sqlite3 *openDb(const std::string &file, const char *params, bool readOnly) {
    sqlite3 *db = nullptr;
    const int flags = (readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE) | SQLITE_OPEN_URI | SQLITE_OPEN_NOMUTEX;
    if (sqlite3_open_v2(fileUri(file, params).c_str(), &db, flags, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 0);
    if (sqlite3_exec(db, "SELECT 1 FROM sqlite_master LIMIT 1", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(db);
        return nullptr;
    }
    return db;
}

bool copyFile(const std::string &from, const std::string &to) {
    FILE *in = std::fopen(from.c_str(), "rb");
    if (!in) return false;
    FILE *out = std::fopen(to.c_str(), "wb");
    if (!out) return std::fclose(in), false;
    char buf[65536];
    size_t n;
    bool ok = true;
    while ((n = std::fread(buf, 1, sizeof buf, in)) > 0)
        if (std::fwrite(buf, 1, n, out) != n) ok = false;
    std::fclose(in);
    return std::fclose(out) == 0 && ok;
}

// fn(db) against the database at file, read without locking it: immutable for Chrome's
// rollback-journal History; for Firefox's a read-only open, else a private copy (db + WAL).
void withDatabase(const std::string &file, bool chromium, const std::function<void(sqlite3 *)> &fn) {
    if (chromium) {
        if (sqlite3 *db = openDb(file, "immutable=1", true)) fn(db), sqlite3_close(db);
        return;
    }
    if (sqlite3 *db = openDb(file, "mode=ro", true)) {
        fn(db);
        sqlite3_close(db);
        return;
    }
    const char *tmp = std::getenv("TMPDIR");
    std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/settingsd-places-XXXXXX";
    if (!::mkdtemp(dir.data())) return;
    const std::string copy = dir + "/places.sqlite";
    if (copyFile(file, copy)) {
        copyFile(file + "-wal", copy + "-wal");
        // Opened read-write, so SQLite replays the copied WAL into it.
        if (sqlite3 *db = openDb(copy, nullptr, false)) fn(db), sqlite3_close(db);
    }
    for (const char *suffix : {"", "-wal", "-shm", "-journal"}) ::unlink((copy + suffix).c_str());
    ::rmdir(dir.c_str());
}

std::string column(sqlite3_stmt *st, int i) {
    if (i < 0) return {};
    const unsigned char *t = sqlite3_column_text(st, i);
    return t ? reinterpret_cast<const char *>(t) : "";
}

int columnIndex(sqlite3_stmt *st, const char *name) {
    for (int i = 0, n = sqlite3_column_count(st); i < n; ++i)
        if (std::strcmp(sqlite3_column_name(st, i), name) == 0) return i;
    return -1;
}

void readChromium(const ChromiumBrowser &browser, int64_t sinceMs, std::vector<Download> &out) {
    const std::string root = home() + "/" + browser.configDir;
    struct stat st{};
    if (::stat(root.c_str(), &st) != 0) return;
    const std::string browserId = installedDesktopId(browser.desktopIds);
    for (const std::string &profile : profilesWith(root, "History")) {
        const std::string dbPath = root + "/" + profile + "/History";
        if (!touchedSince(dbPath, sinceMs)) continue;
        withDatabase(dbPath, true, [&](sqlite3 *db) {
            sqlite3_stmt *q = nullptr;
            // SELECT *: by_web_app_id only exists in newer schemas.
            if (sqlite3_prepare_v2(db, "SELECT * FROM downloads WHERE state = 1 AND end_time >= ? ORDER BY end_time DESC", -1, &q, nullptr) != SQLITE_OK) return;
            sqlite3_bind_int64(q, 1, (sinceMs - kMtimeSlackMs + kChromeEpochOffsetMs) * 1000);
            const int targetCol = columnIndex(q, "target_path"), tabCol = columnIndex(q, "tab_url"), endCol = columnIndex(q, "end_time"),
                      appCol = columnIndex(q, "by_web_app_id");
            if (targetCol >= 0 && endCol >= 0) {
                while (sqlite3_step(q) == SQLITE_ROW) {
                    Download d;
                    d.path = canonical(column(q, targetCol));
                    if (d.path.empty()) continue;  // since moved or deleted
                    d.sourceUrl = column(q, tabCol);
                    d.browser = browser.comm;
                    d.endMs = sqlite3_column_int64(q, endCol) / 1000 - kChromeEpochOffsetMs;
                    d.desktopId = browserId;
                    if (const std::string appId = column(q, appCol); !appId.empty()) {
                        d.chromeAppId = appId;
                        d.chromeProfileDir = profile;
                        // Chrome names the entry after the profile folder, spaces as '_'.
                        std::string underscored = profile;
                        std::replace(underscored.begin(), underscored.end(), ' ', '_');
                        const std::string pre = std::string(browser.pwaPrefix) + "-" + appId + "-";
                        if (const std::string pwa = installedDesktopId({pre + profile + ".desktop", pre + underscored + ".desktop"}); !pwa.empty())
                            d.desktopId = pwa;
                    }
                    out.push_back(std::move(d));
                }
            }
            sqlite3_finalize(q);
        });
    }
}

std::string urlToPath(const std::string &url) {
    if (url.rfind("file://", 0) != 0) return {};
    std::string out;
    for (size_t i = 7; i < url.size(); ++i) {
        if (url[i] == '%' && i + 2 < url.size()) {
            out += char(std::strtol(url.substr(i + 1, 2).c_str(), nullptr, 16));
            i += 2;
        } else {
            out += url[i];
        }
    }
    return out;
}

void readFirefox(const FirefoxRoot &root, int64_t sinceMs, std::vector<Download> &out) {
    const std::string dir = home() + "/" + root.profilesDir;
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0) return;
    const std::string browserId = installedDesktopId(root.desktopIds);
    for (const std::string &profile : profilesWith(dir, "places.sqlite")) {
        const std::string dbPath = dir + "/" + profile + "/places.sqlite";
        if (!touchedSince(dbPath, sinceMs)) continue;
        withDatabase(dbPath, false, [&](sqlite3 *db) {
            sqlite3_stmt *q = nullptr;
            const char *sql =
                "SELECT d.content, p.url, d.dateAdded, "
                "  (SELECT m.content FROM moz_annos m "
                "     JOIN moz_anno_attributes ma ON ma.id = m.anno_attribute_id "
                "    WHERE ma.name = 'downloads/metaData' AND m.place_id = d.place_id) "
                "FROM moz_annos d "
                "JOIN moz_anno_attributes a ON a.id = d.anno_attribute_id "
                "JOIN moz_places p ON p.id = d.place_id "
                "WHERE a.name = 'downloads/destinationFileURI' AND d.lastModified >= ? "
                "ORDER BY d.lastModified DESC";
            if (sqlite3_prepare_v2(db, sql, -1, &q, nullptr) != SQLITE_OK) return;
            sqlite3_bind_int64(q, 1, (sinceMs - kMtimeSlackMs) * 1000);  // PRTime: µs since the epoch
            while (sqlite3_step(q) == SQLITE_ROW) {
                Download d;
                d.path = canonical(urlToPath(column(q, 0)));
                if (d.path.empty()) continue;
                const json::Value meta = json::parse(column(q, 3));
                // state 1 = finished; a record without metadata predates it being written.
                if (meta.isObject() && !meta.o.empty() && int(meta.num("state", -1)) != 1) continue;
                d.sourceUrl = column(q, 1);
                d.browser = root.comm;
                d.endMs = meta.isObject() && meta.get("endTime") ? int64_t(meta.num("endTime")) : sqlite3_column_int64(q, 2) / 1000;
                d.desktopId = browserId;
                if (root.appPerProfile) {
                    d.firefoxProfileUlid = profile;
                    if (const std::string site = stillwater::attribution::firefoxPwaSiteId(profile); !site.empty())
                        d.desktopId = installedDesktopId({"FFPWA-" + site + ".desktop"});
                }
                out.push_back(std::move(d));
            }
            sqlite3_finalize(q);
        });
    }
}

std::vector<Download> collect(int64_t sinceMs, const std::string &family) {
    std::vector<Download> out;
    if (family != "part")
        for (const ChromiumBrowser &b : chromiumBrowsers()) readChromium(b, sinceMs, out);
    if (family != "crdownload")
        for (const FirefoxRoot &r : firefoxRoots()) readFirefox(r, sinceMs, out);
    std::sort(out.begin(), out.end(), [](const Download &a, const Download &b) { return a.endMs > b.endMs; });
    return out;
}

}  // namespace

bool matchesMtime(const Download &d, int64_t mtime) { return std::llabs(d.endMs - mtime) <= kMtimeSlackMs; }

std::optional<Download> lookup(const std::string &path, int64_t mtime, const std::string &family) {
    const std::string c = canonical(path);
    if (c.empty()) return std::nullopt;
    std::optional<Download> best;
    for (Download &d : collect(mtime - kMtimeSlackMs, family)) {
        if (d.path != c || !matchesMtime(d, mtime)) continue;
        if (!best || std::llabs(d.endMs - mtime) < std::llabs(best->endMs - mtime)) best = std::move(d);
    }
    return best;
}

std::vector<Download> since(int64_t sinceMs) { return collect(sinceMs, {}); }

bool isBrowserComm(const std::string &comm) {
    static const char *const names[] = {"chrome", "chromium", "chromium-browse", "brave", "msedge", "vivaldi-bin", "opera", "thorium",
                                        "firefox", "firefox-bin", "librewolf", "floorp", "waterfox", "zen", "zen-bin"};
    for (const char *n : names)
        if (comm == n) return true;
    return false;
}

}  // namespace settingsd::history
