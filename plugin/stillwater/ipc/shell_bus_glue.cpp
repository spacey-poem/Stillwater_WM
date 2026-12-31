// The compositor side of the session-bus services (services/shell_bus.hpp): what the shell's
// ShellService, CommandPaletteManager's D-Bus half, the AppMenu registrar and PrivacyMonitor did
// with a call, done here.
//   org.myshell.Shell1      OpenSettings: the Settings app (ui/shell_actions.cpp);
//                           RequestSession: the session end (ui/session_glue.cpp);
//                           FocusWindowForPid / AppForPid: the windows of that process (and the
//                           app catalog); GpuReport: the core's frame stats.
//   CommandPalette          a provider registered over D-Bus is fed to the palette as the shell's
//                           mirror lines are (SHELL_PALETTE provider ..., ipc/palette.cpp), with
//                           id "dbus.N"; picking one of its items is its ItemActivated, the
//                           palette opening its PaletteOpened.
//   PrivacyMonitor1         the raw uses from PipeWire and /dev/video*, plus the screen captures
//                           the compositor sees itself (protocols/capture_monitor.cpp), resolved
//                           to apps and merged per app per kind; started / stopped / screenshot
//                           go to $XDG_STATE_HOME/myshell/privacy-log.jsonl (30 days kept), as
//                           the shell logged them. The bar shows it (ui/topbar_glue.cpp, the
//                           `privacy` status icon).
#include "interface.hpp"
#include "util/account.hpp"

#ifdef MYSHELL_HAVE_SDBUS

#include "services/apps.hpp"
#include "services/shell_bus.hpp"
#include "util/json.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace stillwater::iface {

namespace {

std::string enc(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string o;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
        else o += '%', o += hex[c >> 4], o += hex[c & 15];
    }
    return o;
}

std::string entry(const svc::PaletteDbusItem &i) {
    return enc(i.id) + ',' + enc(i.text) + ',' + enc(i.description) + ',' + enc(i.icon) + ',' + enc(i.actionData) + ',' + (i.compact ? '1' : '0');
}

std::string nested(const std::map<std::string, std::vector<svc::PaletteDbusItem>> &table) {
    std::string out;
    for (const auto &[parent, items] : table) {
        if (items.empty()) continue;
        if (!out.empty()) out += ';';
        out += enc(parent) + '=';
        for (size_t i = 0; i < items.size(); ++i) out += (i ? "/" : "") + entry(items[i]);
    }
    return out.empty() ? "-" : out;
}

std::string baseName(const std::string &p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string stateHome() {
    return stillwater::account::stateHome();
}

constexpr int64_t kLogRetentionUs = 30LL * 24 * 3600 * 1000 * 1000;

}  // namespace

void Interface::shellBusStart() {
    if (shellBus_) return;
    auto b = std::make_unique<svc::ShellBus>();
    if (!b->start()) return;
    shellBusWatch_ = host.fdWatch(b->fd());
    if (!shellBusWatch_) return;  // b stops its thread
    b->setHistoryPath(stateHome() + "/myshell/privacy-log.jsonl");
    shellBus_ = std::move(b);
}

void Interface::shellBusStop() {
    if (shellBusWatch_) host.fdUnwatch(shellBusWatch_);
    shellBusWatch_ = 0;
    shellBus_.reset();  // joins its thread; the names go with its connection
}

bool Interface::shellBusFdReady(ms_handle watch) {
    if (!watch || watch != shellBusWatch_ || !shellBus_) return false;
    for (svc::ShellBusEvent &e : shellBus_->take()) shellBusEvent(e);
    return true;
}

// The windows of process `pid`, minimized ones too, the one whose title holds `hint` first when
// there are several (WindowManagerClient::windowForPid).
uint64_t Interface::windowForPid(int32_t pid, const std::string &hint) const {
    if (pid <= 0) return 0;
    uint64_t first = 0;
    std::string h = hint;
    for (char &c : h) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (auto &[id, w] : world.windows) {
        if (int32_t(w.pid) != pid || !w.mapped()) continue;
        if (!first) first = id;
        if (h.find_first_not_of(" \t") == std::string::npos) break;
        std::string t = w.title;
        for (char &c : t) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (t.find(h) != std::string::npos) return id;
    }
    return first;
}

