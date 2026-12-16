#include "services/notify_store.hpp"
#include "util/time_format.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::svc {

namespace {

std::string esc(const std::string &s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else o += char(c);
        }
    }
    return o;
}

void putUtf8(std::string &o, unsigned cp) {
    if (cp < 0x80) o += char(cp);
    else if (cp < 0x800) o += char(0xc0 | cp >> 6), o += char(0x80 | (cp & 0x3f));
    else if (cp < 0x10000) o += char(0xe0 | cp >> 12), o += char(0x80 | ((cp >> 6) & 0x3f)), o += char(0x80 | (cp & 0x3f));
    else o += char(0xf0 | cp >> 18), o += char(0x80 | ((cp >> 12) & 0x3f)), o += char(0x80 | ((cp >> 6) & 0x3f)), o += char(0x80 | (cp & 0x3f));
}

// A reader for what save() writes (and the Qt daemon wrote): an array of
// flat objects whose values are strings, numbers, bools, or arrays of such
// objects; anything else (the raw hints' nested values) is skipped.
struct Json {
    const std::string &s;
    size_t i = 0;
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r' || s[i] == ',')) ++i;
    }
    bool eat(char c) {
        ws();
        if (i < s.size() && s[i] == c) return ++i, true;
        return false;
    }
    std::string str() {
        std::string o;
        if (i >= s.size() || s[i] != '"') return o;
        for (++i; i < s.size() && s[i] != '"'; ++i) {
            if (s[i] != '\\' || i + 1 >= s.size()) {
                o += s[i];
                continue;
            }
            const char c = s[++i];
            if (c == 'n') o += '\n';
            else if (c == 't') o += '\t';
            else if (c == 'r') o += '\r';
            else if (c == 'u' && i + 4 < s.size()) {
                unsigned cp = unsigned(std::strtoul(s.substr(i + 1, 4).c_str(), nullptr, 16));
                i += 4;
                if (cp >= 0xd800 && cp < 0xdc00 && i + 6 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u') {
                    const unsigned lo = unsigned(std::strtoul(s.substr(i + 3, 4).c_str(), nullptr, 16));
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                    i += 6;
                }
                putUtf8(o, cp);
            } else o += c;
        }
        if (i < s.size()) ++i;
        return o;
    }
    void skip() {
        ws();
        if (i >= s.size()) return;
        if (s[i] == '"') { str(); return; }
        if (s[i] == '{' || s[i] == '[') {
            const char open = s[i], close = open == '{' ? '}' : ']';
            int depth = 0;
            for (; i < s.size(); ++i) {
                if (s[i] == '"') { str(); --i; continue; }
                if (s[i] == open) ++depth;
                else if (s[i] == close && --depth == 0) { ++i; return; }
            }
            return;
        }
        while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') ++i;
    }
};

bool parseItems(const std::string &text, std::vector<NoteItem> &out) {
    Json j{text};
    if (!j.eat('[')) return false;
    while (!j.eat(']') && j.i < text.size()) {
        if (!j.eat('{')) return false;
        NoteItem it;
        while (!j.eat('}') && j.i < text.size()) {
            j.ws();
            const std::string key = j.str();
            if (!j.eat(':')) return false;
            j.ws();
            auto num = [&] {
                size_t e = j.i;
                while (e < text.size() && (std::isdigit((unsigned char)text[e]) || text[e] == '-' || text[e] == '.' || text[e] == 'e' || text[e] == '+')) ++e;
                const double v = std::atof(text.substr(j.i, e - j.i).c_str());
                j.i = e;
                return v;
            };
            auto boolean = [&] {
                const bool v = text.compare(j.i, 4, "true") == 0;
                j.i += v ? 4 : 5;
                return v;
            };
            const char c = j.i < text.size() ? text[j.i] : 0;
            if (key == "id") it.note.id = uint32_t(num());
            else if (key == "appName") it.note.appName = j.str();
            else if (key == "summary") it.note.summary = j.str();
            else if (key == "body") it.note.body = j.str();
            else if (key == "appIcon") it.note.appIcon = j.str();
            else if (key == "imageUrl") {
                std::string u = j.str();
                if (u.rfind("file://", 0) == 0) it.imageFile = u.substr(7);  // image://appicon/... is not a file
            } else if (key == "imageFile") it.imageFile = j.str();
            else if (key == "urgency") it.note.urgency = int(num());
            else if (key == "category") it.note.category = j.str();
            else if (key == "desktopEntry") it.note.desktopEntry = j.str();
            else if (key == "timestamp") it.timestamp = int64_t(num());
            else if (key == "unread") it.unread = c == 't' ? boolean() : (boolean(), false);
            else if (key == "expireTimeout") it.note.expire = int(num());
            else if (key == "actions" && c == '[') {
                j.eat('[');
                while (!j.eat(']') && j.i < text.size()) {
                    if (!j.eat('{')) return false;
                    NoteAction a;
                    while (!j.eat('}') && j.i < text.size()) {
                        j.ws();
                        const std::string k = j.str();
                        if (!j.eat(':')) return false;
                        j.ws();
                        if (k == "key") a.key = j.str();
                        else if (k == "text") a.text = j.str();
                        else j.skip();
                    }
                    it.note.actions.push_back(std::move(a));
                }
            } else j.skip();
        }
        if (it.note.id) out.push_back(std::move(it));
    }
    return true;
}

