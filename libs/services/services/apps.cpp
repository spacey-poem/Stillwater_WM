#include "services/apps.hpp"
#include "util/session_apps.hpp"
#include "util/icons.hpp"
#include "util/account.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <ctime>
#include <sys/stat.h>

namespace stillwater::svc {

namespace fs = std::filesystem;

namespace {

std::string trimmed(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    return s.substr(b);
}
std::string lowered(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool truth(const std::string &v) { return lowered(v) == "true" || v == "1"; }

// AppManager::searchDirectories(), in its order of precedence.
std::vector<std::string> searchDirs() {
    const stillwater::account::Paths acct = stillwater::account::current();
    const std::string &home = acct.home;
    std::vector<std::string> dirs = {home + "/.local/share/applications", home + "/.local/share/flatpak/exports/share/applications",
                                     "/var/lib/flatpak/exports/share/applications", "/usr/local/share/applications",
                                     "/usr/share/applications"};
    auto add = [&](const std::string &d) {
        if (!d.empty() && std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    };
    if (const char *x = std::getenv("XDG_DATA_DIRS")) {
        std::string cur;
        for (const char *p = x;; ++p) {
            if (*p == ':' || !*p) {
                if (!cur.empty()) add(cur + "/applications");
                cur.clear();
                if (!*p) break;
            } else {
                cur += *p;
            }
        }
    }
    if (!acct.data.empty()) add(acct.data + "/applications");
    return dirs;
}

std::string settingsPath() {
    return stillwater::account::configHome() + "/MyShell/TelemetryService.conf";
}

int64_t mtimeOf(const std::string &p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : 0;
}

std::string detectType(const std::string &path, const std::string &exec, const std::string &id) {
    auto starts = [&](const std::string &s, const char *p) { return lowered(s).rfind(p, 0) == 0; };
    if (starts(id, "chrome-") || starts(id, "msedge-") || starts(id, "brave-") || lowered(exec).find("--app-id=") != std::string::npos) return "chrome-pwa";
    if (starts(id, "ffpwa-") || lowered(exec).find("firefoxpwa") != std::string::npos) return "firefox-pwa";
    if (path.find("/flatpak/") != std::string::npos || starts(trimmed(exec), "flatpak ") || starts(trimmed(exec), "/usr/bin/flatpak ")) return "flatpak";
    return "regular";
}

// AppManager::cleanExec: the XDG field codes (%f %F %u %U %i %c %k ...) dropped,
// with the quotes round one ("%u", '%F').
std::string cleanExec(const std::string &exec) {
    static const std::regex fieldCode(R"((["']?%[a-zA-Z]["']?))");
    return trimmed(std::regex_replace(exec, fieldCode, ""));
}

// OnlyShowIn= / NotShowIn= against XDG_CURRENT_DESKTOP ("MyShellCore:MyShell" in the smithay
// session): an entry for another desktop isn't listed (files-neo's is this session's only)
bool shownHere(const std::string &only, const std::string &notIn) {
    auto split = [](const std::string &v, char sep) {
        std::vector<std::string> out;
        std::string cur;
        for (char c : v + sep) {
            if (c == sep) { if (!trimmed(cur).empty()) out.push_back(trimmed(cur)); cur.clear(); }
            else cur += c;
        }
        return out;
    };
    const char *env = std::getenv("XDG_CURRENT_DESKTOP");
    const auto here = split(env ? env : "", ':');
    auto any = [&](const std::string &list) {
        for (const auto &d : split(list, ';'))
            if (std::find(here.begin(), here.end(), d) != here.end()) return true;
        return false;
    };
    if (!trimmed(only).empty() && !any(only)) return false;
    return !any(notIn);
}

// AppManager::parseDesktopFile: false for what isn't listed.
bool parseDesktop(const std::string &path, AppEntry &out) {
    std::ifstream in(path);
    if (!in) return false;
    const std::string prefix = "[Desktop Action ";
    bool inEntry = false, isApp = false, noDisplay = false, hidden = false, terminal = false, game = false, gameStore = false, shells = false;
    std::string action, name, generic, comment, exec, icon, onlyShowIn, notShowIn, categories;
    std::vector<std::string> order;
    std::map<std::string, AppAction> actions;
    std::map<std::string, std::string> actionExec;
    std::string line;
    while (std::getline(in, line)) {
        line = trimmed(line);
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') {
            inEntry = line == "[Desktop Entry]";
            action.clear();
            if (line.rfind(prefix, 0) == 0 && line.back() == ']') {
                action = line.substr(prefix.size(), line.size() - prefix.size() - 1);
                actions[action].id = action;
            }
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trimmed(line.substr(0, eq)), value = trimmed(line.substr(eq + 1));
        if (!action.empty()) {
            if (key == "Name" && actions[action].name.empty()) actions[action].name = value;
            else if (key == "Exec") actionExec[action] = value;
            continue;
        }
        if (!inEntry) continue;
        if (key == "Type") isApp = isApp || value == "Application";
        else if (key == "Name" && name.empty()) name = value;
        else if (key == "GenericName" && generic.empty()) generic = value;
        else if (key == "Comment" && comment.empty()) comment = value;
        else if (key == "Exec") exec = value;
        else if (key == "Icon") icon = value;
        else if (key == "NoDisplay") noDisplay = truth(value);
        else if (key == "Hidden") hidden = truth(value);
        else if (key == "Terminal") terminal = truth(value);
        else if (key == "Categories") {
            categories = ";" + value + ";";
            game = (";" + value + ";").find(";Game;") != std::string::npos;
            gameStore = (";" + value + ";").find(";PackageManager;") != std::string::npos;
            shells = (";" + value + ";").find(";TerminalEmulator;") != std::string::npos || (";" + value + ";").find(";IDE;") != std::string::npos;
        }
        else if (key == "OnlyShowIn") onlyShowIn = value;
        else if (key == "NotShowIn") notShowIn = value;
        else if (key == "Actions") {
            std::string cur;
            for (char c : value + ";") {
                if (c == ';') {
                    if (!trimmed(cur).empty()) order.push_back(trimmed(cur));
                    cur.clear();
                } else cur += c;
            }
        }
    }
    if (!isApp || noDisplay || hidden || name.empty() || exec.empty() || !shownHere(onlyShowIn, notShowIn)) return false;
    out.id = fs::path(path).filename().string();
    out.name = name, out.genericName = generic, out.comment = comment, out.iconName = icon;
    out.type = detectType(path, exec, out.id);
    out.exec = cleanExec(exec);
    out.terminal = terminal;
    out.game = game;
    out.gameStore = gameStore;
    out.shells = shells || terminal;
    out.categories = categories;
    for (const std::string &a : order) {
        auto it = actions.find(a);
        if (it != actions.end() && !it->second.name.empty() && !actionExec[a].empty()) {
            AppAction act = it->second;
            act.exec = cleanExec(actionExec[a]);
            out.actions.push_back(std::move(act));
        }
    }
    return true;
}

std::vector<std::string> idList(const std::string &v, bool keepEmpty) {
    std::vector<std::string> out;
    if (trimmed(v) == "@Invalid()") return out;  // QSettings' empty list
    size_t at = 0;
    while (at <= v.size()) {
        const size_t comma = std::min(v.find(',', at), v.size());
        std::string id = trimmed(v.substr(at, comma - at));
        if (id == "\"\"") id.clear();
        if (!id.empty() || keepEmpty) out.push_back(id);
        at = comma + 1;
    }
    return out;
}

}  // namespace

namespace {
// A QSettings string with its escapes (\0, \xNN, \n ...) as bytes.
std::string unescapeSettings(const std::string &v) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] != '\\' || i + 1 >= v.size()) {
            out += v[i];
            continue;
        }
        const char c = v[++i];
        if (c == 'x') {
            int n = 0;
            while (i + 1 < v.size() && std::isxdigit(static_cast<unsigned char>(v[i + 1]))) n = n * 16 + (std::isdigit(static_cast<unsigned char>(v[i + 1])) ? v[i + 1] - '0' : (std::tolower(v[i + 1]) - 'a' + 10)), ++i;
            out += char(n & 0xff);
        } else if (c == '0') out += '\0';
        else if (c == 'n') out += '\n';
        else if (c == 't') out += '\t';
        else if (c == 'b') out += '\b';
        else if (c == 'r') out += '\r';
        else if (c == 'a') out += '\a';
        else if (c == 'f') out += '\f';
        else if (c == 'v') out += '\v';
        else out += c;
    }
    return out;
}
// Dock/pinPlacements: a QVariantMap<QString, QString> as QSettings writes it,
// "@Variant(" + the QDataStream bytes: type 8, a count, then each key
// (a QString: byte length, UTF-16BE) and its QVariant (type 10, then the same).
std::map<std::string, std::string> parsePlacements(const std::string &val) {
    std::map<std::string, std::string> out;
    if (val.rfind("@Variant(", 0) != 0 || val.back() != ')') return out;
    const std::string b = unescapeSettings(val.substr(9, val.size() - 10));
    size_t at = 0;
    auto u32 = [&](uint32_t &v) {
        if (at + 4 > b.size()) return false;
        v = (uint32_t(uint8_t(b[at])) << 24) | (uint32_t(uint8_t(b[at + 1])) << 16) | (uint32_t(uint8_t(b[at + 2])) << 8) | uint8_t(b[at + 3]);
        at += 4;
        return true;
    };
    auto str = [&](std::string &s) {
        uint32_t len = 0;
        if (!u32(len) || len == 0xffffffffu || at + len > b.size() || len % 2) return false;
        s.clear();
        for (uint32_t i = 0; i < len; i += 2) {
            const unsigned ch = (unsigned(uint8_t(b[at + i])) << 8) | uint8_t(b[at + i + 1]);
            if (ch < 0x80) s += char(ch);
            else if (ch < 0x800) s += char(0xC0 | ch >> 6), s += char(0x80 | (ch & 0x3F));
            else s += char(0xE0 | ch >> 12), s += char(0x80 | ((ch >> 6) & 0x3F)), s += char(0x80 | (ch & 0x3F));
        }
        at += len;
        return true;
    };
    uint32_t type = 0, count = 0;
    if (!u32(type) || type != 8 || !u32(count) || count > 4096) return out;
    for (uint32_t i = 0; i < count; ++i) {
        std::string k, v;
        uint32_t t = 0;
        if (!str(k) || !u32(t) || t != 10 || !str(v)) break;
        out[k] = v;
    }
    return out;
}
}  // namespace