void Interface::shellBusEvent(svc::ShellBusEvent &e) {
    using E = svc::ShellBusEvent;
    switch (e.kind) {
    case E::OpenSettings:
        openSettingsApp(e.a, e.b);
        break;
    case E::RequestSession:
        if (!sessionRequest(e.a)) host.warn("shell bus: RequestSession " + e.a + ": no session end here");
        break;
    case E::FocusWindowForPid: {
        const uint64_t id = e.pid <= 0 ? 0 : windowForPid(e.pid, e.a);
        if (e.pid <= 0) shellBus_->reply(e.call, "unresolved");
        else if (!id) shellBus_->reply(e.call, "not_found");
        else {
            host.activate(id);  // a minimized one comes back too
            shellBus_->reply(e.call, "");
        }
        break;
    }
    case E::AppForPid: {
        const uint64_t id = windowForPid(e.pid, e.a);
        const auto w = id ? world.windows.find(id) : world.windows.end();
        if (w == world.windows.end() || w->second.appId.empty()) {
            shellBus_->replyApp(e.call, "", "", "");
            break;
        }
        // As the dock names and draws a window: its .desktop entry when the app_id matches one.
        const std::string appId = w->second.appId;
        std::string name, icon = "image://appicon/" + appId;
        if (apps_)
            if (auto cat = apps_->get())
                if (const svc::AppEntry *a = cat->findLoose(appId)) {
                    name = a->name;
                    if (!a->iconName.empty() && a->iconName[0] == '/') icon = "file://" + a->iconName;
                }
        shellBus_->replyApp(e.call, appId, name, icon);
        break;
    }
    case E::GpuReport:
        shellBus_->reply(e.call, "The shell's per-item GPU report needs telemetry-service. The compositor: myshell-core msg stats\n");
        break;
    case E::PaletteRegister: {
        DbusProvider &p = dbusProviders_[e.a];
        p.name = e.b;
        dbusPaletteFeed(e.a);
        break;
    }
    case E::PaletteItems: {
        auto it = dbusProviders_.find(e.a);
        if (it == dbusProviders_.end()) break;
        // PushItems drops the provider's menus and children (CommandPaletteManager).
        it->second.items = std::move(e.items);
        it->second.context.clear();
        it->second.children.clear();
        dbusPaletteFeed(e.a);
        break;
    }
    case E::PaletteClear:
        if (auto it = dbusProviders_.find(e.a); it != dbusProviders_.end()) {
            it->second.items.clear();
            it->second.context.clear();
            it->second.children.clear();
            dbusPaletteFeed(e.a);
        }
        break;
    case E::PaletteContext:
        if (auto it = dbusProviders_.find(e.a); it != dbusProviders_.end()) {
            it->second.context[e.b] = std::move(e.items);
            dbusPaletteFeed(e.a);
        }
        break;
    case E::PaletteChildren:
        if (auto it = dbusProviders_.find(e.a); it != dbusProviders_.end()) {
            it->second.children[e.b] = std::move(e.items);
            dbusPaletteFeed(e.a);
        }
        break;
    case E::PaletteDrop:
        if (dbusProviders_.erase(e.a)) paletteCommand("drop " + enc(e.a));
        break;
    case E::PrivacyRaw:
        privacyRaw_ = std::move(e.raw);
        privacyRebuild();
        break;
    case E::Names:
        shellBusNames_ = e.names;
        host.info("shell bus: serving " + std::to_string(e.names.size()) + " of 4 names");
        if (!shellBusNames_.count("org.myshell.PrivacyMonitor")) {
            privacyRaw_.clear();
            privacyRebuild();
        }
        break;
    }
}

// One D-Bus provider's whole state, as the shell's mirror line says it.
void Interface::dbusPaletteFeed(const std::string &pid) {
    const auto it = dbusProviders_.find(pid);
    if (it == dbusProviders_.end()) return;
    const DbusProvider &p = it->second;
    std::string items;
    for (size_t i = 0; i < p.items.size(); ++i) items += (i ? ";" : "") + entry(p.items[i]);
    paletteCommand("provider " + enc(pid) + ' ' + enc(p.name) + ' ' + (items.empty() ? "-" : items) + ' ' + nested(p.context) + ' ' + nested(p.children));
}

// A shell's SHELL_PALETTE reset dropped every provider: ours come back.
void Interface::dbusPaletteRefeed() {
    for (auto &[pid, p] : dbusProviders_) dbusPaletteFeed(pid);
}

void Interface::dbusPaletteOpened() {
    if (shellBus_ && !dbusProviders_.empty()) shellBus_->paletteOpened();
}

bool Interface::dbusPaletteActivate(const std::string &pid, const std::string &item, const std::string &action) {
    if (pid.rfind("dbus.", 0) != 0) return false;
    if (shellBus_) shellBus_->itemActivated(pid, item, action);
    return true;
}