bool parseApps(const std::string &text, std::vector<NotifyAppRecord> &out) {
    Json j{text};
    if (!j.eat('[')) return false;
    while (!j.eat(']') && j.i < text.size()) {
        if (!j.eat('{')) return false;
        NotifyAppRecord r;
        while (!j.eat('}') && j.i < text.size()) {
            j.ws();
            const std::string key = j.str();
            if (!j.eat(':')) return false;
            j.ws();
            auto num = [&] {
                size_t e = j.i;
                while (e < text.size() && (std::isdigit((unsigned char)text[e]) || text[e] == '-' || text[e] == '.')) ++e;
                const int64_t v = std::atoll(text.substr(j.i, e - j.i).c_str());
                j.i = e;
                return v;
            };
            auto boolean = [&] {
                const bool v = text.compare(j.i, 4, "true") == 0;
                j.i += v ? 4 : 5;
                return v;
            };
            if (key == "id") r.id = j.str();
            else if (key == "name") r.name = j.str();
            else if (key == "icon") r.icon = j.str();
            else if (key == "suppressPopup") r.suppressPopup = boolean();
            else if (key == "lastSeen") r.lastSeen = num();
            else j.skip();
        }
        if (!r.id.empty()) out.push_back(std::move(r));
    }
    return true;
}

std::string trim(const std::string &s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

bool boolOf(const std::string &v, bool def) {
    if (v == "true" || v == "1") return true;
    if (v == "false" || v == "0") return false;
    return def;
}

// The [Notifications] section's key=value pairs.
std::map<std::string, std::string> readSection(const std::string &path, const std::string &section = "Notifications") {
    std::map<std::string, std::string> m;
    std::ifstream in(path);
    std::string line;
    bool inside = false;
    while (std::getline(in, line)) {
        line = trim(line);
        if (!line.empty() && line[0] == '[') {
            inside = line == "[" + section + "]";
            continue;
        }
        const size_t eq = line.find('=');
        if (inside && eq != std::string::npos) m[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
    }
    return m;
}

}  // namespace

NotifyStore::FileStamp NotifyStore::stampOf(const std::string &path) {
    if (path.empty()) return {};
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return {};
    return {int64_t(st.st_mtim.tv_sec) * 1000000000LL + int64_t(st.st_mtim.tv_nsec), uint64_t(st.st_ino), int64_t(st.st_size)};
}

NotifyStore::NotifyStore(std::string dataDir, std::string iniPath)
    : json_(dataDir.empty() ? std::string() : dataDir + "/notifications.json"),
      appsJson_(dataDir.empty() ? std::string() : dataDir + "/notification_apps.json"),
      ini_(std::move(iniPath)) {
    if (!dataDir.empty()) ::mkdir(dataDir.c_str(), 0755);
}

std::string NotifyStore::defaultDataDir() {
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        return std::string(xdg) + "/MyShell/TelemetryService";
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.local/share/MyShell/TelemetryService";
    }
    return {};
}

std::string NotifyStore::defaultIniPath() {
    if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::string(xdg) + "/MyShell/TelemetryService.conf";
    }
    if (const char *home = std::getenv("HOME"); home && *home) {
        return std::string(home) + "/.config/MyShell/TelemetryService.conf";
    }
    return {};
}

std::string NotifyStore::appIdFor(const Note &n) {
    if (!n.desktopEntry.empty()) return n.desktopEntry;
    if (!n.appName.empty()) return n.appName;
    return "Unknown";
}