const AppEntry *AppCatalog::findLoose(const std::string &id) const {
    if (id.empty()) return nullptr;
    const std::string want = lowered(id.size() > 8 && lowered(id.substr(id.size() - 8)) == ".desktop" ? id : id + ".desktop");
    for (const AppEntry &a : apps)
        if (lowered(a.id) == want) return &a;
    for (const AppEntry &a : apps)
        if (lowered(a.name) == lowered(id)) return &a;
    return nullptr;
}

Apps::Apps() { poll(); }

Apps::~Apps() {
    if (worker_.joinable()) worker_.join();
}

namespace {
// When each app was first seen: $XDG_STATE_HOME/stillwater/app-installs, "id<TAB>unix seconds" a
// line. With no file yet, every app there is recorded at 0 (there before: never "new").
std::string installsPath() { return stillwater::account::stateHome() + "/stillwater/app-installs"; }

void recordInstalls(AppCatalog &cat) {
    const std::string path = installsPath();
    std::ifstream in(path);
    const bool first = !in;
    std::string line;
    while (std::getline(in, line)) {
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) cat.installed[line.substr(0, tab)] = std::atoll(line.c_str() + tab + 1);
    }
    const int64_t now = int64_t(std::time(nullptr));
    std::string added;
    for (const AppEntry &a : cat.apps)
        if (cat.installed.emplace(a.id, first ? 0 : now).second) added += a.id + "\t" + std::to_string(cat.installed[a.id]) + "\n";
    if (added.empty() || stillwater::account::stateHome().empty()) return;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream(path, std::ios::app) << added;
}