// ---- the privacy monitor ----

// A use's app: its windows (or its nearest ancestor's: a browser's camera runs in a helper),
// the app catalog's entry for the best id (PrivacyMonitor::resolve, trimmed).
void Interface::privacyResolve(const svc::PrivacyUse &u, svc::PrivacyEntry &e, std::string &key) const {
    std::string sandboxApp;
    e.sandbox = svc::sandboxOf(u.pid, &sandboxApp);
    std::vector<const Window *> windows;
    int windowPid = 0;
    for (int p = u.pid, depth = 0; p > 1 && p != int(host.corePid()) && depth < 8 && windows.empty(); p = svc::parentPid(p), ++depth) {
        for (auto &[id, w] : world.windows)
            if (int(w.pid) == p && w.mapped()) windows.push_back(&w);
        if (!windows.empty()) windowPid = p;
    }
    std::vector<std::string> windowApps;
    for (const Window *w : windows)
        if (!w->appId.empty() && std::find(windowApps.begin(), windowApps.end(), w->appId) == windowApps.end()) windowApps.push_back(w->appId);
    std::vector<std::string> candidates = {sandboxApp, u.appIdHint};
    if (windowApps.size() == 1) candidates.push_back(windowApps[0]);
    candidates.push_back(u.appNameHint);
    candidates.push_back(u.iconHint);
    candidates.insert(candidates.end(), windowApps.begin(), windowApps.end());
    candidates.push_back(baseName(u.executable));
    const svc::AppEntry *app = nullptr;
    std::shared_ptr<const svc::AppCatalog> cat = apps_ ? apps_->get() : nullptr;
    if (cat)
        for (const std::string &c : candidates)
            if (!c.empty() && (app = cat->findLoose(c))) break;
    if (app) {
        e.appId = app->id;
        if (e.appId.size() > 8 && e.appId.compare(e.appId.size() - 8, 8, ".desktop") == 0) e.appId.resize(e.appId.size() - 8);
        e.appName = app->name;
        e.icon = app->iconName;
        if (!e.icon.empty() && e.icon[0] == '/') e.icon = "file://" + e.icon;
    } else {
        e.appId = !sandboxApp.empty() ? sandboxApp : !u.appIdHint.empty() ? u.appIdHint : windowApps.empty() ? "" : windowApps[0];
        e.appName = windowPid > 0 ? windows[0]->title : "";
        if (e.appName.empty()) e.appName = !u.appNameHint.empty() ? u.appNameHint : baseName(u.executable);
        if (e.appName.empty()) e.appName = "Unknown app";
        e.icon = !u.iconHint.empty() ? u.iconHint : e.appId;
    }
    // No window in the process tree: the windows of the same app.
    if (windows.empty() && !e.appId.empty())
        for (auto &[id, w] : world.windows)
            if (w.mapped() && !w.appId.empty() && (w.appId == e.appId || (cat && cat->findLoose(w.appId) == app && app))) windows.push_back(&w);
    for (const Window *w : windows) e.windowIds.push_back(uint32_t(w->id));
    key = !e.appId.empty() ? "app:" + e.appId : windowPid > 0 ? "pid:" + std::to_string(windowPid) : !u.executable.empty() ? "exe:" + u.executable : "pid:" + std::to_string(u.pid);
}