void NotifyStore::load() {
    {
        std::ifstream in(json_);
        std::stringstream ss;
        ss << in.rdbuf();
        std::vector<NoteItem> v;
        if (in && parseItems(ss.str(), v)) items_ = std::move(v);
    }
    for (const NoteItem &it : items_) lastId_ = std::max(lastId_, it.note.id);
    loadApps();
    bool seeded = false;
    for (const NoteItem &it : items_) {
        const std::string id = appIdFor(it.note);
        const bool known = std::any_of(apps_.begin(), apps_.end(), [&](const NotifyAppRecord &r) { return r.id == id; });
        if (!known) {
            NotifyAppRecord r;
            r.id = id;
            r.name = !it.note.appName.empty() ? it.note.appName : id;
            r.icon = !it.note.appIcon.empty() ? it.note.appIcon : it.note.desktopEntry;
            r.lastSeen = it.timestamp > 100000000000LL ? it.timestamp / 1000 : it.timestamp;
            apps_.push_back(std::move(r));
            seeded = true;
        }
    }
    if (seeded) {
        sortApps();
        saveApps();
    }
    reloadSettings();
    iniStamp_ = stampOf(ini_);
}

bool NotifyStore::reloadSettings() {
    iniStamp_ = stampOf(ini_);
    const auto m = readSection(ini_);
    NotifySettings n;
    auto get = [&](const char *k) { auto f = m.find(k); return f == m.end() ? std::string() : f->second; };
    n.dnd = boolOf(get("doNotDisturb"), false);
    n.banners = boolOf(get("banners"), true);
    n.keepUrgent = boolOf(get("keepUrgent"), true);
    n.bannerTimeout = std::clamp(get("bannerTimeout").empty() ? 5 : std::atoi(get("bannerTimeout").c_str()), 2, 30);
    n.maxBanners = std::clamp(get("maxBanners").empty() ? 4 : std::atoi(get("maxBanners").c_str()), 1, 6);
    const auto snd = readSection(ini_, "Sounds");
    auto sget = [&](const char *k) { auto f = snd.find(k); return f == snd.end() ? std::string() : f->second; };
    n.sounds = boolOf(sget("enabled"), true) && boolOf(sget("notifications"), true);
    if (!sget("notificationSound").empty()) n.soundName = sget("notificationSound");
    const bool changed = !(n == s_);
    s_ = n;
    return changed;
}

void NotifyStore::save() const {
    if (json_.empty()) return;
    std::string o = "[\n";
    for (size_t k = 0; k < items_.size(); ++k) {
        const NoteItem &it = items_[k];
        const Note &n = it.note;
        o += "  {\"id\": " + std::to_string(n.id) + ", \"appName\": \"" + esc(n.appName) + "\", \"summary\": \"" + esc(n.summary) +
             "\", \"body\": \"" + esc(n.body) + "\", \"appIcon\": \"" + esc(n.appIcon) + "\", \"imageFile\": \"" + esc(it.imageFile) +
             "\", \"urgency\": " + std::to_string(n.urgency) + ", \"category\": \"" + esc(n.category) + "\", \"desktopEntry\": \"" +
             esc(n.desktopEntry) + "\", \"timestamp\": " + std::to_string(it.timestamp) + ", \"unread\": " + (it.unread ? "true" : "false") +
             ", \"expireTimeout\": " + std::to_string(n.expire) + ", \"actions\": [";
        for (size_t a = 0; a < n.actions.size(); ++a)
            o += std::string(a ? ", " : "") + "{\"key\": \"" + esc(n.actions[a].key) + "\", \"text\": \"" + esc(n.actions[a].text) + "\"}";
        o += std::string("]}") + (k + 1 < items_.size() ? "," : "") + "\n";
    }
    o += "]\n";
    const std::string tmp = json_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << o;
    }
    std::rename(tmp.c_str(), json_.c_str());
}

// One key of [Notifications], the rest of the file as it was.
void NotifyStore::saveKey(const char *key, const std::string &value) const {
    if (ini_.empty()) return;
    std::vector<std::string> lines;
    {
        std::ifstream in(ini_);
        std::string l;
        while (std::getline(in, l)) lines.push_back(l);
    }
    const std::string want = std::string(key) + "=" + value;
    bool inside = false, done = false;
    size_t sectionEnd = std::string::npos;
    for (size_t i = 0; i < lines.size() && !done; ++i) {
        const std::string t = trim(lines[i]);
        if (!t.empty() && t[0] == '[') {
            if (inside) sectionEnd = i;
            inside = t == "[Notifications]";
            if (inside) sectionEnd = lines.size();
            continue;
        }
        const size_t eq = t.find('=');
        if (inside && eq != std::string::npos && trim(t.substr(0, eq)) == key) lines[i] = want, done = true;
    }
    if (!done) {
        if (sectionEnd == std::string::npos) {
            if (!lines.empty() && !lines.back().empty()) lines.push_back("");
            lines.push_back("[Notifications]");
            lines.push_back(want);
        } else {
            lines.insert(lines.begin() + std::min(sectionEnd, lines.size()), want);
        }
    }
    const std::string tmp = ini_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        for (const std::string &l : lines) out << l << "\n";
    }
    std::rename(tmp.c_str(), ini_.c_str());
}