constexpr int kSlots = 9, kNewMax = 3, kNewLaunches = 5;
constexpr int64_t kNewSeconds = 48 * 3600;

void arrangeShown(AppCatalog &cat) {
    using Slot = AppCatalog::Slot;
    const int64_t now = int64_t(std::time(nullptr));
    cat.shown.assign(kSlots, std::string());
    cat.shownKind.assign(kSlots, Slot::Empty);
    cat.rearrangeAt = 0;
    std::set<std::string> used;
    std::vector<std::pair<std::string, Slot>> pinned, autos, fresh;
    auto launches = [&](const std::string &id) {
        auto it = cat.counts.find(id);
        return it == cat.counts.end() ? 0 : it->second;
    };
    for (const std::string &id : cat.quick)
        if (!id.empty() && cat.find(id) && used.insert(id).second) pinned.push_back({id, Slot::Pinned});
    // Never filled in automatically: an app pinned to the dock, or one with a window open.
    std::set<std::string> taken = used;
    for (const std::string &id : cat.dock)
        if (const AppEntry *a = cat.findLoose(id)) taken.insert(a->id);
    for (const std::string &id : cat.running)
        if (const AppEntry *a = cat.findLoose(id)) taken.insert(a->id);
    for (const AppEntry &a : cat.apps)
        if (cat.running.count(lowered(a.key()))) taken.insert(a.id);
    // New installs: fewest launches first, then the most recently installed.
    std::vector<const AppEntry *> news;
    for (const AppEntry &a : cat.apps) {
        auto it = cat.installed.find(a.id);
        if (it == cat.installed.end() || it->second <= 0 || taken.count(a.id)) continue;
        const int64_t ends = it->second + kNewSeconds;
        if (ends <= now || launches(a.id) >= kNewLaunches) continue;
        news.push_back(&a);
        if (!cat.rearrangeAt || ends < cat.rearrangeAt) cat.rearrangeAt = ends;
    }
    std::stable_sort(news.begin(), news.end(), [&](const AppEntry *x, const AppEntry *y) {
        const int a = launches(x->id), b = launches(y->id);
        return a != b ? a < b : cat.installed[x->id] > cat.installed[y->id];
    });
    const int room = kSlots - int(pinned.size());
    for (const AppEntry *a : news) {
        if (int(fresh.size()) >= std::min(kNewMax, room)) break;
        taken.insert(a->id);
        fresh.push_back({a->id, Slot::New});
    }
    // The most launched of the rest.
    std::vector<std::pair<int, const AppEntry *>> counted;
    for (const AppEntry &a : cat.apps)
        if (const int n = launches(a.id); n > 0 && !taken.count(a.id)) counted.push_back({n, &a});
    std::stable_sort(counted.begin(), counted.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
    for (const auto &[n, a] : counted) {
        if (int(autos.size()) >= room - int(fresh.size())) break;
        autos.push_back({a->id, Slot::Auto});
    }
    size_t i = 0;
    for (const auto *group : {&pinned, &autos, &fresh})
        for (const auto &[id, kind] : *group)
            if (i < size_t(kSlots)) cat.shown[i] = id, cat.shownKind[i++] = kind;
}

// The scan's catalog with the session's apps added (a .desktop of the same id wins), by name,
// its installs recorded and its slots arranged.
std::shared_ptr<const AppCatalog> withSessionApps(const std::shared_ptr<const AppCatalog> &base, const std::set<std::string> &running) {
    if (!base) return base;
    const auto extra = iface::sessionApps();
    auto cat = std::make_shared<AppCatalog>(*base);
    for (const iface::SessionApp &s : extra) {
        AppEntry e;
        e.id = s.id + ".desktop";
        if (cat->byId.count(e.id)) continue;
        e.name = s.name;
        e.comment = s.comment;
        e.iconName = s.icon;
        e.type = "plugin";
        e.exec = s.exec;
        cat->apps.push_back(std::move(e));
    }
    std::sort(cat->apps.begin(), cat->apps.end(), [](const AppEntry &a, const AppEntry &b) {
        const std::string x = lowered(a.name), y = lowered(b.name);
        return x != y ? x < y : a.id < b.id;
    });
    cat->byId.clear();
    for (size_t i = 0; i < cat->apps.size(); ++i) cat->byId[cat->apps[i].id] = int(i);
    cat->running = running;
    recordInstalls(*cat);
    arrangeShown(*cat);
    return cat;
}
}  // namespace