void Interface::privacyLog(const char *event, const svc::PrivacyEntry &e, int64_t time) {
    const std::string path = stateHome() + "/myshell/privacy-log.jsonl";
    ::mkdir((stateHome() + "/myshell").c_str(), 0755);
    json::Value o;
    o.kind = json::Value::Object;
    auto s = [](const std::string &v) { json::Value x; x.kind = json::Value::String; x.s = v; return x; };
    auto n = [](double v) { json::Value x; x.kind = json::Value::Number; x.n = v; return x; };
    auto b = [](bool v) { json::Value x; x.kind = json::Value::Bool; x.b = v; return x; };
    json::Value ids;
    ids.kind = json::Value::Array;
    for (uint32_t id : e.windowIds) ids.a.push_back(n(id));
    o.o = {{"kind", s(e.kind)}, {"app_name", s(e.appName)}, {"app_id", s(e.appId)}, {"icon", s(e.icon)}, {"pid", n(e.pid)},
           {"executable", s(e.executable)}, {"sandbox", s(e.sandbox)}, {"source", s(e.source)}, {"device", s(e.device)},
           {"streams", n(e.streams)}, {"since", n(double(e.since))}, {"window_ids", ids}};
    if (e.kind == "microphone" && e.hasMuted) o.o.emplace_back("muted", b(e.muted));
    if (e.kind == "screen") o.o.emplace_back("target_window", n(e.targetWindow));
    o.o.emplace_back("event", s(event));
    o.o.emplace_back("time", n(double(time)));
    std::string line = json::dump(o);
    // One line a record (the dump puts an object's keys on lines of their own).
    line.erase(std::remove(line.begin(), line.end(), '\n'), line.end());
    if (FILE *f = std::fopen(path.c_str(), "a")) {
        std::fprintf(f, "%s\n", line.c_str());
        std::fclose(f);
    }
    host.info(std::string("privacy: ") + event + " " + e.kind + " " + e.appName + (e.device.empty() ? "" : " (" + e.device + ")"));
    // Pruned to 30 days now and then (each start).
    if (std::string(event) != "started") return;
    std::ifstream in(path);
    std::vector<std::string> keep;
    bool dropped = false;
    for (std::string l; std::getline(in, l);) {
        if (int64_t(json::parse(l).num("time")) >= time - kLogRetentionUs) keep.push_back(l);
        else dropped = true;
    }
    if (!dropped) return;
    const std::string tmp = path + ".tmp";
    if (FILE *f = std::fopen(tmp.c_str(), "w")) {
        for (const std::string &l : keep) std::fprintf(f, "%s\n", l.c_str());
        std::fclose(f);
        std::rename(tmp.c_str(), path.c_str());
    }
}

// The screen captures (the compositor's own) with the raw uses, merged one entry per app per
// kind; what started and stopped is logged and announced (PrivacyMonitor::rebuild).
void Interface::privacyRebuild() {
    if (!shellBus_ || !shellBusNames_.count("org.myshell.PrivacyMonitor")) {
        if (privacyEntries_.empty()) return;
        privacyEntries_.clear();
        skiaBarSync();
        return;
    }
    std::vector<svc::PrivacyUse> raw = privacyRaw_;
    for (auto &[key, c] : captures_) {
        if (!c.session) continue;
        svc::PrivacyUse u;
        u.kind = "screen";
        u.source = c.exe.find("xdg-desktop-portal") != std::string::npos ? "portal" : "wayland";
        u.pid = int32_t(c.pid);
        u.executable = c.exe;
        u.appIdHint = c.appId;
        u.device = "screen";
        u.since = svc::nowUs() - (int64_t(host.timeMs()) - c.firstMs) * 1000;
        if (u.source == "portal") {
            u.appNameHint = "Screen sharing";
            std::string what;  // what the person picked for it (glue/cast_pick_glue.cpp)
            for (const CastGrant &g : castGrants_)
                if (g.pid == c.pid) what += (what.empty() ? "" : ", ") + g.what;
            if (!what.empty()) u.device = what;
        }
        raw.push_back(std::move(u));
    }
    // Apps that control the pointer and keyboard (glue/remote_desktop_glue.cpp) show with the screen's.
    for (const auto &[key, r] : remotes_) {
        if (!r.allowed) continue;
        svc::PrivacyUse u;
        u.kind = "screen";
        u.source = "portal";
        u.appIdHint = r.appId;
        u.appNameHint = r.name;
        u.device = "controls the pointer and keyboard";
        u.since = r.since;
        raw.push_back(std::move(u));
    }
    if (webAgentLive()) {  // glue/web_agent_glue.cpp
        svc::PrivacyUse u;
        u.kind = "screen";
        u.source = "portal";
        u.appNameHint = "AI agent";
        u.device = (webAgentRests() ? "waits for a reply: " : "reads and uses its window: ") + webAgentTask();
        u.since = webAgentSince();
        raw.push_back(std::move(u));
    }
    std::map<std::string, svc::PrivacyEntry> entries;
    for (const svc::PrivacyUse &u : raw) {
        svc::PrivacyEntry e;
        std::string id;
        privacyResolve(u, e, id);
        e.kind = u.kind;
        e.pid = uint32_t(std::max(0, u.pid));
        e.executable = u.executable;
        e.source = u.source;
        e.device = u.device;
        e.since = u.since;
        e.hasMuted = u.hasMuted;
        e.muted = u.muted;
        e.canGray = false;
        const std::string key = u.kind + "|" + id;
        auto it = entries.find(key);
        if (it == entries.end()) {
            entries.emplace(key, std::move(e));
            continue;
        }
        svc::PrivacyEntry &m = it->second;
        ++m.streams;
        m.since = std::min(m.since, e.since);
        if (!e.device.empty() && m.device.find(e.device) == std::string::npos) m.device += (m.device.empty() ? "" : ", ") + e.device;
        if (m.hasMuted) m.muted = m.muted && e.muted;
    }
    const int64_t now = svc::nowUs();
    std::vector<svc::PrivacyEntry> started, stopped;
    std::set<std::string> kinds;
    for (auto &[key, e] : entries) {
        auto old = privacyEntries_.find(key);
        if (old == privacyEntries_.end()) started.push_back(e), kinds.insert(e.kind);
        else if (!(old->second == e)) kinds.insert(e.kind);
    }
    for (auto &[key, e] : privacyEntries_)
        if (!entries.count(key)) stopped.push_back(e), kinds.insert(e.kind);
    if (kinds.empty()) return;
    privacyEntries_ = entries;
    for (const auto &e : stopped) privacyLog("stopped", e, now);
    for (const auto &e : started) privacyLog("started", e, now);
    // Camera first, then microphone, then screen, each oldest first.
    std::vector<svc::PrivacyEntry> users;
    for (auto &[k, e] : entries) users.push_back(e);
    auto rank = [](const std::string &k) { return k == "camera" ? 0 : k == "microphone" ? 1 : 2; };
    std::sort(users.begin(), users.end(), [&](const auto &a, const auto &b) {
        return rank(a.kind) != rank(b.kind) ? rank(a.kind) < rank(b.kind) : a.since < b.since;
    });
    shellBus_->setPrivacy(std::move(users), std::move(started), std::move(stopped), std::move(kinds));
    skiaBarSync();  // the bar's privacy icon
#ifdef MYSHELL_HAVE_SKIA
    // The open list follows (rebuilt in place); with nothing left in use it shuts with the pill.
    if (privacyCard_) {
        if (privacyEntries_.empty()) privacyPick("close");
        else privacyCardOpen();
    }
#endif
}