void NotifyStore::setDnd(bool on) { if (on != s_.dnd) s_.dnd = on, saveKey("doNotDisturb", on ? "true" : "false"); }
void NotifyStore::setBanners(bool on) { if (on != s_.banners) s_.banners = on, saveKey("banners", on ? "true" : "false"); }
void NotifyStore::setKeepUrgent(bool on) { if (on != s_.keepUrgent) s_.keepUrgent = on, saveKey("keepUrgent", on ? "true" : "false"); }
void NotifyStore::setBannerTimeout(int v) {
    v = std::clamp(v, 2, 30);
    if (v != s_.bannerTimeout) s_.bannerTimeout = v, saveKey("bannerTimeout", std::to_string(v));
}
void NotifyStore::setMaxBanners(int v) {
    v = std::clamp(v, 1, 6);
    if (v != s_.maxBanners) s_.maxBanners = v, saveKey("maxBanners", std::to_string(v));
}

void NotifyStore::sortApps() {
    std::sort(apps_.begin(), apps_.end(), [](const NotifyAppRecord &a, const NotifyAppRecord &b) {
        if (a.lastSeen != b.lastSeen) return a.lastSeen > b.lastSeen;
        return a.name < b.name;
    });
}

void NotifyStore::loadApps() {
    apps_.clear();
    appsStamp_ = stampOf(appsJson_);
    if (appsJson_.empty()) return;
    std::ifstream in(appsJson_);
    if (!in) return;
    std::stringstream ss;
    ss << in.rdbuf();
    std::vector<NotifyAppRecord> v;
    if (parseApps(ss.str(), v)) apps_ = std::move(v);
    sortApps();
}

void NotifyStore::saveApps() {
    if (appsJson_.empty()) return;
    std::string o = "[\n";
    for (size_t k = 0; k < apps_.size(); ++k) {
        const NotifyAppRecord &r = apps_[k];
        o += "  {\"id\": \"" + esc(r.id) + "\", \"name\": \"" + esc(r.name) + "\", \"icon\": \"" + esc(r.icon) +
             "\", \"suppressPopup\": " + (r.suppressPopup ? "true" : "false") + ", \"lastSeen\": " + std::to_string(r.lastSeen) + "}" +
             (k + 1 < apps_.size() ? "," : "") + "\n";
    }
    o += "]\n";
    const std::string tmp = appsJson_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << o;
    }
    std::rename(tmp.c_str(), appsJson_.c_str());
    appsStamp_ = stampOf(appsJson_);
}

bool NotifyStore::reloadAppsIfChanged() {
    const FileStamp s = stampOf(appsJson_);
    if (s == appsStamp_) return false;
    loadApps();
    return true;
}

bool NotifyStore::reloadIfChanged() {
    bool changed = reloadAppsIfChanged();
    const FileStamp is = stampOf(ini_);
    if (is != iniStamp_) changed |= reloadSettings();
    return changed;
}

bool NotifyStore::recordApp(const Note &n, int64_t nowMs) {
    const std::string id = appIdFor(n);
    const std::string name = !n.appName.empty() ? n.appName : id;
    const std::string icon = !n.appIcon.empty() ? n.appIcon : n.desktopEntry;
    const int64_t seenSec = nowMs > 100000000000LL ? nowMs / 1000 : (nowMs > 0 ? nowMs : int64_t(std::time(nullptr)));
    for (NotifyAppRecord &r : apps_) {
        if (r.id == id) {
            const bool metaChanged = (r.name != name || (!icon.empty() && r.icon != icon));
            r.name = name;
            if (!icon.empty()) r.icon = icon;
            if (metaChanged || seenSec - r.lastSeen >= 60) {
                r.lastSeen = seenSec;
                sortApps();
                saveApps();
                return true;
            }
            return false;
        }
    }
    apps_.push_back({id, name, icon, false, seenSec});
    sortApps();
    saveApps();
    return true;
}

bool NotifyStore::isPopupSuppressed(const std::string &id) const {
    for (const NotifyAppRecord &r : apps_)
        if (r.id == id) return r.suppressPopup;
    return false;
}

bool NotifyStore::setPopupSuppressed(const std::string &id, bool suppress) {
    for (NotifyAppRecord &r : apps_) {
        if (r.id == id) {
            if (r.suppressPopup == suppress) return false;
            r.suppressPopup = suppress;
            saveApps();
            return true;
        }
    }
    return false;
}