std::shared_ptr<const AppCatalog> Apps::get() const {
    std::lock_guard lock(mu_);
    const uint64_t sv = iface::sessionAppsVersion();
    const bool aged = catalog_ && catalog_->rearrangeAt && int64_t(std::time(nullptr)) >= catalog_->rearrangeAt;
    if ((sv != sessionVersion_ || aged) && base_) {
        sessionVersion_ = sv;
        catalog_ = withSessionApps(base_, running_ids_);
        if (aged) ++version_;
    }
    return catalog_;
}

void Apps::setRunning(const std::set<std::string> &appIds) {
    std::set<std::string> lowerIds;
    for (const std::string &id : appIds) lowerIds.insert(lowered(id));
    std::lock_guard lock(mu_);
    if (lowerIds == running_ids_) return;
    running_ids_ = std::move(lowerIds);
    if (!base_) return;
    const auto before = catalog_;
    catalog_ = withSessionApps(base_, running_ids_);
    if (!before || before->shown != catalog_->shown) ++version_;
}

uint64_t Apps::version() const { return version_.load() + iface::sessionAppsVersion(); }

std::vector<std::string> Apps::folders() const {
    std::vector<std::string> out;
    for (const std::string &d : searchDirs()) {
        const std::string share = d.substr(0, d.rfind('/'));
        out.insert(out.end(), {d, share + "/icons/hicolor/scalable/apps", share + "/pixmaps"});
    }
    return out;
}