// A lone frame from a client: a screenshot (protocols/capture_monitor.cpp).
void Interface::privacyScreenshot(const Capture &c) {
    if (!shellBus_ || !shellBusNames_.count("org.myshell.PrivacyMonitor")) return;
    svc::PrivacyUse u;
    u.kind = "screen";
    u.source = "wayland";
    u.pid = int32_t(c.pid);
    u.executable = c.exe;
    u.appIdHint = c.appId;
    u.device = "screen";
    svc::PrivacyEntry e;
    std::string key;
    privacyResolve(u, e, key);
    e.kind = "screen";
    e.pid = c.pid;
    e.executable = c.exe;
    e.source = "wayland";
    e.device = u.device;
    e.since = svc::nowUs();
    privacyLog("screenshot", e, e.since);
    shellBus_->screenshot(e);
}

// Which kinds are in use now (the bar's icon).
bool Interface::privacyInUse(const char *kind) const {
    for (auto &[k, e] : privacyEntries_)
        if (e.kind == kind) return true;
    return false;
}

std::string Interface::shellBusMsg(std::string_view) {
    if (!shellBus_) return "shell bus not running";
    std::string out = "names:";
    for (const std::string &n : shellBusNames_) out += " " + n;
    out += "\npalette providers: " + std::to_string(dbusProviders_.size());
    for (auto &[pid, p] : dbusProviders_) out += "\n  " + pid + " " + p.name + " (" + std::to_string(p.items.size()) + " items)";
    out += "\nprivacy: " + std::to_string(privacyEntries_.size()) + " users, " + std::to_string(privacyRaw_.size()) + " raw uses";
    for (auto &[k, e] : privacyEntries_) out += "\n  " + e.kind + " " + e.appName + " [" + e.source + "] " + e.device;
    return out;
}

}  // namespace stillwater::iface

#else  // no sd-bus

namespace stillwater::iface {
void Interface::shellBusStart() {}
void Interface::shellBusStop() {}
bool Interface::shellBusFdReady(ms_handle) { return false; }
void Interface::dbusPaletteRefeed() {}
void Interface::dbusPaletteOpened() {}
bool Interface::dbusPaletteActivate(const std::string &, const std::string &, const std::string &) { return false; }
void Interface::privacyScreenshot(const Capture &) {}
void Interface::privacyRebuild() {}
bool Interface::privacyInUse(const char *) const { return false; }
std::string Interface::shellBusMsg(std::string_view) { return "built without libsystemd (sd-bus)"; }
}  // namespace stillwater::iface

#endif
