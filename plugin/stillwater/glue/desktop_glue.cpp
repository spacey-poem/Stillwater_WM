// The desktop drawn here (ui/desktop.hpp) in place of the shell's QML desktop
// (DesktopWindow.qml and the rest): started with the plugin whenever it has Skia, whatever
// the bar is. It reads what the shell's settings say (TelemetryService.conf):
//
//   [Desktop]         wallpaperPath, darkWallpaperPath: the wallpaper, handed to the core
//                     (Host::wallpaperSet) as the theme is light or dark
//   [DesktopDisplay]  showIcons, showWidgets, widgetOpacity (Settings > Desktop)
//   [DesktopLayout]   layout: the QML desktop's positions, taken over on the first run
//
// The default wallpaper is the coastline generator's (stillwater-wallpaper-viewer): on the
// first start, with no wallpaper chosen and the generator never run, it is asked once for a
// random one at the monitor's resolution, which it sets in [Desktop] itself.
//
// and polls them (and the theme) every second. The files are services/desktop_files.hpp's,
// read on its own thread.
#include "interface.hpp"
#include "util/account.hpp"
#include "util/fsguard.hpp"
#include "widgets/desktop_widget_registry.hpp"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(MYSHELL_HAVE_SKIA)

#include "services/desktop_files.hpp"
#include "ui/bar_theme.hpp"
#include "ui/desktop.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/widgets_popout.hpp"
#include "ui/thumbnail.hpp"

#include <filesystem>
#include "util/config.hpp"