int64_t Apps::stamp() const {
    int64_t s = mtimeOf(settingsPath());
    for (const std::string &d : searchDirs()) {
        s = s * 31 + mtimeOf(d);
        // The icons installed beside the entries (an install that changes only an app's icon).
        const std::string share = d.substr(0, d.rfind('/'));
        s = s * 31 + mtimeOf(share + "/icons/hicolor/scalable/apps");
        s = s * 31 + mtimeOf(share + "/pixmaps");
    }
    return s;
}

void Apps::poll() {
    if (running_.load()) return;
    const int64_t s = stamp();
    if (s == stamp_) return;
    stamp_ = s;
    if (worker_.joinable()) worker_.join();
    running_ = true;
    worker_ = std::thread([this] {
        scan();
        running_ = false;
    });
}

void Apps::scan() {
    auto cat = std::make_shared<AppCatalog>();
    std::set<std::string> seen;
    for (const std::string &dir : searchDirs()) {
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file(ec) || it->path().extension() != ".desktop") continue;
            const std::string id = it->path().filename().string();
            if (!seen.insert(id).second) continue;  // a higher folder had it (hidden or not)
            AppEntry e;
            if (parseDesktop(it->path().string(), e)) cat->apps.push_back(std::move(e));
        }
    }
    std::sort(cat->apps.begin(), cat->apps.end(), [](const AppEntry &a, const AppEntry &b) {
        const std::string x = lowered(a.name), y = lowered(b.name);
        return x != y ? x < y : a.id < b.id;
    });
    for (size_t i = 0; i < cat->apps.size(); ++i) cat->byId[cat->apps[i].id] = int(i);
    // The shell's settings.
    std::ifstream in(settingsPath());
    std::string line, group;
    while (std::getline(in, line)) {
        if (!line.empty() && line[0] == '[') {
            group = line.substr(1, line.find(']') - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), val = line.substr(eq + 1);
        if (group == "AppLaunchCounts") cat->counts[key] = std::atoi(val.c_str());
        else if (group == "Dock" && key == "pinnedApps") cat->dock = idList(val, false);
        else if (group == "Dock" && key == "pinPlacements") cat->placements = parsePlacements(val);
        else if (group == "DesktopDisplay" && key == "showWidgets") cat->showWidgets = val != "false";
        else if (group == "Launcher" && key == "quickPins") cat->quick = idList(val, true);
    }
    cat->quick.resize(9);
    auto publish = [&](std::shared_ptr<const AppCatalog> c) {
        std::lock_guard lock(mu_);
        base_ = std::move(c);
        sessionVersion_ = iface::sessionAppsVersion();
        catalog_ = withSessionApps(base_, running_ids_);
        ++version_;
    };
    bool first = false;
    {
        std::lock_guard lock(mu_);
        first = !base_;
    }
    if (first) publish(std::make_shared<const AppCatalog>(*cat));  // the bar's pins needn't wait for the icons
    // An entry's Icon= or an icon file may have changed: the icon caches look again. Here, not in a launcher's
    // first frame: a lookup is a few ms of files, times every app.
    iface::iconsChanged();
    for (AppEntry &a : cat->apps) a.hasIcon = !iface::iconPathFor(a.key()).empty();
    publish(cat);
}

}  // namespace stillwater::svc