bool NotifyStore::forgetApp(const std::string &id) {
    const auto it = std::find_if(apps_.begin(), apps_.end(), [&](const NotifyAppRecord &r) { return r.id == id; });
    if (it == apps_.end()) return false;
    apps_.erase(it);
    saveApps();
    return true;
}

Arrival NotifyStore::add(const Note &n, const std::string &imageFile, int64_t nowMs) {
    reloadAppsIfChanged();
    recordApp(n, nowMs);
    const bool appMuted = isPopupSuppressed(appIdFor(n));

    NoteItem it;
    it.note = n;
    it.note.image = {};
    it.imageFile = imageFile;
    it.timestamp = nowMs;
    lastId_ = std::max(lastId_, n.id);
    Arrival a;
    a.id = n.id;
    const auto at = std::find_if(items_.begin(), items_.end(), [&](const NoteItem &x) { return x.note.id == n.id; });
    a.replaced = at != items_.end();
    if (a.replaced) *at = std::move(it);
    else if (!n.transient || appMuted) items_.insert(items_.begin(), std::move(it));
    const bool quiet = s_.dnd && n.urgency < 2;
    a.banner = !quiet && s_.banners && !appMuted;
    a.sound = !quiet && !a.replaced && !n.suppressSound;
    save();
    return a;
}

bool NotifyStore::markRead(uint32_t id) {
    for (NoteItem &it : items_)
        if (it.note.id == id && it.unread) return it.unread = false, save(), true;
    return false;
}

bool NotifyStore::markAllRead() {
    bool any = false;
    for (NoteItem &it : items_) any |= it.unread, it.unread = false;
    if (any) save();
    return any;
}

bool NotifyStore::remove(uint32_t id) {
    const auto at = std::find_if(items_.begin(), items_.end(), [&](const NoteItem &x) { return x.note.id == id; });
    if (at == items_.end()) return false;
    if (!at->imageFile.empty() && at->imageFile.find("/notifications/img_") != std::string::npos) ::unlink(at->imageFile.c_str());
    items_.erase(at);
    save();
    return true;
}

void NotifyStore::clearAll() {
    for (const NoteItem &it : items_)
        if (!it.imageFile.empty() && it.imageFile.find("/notifications/img_") != std::string::npos) ::unlink(it.imageFile.c_str());
    items_.clear();
    save();
}

const NoteItem *NotifyStore::find(uint32_t id) const {
    for (const NoteItem &it : items_)
        if (it.note.id == id) return &it;
    return nullptr;
}

int NotifyStore::unreadCount() const {
    int n = 0;
    for (const NoteItem &it : items_) n += it.unread;
    return n;
}

std::string NotifyStore::timeOf(int64_t ms) {
    return stillwater::timefmt::formatTime(ms);
}

std::string NotifyStore::plainBody(const std::string &body) {
    std::string o;
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '<') {
            const size_t e = body.find('>', i);
            if (e == std::string::npos) { o += body[i]; continue; }
            std::string tag = body.substr(i + 1, e - i - 1);
            std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c) { return std::tolower(c); });
            if (tag.rfind("br", 0) == 0 || tag == "/p" || tag == "/div") o += '\n';
            i = e;
        } else if (body[i] == '&') {
            static const std::pair<const char *, const char *> ents[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#39;", "'"}, {"&nbsp;", " "}};
            bool hit = false;
            for (auto &[k, v] : ents)
                if (body.compare(i, std::strlen(k), k) == 0) { o += v; i += std::strlen(k) - 1; hit = true; break; }
            if (!hit) o += body[i];
        } else o += body[i];
    }
    while (!o.empty() && (o.back() == '\n' || o.back() == ' ')) o.pop_back();
    return o;
}

}  // namespace stillwater::svc

namespace stillwater::svc {
namespace {
std::string quoted(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}
}  // namespace

std::string NotifyStore::soundCommand(const Note &n) const {
    if (!s_.sounds || n.suppressSound) return "";
    if (!n.soundFile.empty()) {
        std::string f = n.soundFile.rfind("file://", 0) == 0 ? n.soundFile.substr(7) : n.soundFile;
        return f.empty() || f[0] != '/' ? "" : "exec paplay " + quoted(f);
    }
    std::string event = n.soundName;
    if (event.empty()) {
        if (n.urgency == 0) return "";
        event = n.urgency >= 2 ? "dialog-warning" : s_.soundName;
    }
    return "exec canberra-gtk-play -i " + quoted(event);
}
}  // namespace stillwater::svc