namespace stillwater::iface {

namespace {

std::string shellIni() { return stillwater::account::configHome() + "/MyShell/TelemetryService.conf"; }

int64_t stampOf(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

// QSettings' INI: "Section/key" -> value, a quoted value unquoted ("\"" and "\\" undone).
std::map<std::string, std::string> readIni(const std::string &path) {
    std::map<std::string, std::string> out;
    std::ifstream f(path);
    std::string section;
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            section = line.substr(1, line.find(']') - 1);
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string v = line.substr(eq + 1);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
            std::string u;
            for (size_t i = 1; i + 1 < v.size(); ++i) {
                if (v[i] == '\\' && i + 2 < v.size()) {
                    const char c = v[++i];
                    u += c == 'n' ? '\n' : c == 't' ? '\t' : c;
                } else {
                    u += v[i];
                }
            }
            v = u;
        }
        out[(section == "General" ? "" : section + "/") + line.substr(0, eq)] = v;
    }
    return out;
}

std::string shQuote(const std::string &s) {
    std::string o = "'";
    for (const char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

std::string dirOf(const std::string &p) {
    const size_t slash = p.rfind('/');
    return slash == std::string::npos || slash == 0 ? "/" : p.substr(0, slash);
}

std::string baseOf(const std::string &p) {
    const size_t slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

bool exists(const std::string &p) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0;
}

// "name (2).ext" for a name already taken in `dir` (DesktopFolderModel::dropUrls's rule).
std::string freeName(const std::string &dir, const std::string &name) {
    if (!exists(dir + "/" + name)) return dir + "/" + name;
    const size_t dot = name.find('.', 1);
    const std::string stem = dot == std::string::npos ? name : name.substr(0, dot), ext = dot == std::string::npos ? "" : name.substr(dot);
    for (int n = 2; n < 10000; ++n) {
        const std::string p = dir + "/" + stem + " (" + std::to_string(n) + ")" + ext;
        if (!exists(p)) return p;
    }
    return "";
}

// Per-session host interface for dynamically loaded desktop widget plugins.
struct DesktopWidgetHostImpl final : stillwater::desktop::DesktopWidgetHost {
    int wakeFd = -1;
    float opacity = 1.f;
    std::string storage;

    std::string storageDir() const override { return storage; }
    stillwater::svc::LocationFix location() const override { return {}; }
    float widgetOpacity() const override { return opacity; }
    void wake() override {
        if (wakeFd >= 0) {
            const uint64_t one = 1;
            const ssize_t n = ::write(wakeFd, &one, sizeof(one));
            (void)n;
        }
    }
};

}  // namespace

void Interface::desktopStart() {
    // The poll runs whether or not there is a desktop: the wallpaper, the greeter and the icon
    // questions ride on it.
    if (!desktopPoll_) desktopPoll_ = host.timerStart(1000, true);
    if (desktop_) return;
    // Built only from files this process has: the session account's own (not the greeter's,
    // which has none to show), or another account's once its agent has sent them. Built from an
    // empty mirror it would take it for a first run and save a fresh layout over theirs.
    const uint32_t owner = ownerUid();
    if (owner == primaryUid() ? greeterMode() : !agentReady(owner)) {
        desktopSync();  // the wallpaper still follows
        return;
    }
    if (!gpu_) gpu_ = new ui::Gpu(host);
    const auto ini = readIni(shellIni());
    auto it = ini.find("DesktopLayout/layout");
    desktop_ = new ui::Desktop(host, *gpu_, accountConfigPath("desktop_layout.json"), it == ini.end() ? std::string() : it->second);
    desktop_->setDnd(&dnd());
    desktop_->setHandler([this](const ui::DesktopAction &a) { desktopAct(a); });
    if (desktopWidgetWakeFd_ < 0) desktopWidgetWakeFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (desktopWidgetWakeFd_ >= 0 && !desktopWidgetWakeWatch_) desktopWidgetWakeWatch_ = host.fdWatch(desktopWidgetWakeFd_);
    auto *wh = new DesktopWidgetHostImpl();
    wh->wakeFd = desktopWidgetWakeFd_;
    wh->storage = stillwater::desktop::DesktopWidgetRegistry::ensureStorageDir("default");
    auto *reg = new stillwater::desktop::DesktopWidgetRegistry();
    reg->loadTrustedWidgets(*wh);
    desktopWidgetHost_ = wh;
    desktopWidgetReg_ = reg;
    desktopWidgetsSync();
    desktopFiles_ = new svc::DesktopFiles();
    if (desktopFiles_->fd() >= 0) desktopWatch_ = host.fdWatch(desktopFiles_->fd());
    desktopIniStamp_ = desktopThemeStamp_ = -1;
    desktopWallpaper_ = "\x01";  // none sent yet
    desktopSync();
    agentDesktopApply();  // another account's snapshot, when its agent has sent one
}

// The desktop's widgets: the trusted .so ones, then the plugins' (ext/), whose wake is the desktop's.
void Interface::desktopWidgetsSync() {
    if (!desktop_) return;
    auto *wh = static_cast<DesktopWidgetHostImpl *>(desktopWidgetHost_);
    std::vector<stillwater::desktop::DesktopWidgetPlugin *> plugins = desktopTrustedWidgets();
    for (auto *p : extDesktopWidgets()) {
        if (wh) p->init(*wh);
        plugins.push_back(p);
    }
    desktop_->setWidgetPlugins(std::move(plugins));
}

std::vector<stillwater::desktop::DesktopWidgetPlugin *> Interface::desktopTrustedWidgets() const {
    std::vector<stillwater::desktop::DesktopWidgetPlugin *> out;
    if (const auto *reg = static_cast<const stillwater::desktop::DesktopWidgetRegistry *>(desktopWidgetReg_))
        for (const auto &w : reg->widgets()) out.push_back(w.get());
    return out;
}

void Interface::desktopStop() {
    if (desktopWidgetWakeWatch_) host.fdUnwatch(desktopWidgetWakeWatch_);
    desktopWidgetWakeWatch_ = 0;
    if (desktopWidgetWakeFd_ >= 0) ::close(desktopWidgetWakeFd_);
    desktopWidgetWakeFd_ = -1;
    if (desktopWatch_) host.fdUnwatch(desktopWatch_);
    desktopWatch_ = 0;
    delete desktopFiles_;  // joins its thread (its code goes with this version)
    desktopFiles_ = nullptr;
    delete desktop_;
    desktop_ = nullptr;
    delete static_cast<stillwater::desktop::DesktopWidgetRegistry *>(desktopWidgetReg_);
    desktopWidgetReg_ = nullptr;
    delete static_cast<DesktopWidgetHostImpl *>(desktopWidgetHost_);
    desktopWidgetHost_ = nullptr;
}

void Interface::desktopSync() {
    // The wallpaper is decided even with no desktop up (another account parked while its files
    // are on their way): the screen must never keep the last account's.
    static ui::Theme theme;
    static std::map<std::string, std::string> ini;
    if (const int64_t s = ui::themeStamp(); s != desktopThemeStamp_) {
        desktopThemeStamp_ = s;
        ui::Theme t;
        if (ui::loadTheme(t)) theme = t;
        if (gpu_) gpu_->setUiFamily(theme.font);
    }
    if (const int64_t s = stampOf(shellIni()); s != desktopIniStamp_) {
        desktopIniStamp_ = s;
        ini = readIni(shellIni());
    }
    auto get = [&](const char *k, const std::string &fallback = {}) {
        auto it = ini.find(k);
        return it == ini.end() ? fallback : it->second;
    };
    // The wallpaper: the dark one in dark mode, when there is one (activeWallpaperPath()).
    std::string wall = get("Desktop/wallpaperPath");
    if (theme.dark && !get("Desktop/darkWallpaperPath").empty()) wall = get("Desktop/darkWallpaperPath");
    // The first start: no wallpaper chosen and the generator never run (no wallpaper.json, which
    // its every save writes): a random coastline at the monitor's resolution. Clearing the
    // wallpaper in Settings later keeps the built-in one; the generator stays one click away.
    if (wall.empty() && !wallpaperFirstRun_ && ownerUid() == primaryUid() && !greeterMode() && world.output.rect.w > 0) {
        wallpaperFirstRun_ = true;
        const std::string made = stillwater::account::configHome() + "/myshell/wallpaper.json";
        struct stat st{};
        if (::stat(made.c_str(), &st) != 0) {
            const double s = world.output.scale > 0 ? world.output.scale : 1.0;
            const long pw = std::lround(world.output.rect.w * s), ph = std::lround(world.output.rect.h * s);
            char scale[16];
            std::snprintf(scale, sizeof scale, "%.2f", s);
            spawnUser("stillwater-wallpaper-viewer --apply --random --size " + std::to_string(pw) + "x" + std::to_string(ph) +
                      " --scale " + scale);
            host.info("desktop: no wallpaper yet: generating the default one at " + std::to_string(pw) + "x" + std::to_string(ph));
        }
    }
    // Another account's lives in its home, which the compositor can't read: its agent sends a copy.
    if (wall != desktopWallpaper_) {
        const std::string use = agentWallpaper(ownerUid(), wall);
        if (!use.empty()) {
            host.wallpaperSet(use);
            shownWallpaper_ = use;
            desktopWallpaper_ = wall;
            host.info("desktop: uid " + std::to_string(ownerUid()) + " wallpaper " + use);
        } else if (desktopWallpaper_ != "\x02") {
            // Not here yet (its agent is still fetching it, or the account's settings haven't
            // arrived): the core's built-in one meanwhile, never the last account's.
            host.wallpaperSet("");
            shownWallpaper_.clear();
            desktopWallpaper_ = "\x02";
            host.info("desktop: uid " + std::to_string(ownerUid()) + " wallpaper: the built-in one until its own arrives");
        }
    }
    // Settings > Desktop: the app-menu pill's corner reveal. Off: the pill stays hidden, but its
    // menu bus keeps running, so the palette's "This App" still lists and runs the app's menus.
    appMenuCorner_ = get("TopBar/appMenuCorner", "true") != "false";
    if (!desktop_) return;

    ui::DesktopConfig c;
    c.theme = theme;
    c.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    // Above the wallpaper, under every window (their z starts at the window level).
    c.z = 0.01f;
    c.camera = ownsOverview_;
    c.windowRadius = look_.windowRadius > 0 ? look_.windowRadius : 18.f;
    c.showIcons = get("DesktopDisplay/showIcons", "true") != "false";
    c.showWidgets = get("DesktopDisplay/showWidgets", "true") != "false";
    c.widgetOpacity = std::clamp(float(std::atof(get("DesktopDisplay/widgetOpacity", "1").c_str())), 0.f, 1.f);
    if (auto *wh = static_cast<DesktopWidgetHostImpl *>(desktopWidgetHost_)) wh->opacity = c.widgetOpacity;
    if (ownsOverview_ && ov_.open) desktopDismissModal();
    c.visible = (ownerUid() == primaryUid() && !greeterMode()) || (ownerUid() != primaryUid() && agentReady(ownerUid()));
    // The free area, as DesktopWindow.qml left it: the sidebar's strip on the right, or the
    // top bar's strip across the top.
    const float W = float(world.output.rect.w), H = float(world.output.rect.h);
    const bool topbar = topBarLayout();
    // The sidebar's bar keeps its own edge (left, bottom) instead of the right.
    const int edge = sideBarEdge();
    const float dock = float(effectiveDockWidth()) + 5.f;
    const float right = topbar ? 5.f : edge == 0 ? dock : 0.f, left = !topbar && edge == 1 ? dock : 0.f;
    const float bottom = !topbar && edge == 2 ? dock : 0.f;
    const float top = float(topStripPx());
    c.area = {left, top, std::max(0.f, W - right - left), std::max(0.f, H - top - bottom)};
    desktop_->update(c);
}

void Interface::desktopAct(const ui::DesktopAction &a) {
    if (a.verb == "open") {
        const svc::DesktopEntry &e = a.entry;
        std::string cmd;
        if (e.kind == "trash") cmd = "gio open trash:/// || xdg-open trash:///";
        else if (e.kind == "launcher") cmd = "gio launch " + shQuote(e.path);
        else if (e.kind == "link") cmd = "xdg-open " + shQuote(e.target);
        // An untrusted launcher is shown in the file manager, never run.
        else if (e.kind == "file" && e.path.size() > 8 && e.path.compare(e.path.size() - 8, 8, ".desktop") == 0) cmd = svc::fileRevealCommand(e.path);
        else cmd = "xdg-open " + shQuote(e.path);
        host.debug("desktop: " + cmd);
        spawnUser(cmd);
    } else if (a.verb == "reveal" && !a.paths.empty()) {
        spawnUser(svc::fileRevealCommand(a.paths[0]));
    } else if (a.verb == "folder") {
        const std::string folder = svc::DesktopFiles::desktopFolder();
        if (!folder.empty()) spawnUser("mkdir -p " + shQuote(folder) + " && xdg-open " + shQuote(folder));
    } else if (a.verb == "shelf-add" && desktopFiles_) {
        desktopFiles_->shelfAdd("", a.paths);
    } else if (a.verb == "shelf-remove" && desktopFiles_ && !a.paths.empty()) {
        desktopFiles_->shelfRemove(a.paths[0]);
    } else if (a.verb == "drop") {
        // Into the desktop folder: moved on its filesystem (a rename), else copied, or copied
        // always for a shelf entry (the shelf only points at the file). Nothing is overwritten.
        const std::string folder = svc::DesktopFiles::desktopFolder();
        if (folder.empty()) return;
        ::mkdir(folder.c_str(), 0755);
        struct stat fst{};
        ::stat(folder.c_str(), &fst);
        std::string cmd;
        for (const std::string &p : a.paths) {
            if (dirOf(p) == folder || p == folder) continue;
            struct stat st{};
            if (!stillwater::fsguard::statPath(p, &st, false, 300)) continue;
            const std::string dest = freeName(folder, baseOf(p));
            if (dest.empty()) continue;
            const bool move = !a.copy && st.st_dev == fst.st_dev;
            cmd += std::string(cmd.empty() ? "" : "; ") + (move ? "mv -n -- " : "cp -a -n --reflink=auto -- ") + shQuote(p) + " " + shQuote(dest);
        }
        if (!cmd.empty()) {
            host.debug("desktop: " + cmd);
            spawnUser(cmd);
        }
    }
}

void Interface::desktopPointer(double x, double y) {
    if (!desktop_) return;
    desktop_->pointer(x, y, desktopOwnsPointer());
}

void Interface::desktopDismissModal() {
    if (desktop_) desktop_->dismissModal();
}

// The desktop has the pointer: the core hit-tests its canvas there (nothing above it), and
// the overview isn't up (it zooms the desktop into a picture).
bool Interface::desktopOwnsPointer() const {
    if (!desktop_ || !desktop_->canvas()) return false;
    if (ownsOverview_ && ov_.open) return false;
    if (host.canPointerNode()) {
        const ms_handle p = host.pointerNode();
        return p == desktop_->canvas() ||
               (desktop_->menuCanvas() && p == desktop_->menuCanvas()) ||
               (desktop_->pickerCanvas() && p == desktop_->pickerCanvas());
    }
    return host.pointerFocus() == 0;
}

bool Interface::desktopButton(uint32_t button, bool pressed) {
    return desktop_ && desktop_->button(button, pressed, desktopOwnsPointer());
}

bool Interface::desktopAxis(double dy, int32_t v120y, uint32_t source) {
    return desktop_ && desktop_->axis(dy, v120y, source, desktopOwnsPointer());
}

bool Interface::desktopGrabEnd() { return desktop_ && desktop_->grabEnd(); }

bool Interface::desktopPaint(ms_handle node, const ms_canvas_target &t) {
    if (!desktop_ || !node) return false;
    if (node == desktop_->canvas()) {
        desktop_->paint(t);
        return true;
    }
    if (desktop_->menuCanvas() && node == desktop_->menuCanvas()) {
        desktop_->paintMenu(t);
        return true;
    }
    if (desktop_->pickerCanvas() && node == desktop_->pickerCanvas()) {
        desktop_->paintPicker(t);
        return true;
    }
    return false;
}

// The thumbnails of another account's files are in its own cache, which this process can't
// read: each one missing from ours is asked of its agent, by its freedesktop name.
void Interface::agentThumbsWanted(AgentAccount &a) {
    if (!a.desk || a.realHome.empty() || !a.conn) return;
    const std::string root = ui::ThumbnailCache::cacheRoot();
    auto want = [&](const std::string &path, bool thumbable) {
        if (!thumbable || path.rfind(a.realHome + "/", 0) != 0) return;
        const std::string md5 = ui::ThumbnailCache::uriMd5(ui::ThumbnailCache::canonicalUri(path));
        if (a.thumbAsked.count(md5)) return;
        for (const char *f : {"xx-large", "x-large", "large", "normal"})
            if (::access((root + "/" + f + "/" + md5 + ".png").c_str(), R_OK) == 0) return;
        a.thumbAsked.insert(md5);
        reply(a.conn, "EVENT:AGENT_THUMB " + md5);
    };
    for (const auto &e : a.desk->icons) want(e.path, e.thumbable);
    for (const auto &e : a.desk->shelf) want(e.path, e.thumbable && e.exists);
}

void Interface::agentThumbArrived(const std::string &md5, const std::string &flavor, const std::string &png) {
    const std::string dir = ui::ThumbnailCache::cacheRoot() + "/" + flavor;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string path = dir + "/" + md5 + ".png", tmp = path + ".part";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(png.data(), std::streamsize(png.size()));
        if (!out) return;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) return;
    ui::ThumbnailCache::retryMisses();
    if (desktop_ && desktop_->canvas()) host.canvasDamage(desktop_->canvas());
    skiaBarSync();
}

// Another account's desktop and shelf, as its agent scanned them (roles/account_agent.cpp).
void Interface::agentDesktopApply() {
    auto it = agents_.find(ownerUid());
    if (it == agents_.end() || !it->second.desk) return;
    if (desktop_) desktop_->setFiles(*it->second.desk);
    if (skiaWidgets_) skiaWidgets_->setShelfEntries(it->second.desk->shelf);
    // Its icons load as they're drawn: a few more frames so every one lands, in the desktop and
    // in what samples it (the blurred copy behind glass).
    desktopRedraws_ = 3;
    if (desktop_ && desktop_->canvas()) host.canvasDamage(desktop_->canvas());
}

// The desktop looks different (a theme switch): repaint it, and let the blur behind glass follow.
void Interface::desktopRepaintHard() {
    if (!desktop_ || !desktop_->canvas()) return;
    host.canvasHardDamage(desktop_->canvas());
    desktopRedraws_ = 3;  // icons and widgets finish loading in the new mode
}

bool Interface::desktopTimer(ms_handle t) {
    if (!t || t != desktopPoll_) return false;
    desktopSync();
    greeterEnsure();
    agentIconFlush();
    if (desktop_) desktop_->tickWidgets(host.timeMs());
    if (desktopRedraws_ > 0 && desktop_ && desktop_->canvas()) {
        --desktopRedraws_;
        host.canvasHardDamage(desktop_->canvas());  // hard: the blur behind glass is remade too
    }
    return true;
}

bool Interface::desktopFdReady(ms_handle watch) {
    if (watch && watch == desktopWidgetWakeWatch_ && desktopWidgetWakeFd_ >= 0) {
        uint64_t val = 0;
        while (::read(desktopWidgetWakeFd_, &val, sizeof(val)) > 0) {}
        if (desktop_ && desktop_->canvas()) host.canvasDamage(desktop_->canvas());
        return true;
    }
    if (!watch || watch != desktopWatch_ || !desktopFiles_) return false;
    svc::DesktopSnapshot snap;
    if (desktopFiles_->take(snap)) {
        // Only the session account's own folder is scanned here: another account's comes from its
        // agent (a scan of its mirror would show an empty desktop and reset its layout).
        if (ownerUid() != primaryUid() || uiViaAgent()) return true;
        if (desktop_) desktop_->setFiles(snap);
        if (skiaWidgets_) skiaWidgets_->setShelfEntries(snap.shelf);
    }
    return true;
}

std::string Interface::desktopMsg(std::string_view args) {
    if (!desktop_) return "no desktop (built without Skia?)";
    std::istringstream in{std::string(args)};
    std::string verb;
    in >> verb;
    if (verb.empty() || verb == "status") return desktop_->describe();
    if (verb == "reset") {
        desktop_->resetLayout();
        return "layout reset";
    }
    if (verb == "refresh") {
        if (desktopFiles_) desktopFiles_->refresh();
        return "rescanning";
    }
    if (verb == "pin" || verb == "unpin") {
        std::string rest;
        std::getline(in, rest);
        while (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
        if (rest.empty()) return "usage: desktop " + verb + " <path>";
        if (verb == "pin") desktopFiles_->shelfAdd("", {rest});
        else desktopFiles_->shelfRemove(rest);
        return verb + "ned " + rest;
    }
    if (verb == "picker") {
        desktop_->openPicker(float(world.output.rect.w) * 0.5f, float(world.output.rect.h) * 0.5f, 0, 0);
        return "picker opened";
    }
    return "desktop [status|reset|refresh|picker|pin <path>|unpin <path>]";
}

}  // namespace stillwater::iface

#else  // no Skia: no desktop of the plugin's

namespace stillwater::iface {
void Interface::desktopStart() {}
void Interface::desktopStop() {}
void Interface::desktopWidgetsSync() {}
std::vector<stillwater::desktop::DesktopWidgetPlugin *> Interface::desktopTrustedWidgets() const { return {}; }
void Interface::desktopSync() {}
void Interface::desktopDismissModal() {}
void Interface::desktopPointer(double, double) {}
bool Interface::desktopOwnsPointer() const { return false; }
bool Interface::desktopButton(uint32_t, bool) { return false; }
bool Interface::desktopAxis(double, int32_t, uint32_t) { return false; }
bool Interface::desktopGrabEnd() { return false; }
bool Interface::desktopPaint(ms_handle, const ms_canvas_target &) { return false; }
bool Interface::desktopTimer(ms_handle) { return false; }
void Interface::agentDesktopApply() {}
void Interface::agentThumbsWanted(AgentAccount &) {}
void Interface::agentThumbArrived(const std::string &, const std::string &, const std::string &) {}
bool Interface::desktopFdReady(ms_handle) { return false; }
std::string Interface::desktopMsg(std::string_view) { return "built without Skia: no desktop"; }
// Per-session host interface for dynamically loaded desktop widget plugins.
struct DesktopWidgetHostImpl final : stillwater::desktop::DesktopWidgetHost {
    int wakeFd = -1;
    float opacity = 1.f;
    std::string storage;

    std::string storageDir() const override { return storage; }
    stillwater::svc::LocationFix location() const override { return {}; }
    float widgetOpacity() const override { return opacity; }
    void wake() override {
        if (wakeFd >= 0) {
            const uint64_t one = 1;
            const ssize_t n = ::write(wakeFd, &one, sizeof(one));
            (void)n;
        }
    }
};

}  // namespace stillwater::iface

#endif
