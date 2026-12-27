// stillwater-wallpaper-viewer: the coastline wallpaper's generator (libs/wallpaper), opened from
// Settings > Appearance > Wallpaper.
//
// The window previews the wallpaper exactly as it will be made: generated for the monitor's
// resolution (its current mode, in pixels) and scaled to fit the window. Keys change the camera,
// the light and each mode's contrast live; an overlay lists them (H hides it). W saves: the
// settings go to $XDG_CONFIG_HOME/myshell/wallpaper.json (wallpaper/settings.hpp), the day and
// night pictures are rendered at the monitor's resolution into ~/.local/share/stillwater/
// wallpapers/, and those become the desktop's light and dark wallpapers (app_theme.json and
// TelemetryService.conf's [Desktop], which the plugin and Settings follow).
//
// It follows the system's corner radius (frameRadiusPx) and dark mode (isDarkMode) from
// app_theme.json, and wallpaper.json, both checked once a second.
//
// Without a window:
//   --png FILE / --svg FILE   render one picture (--size, default 2560x1600) and exit
//   --apply                   render and apply the wallpaper as W does (--size, --scale), and
//                             exit; with --random, a new random scene first. The plugin runs
//                             `--apply --random` on the first start, so the desktop opens on a
//                             wallpaper of its own.
#include "util/config.hpp"
#include "wallpaper/coast.hpp"
#include "wallpaper/settings.hpp"
#include "util/json.hpp"
#include "util/qsettings_ini.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkRRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTypeface.h"
#include "include/encode/SkPngEncoder.h"
#include "include/ports/SkFontMgr_fontconfig.h"
#include "include/ports/SkFontScanner_FreeType.h"
#include "include/svg/SkSVGCanvas.h"

#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "xdg-shell-client-protocol.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace wp = sw::wallpaper;
namespace json = stillwater::json;
namespace fs = std::filesystem;

namespace {

std::string configRoot() {
    if (const char *x = std::getenv("XDG_CONFIG_HOME"); x && *x) return x;
    if (const char *h = std::getenv("HOME"); h && *h) return std::string(h) + "/.config";
    return {};
}
std::string themePath() { return stillwater::iface::accountConfigPath("app_theme.json"); }
std::string wallpaperDir() {
    std::string root;
    if (const char *x = std::getenv("XDG_DATA_HOME"); x && *x) root = x;
    else if (const char *h = std::getenv("HOME"); h && *h) root = std::string(h) + "/.local/share";
    return root + "/stillwater/wallpapers";
}

std::optional<json::Value> readJson(const std::string &path) {
    std::ifstream f(path);
    if (!f) return std::nullopt;
    std::stringstream ss;
    ss << f.rdbuf();
    json::Value v = json::parse(ss.str());
    if (!v.isObject()) return std::nullopt;
    return v;
}

int64_t mtimeNs(const std::string &path) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

uint64_t randomSeed() {
    uint64_t s = 0;
    if (const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC); fd >= 0) {
        if (::read(fd, &s, sizeof s) != ssize_t(sizeof s)) s = 0;
        ::close(fd);
    }
    if (!s) s = uint64_t(std::time(nullptr)) * 2654435761ull ^ uint64_t(::getpid());
    return (s >> 33) | 1;  // small enough to read back from JSON exactly
}

// ---- the state both modes share ------------------------------------------------------------

struct Options {
    wp::Params p;      // radius (logical px) and night: the system's; the rest comes from s
    wp::Settings s;    // the wallpaper's own settings
    bool radiusPinned = false, modePinned = false;  // a flag or key overrides the theme file
    std::string png, svg;                           // headless outputs
    bool apply = false, random = false;             // headless: render and apply
    int outW = 0, outH = 0;                         // headless size (0: the default)
    float scale = 1.f;                              // headless: device px per logical px (radius)
};

// The theme file's radius and mode, unless pinned. Returns true when something changed.
bool applyTheme(Options &o) {
    auto v = readJson(themePath());
    if (!v) return false;
    bool changed = false;
    if (!o.radiusPinned) {
        if (const json::Value *r = v->get("frameRadiusPx"); r && r->kind == json::Value::Number) {
            const float nr = float(std::clamp(r->n, 0.0, 32.0));
            changed |= nr != o.p.radiusPx;
            o.p.radiusPx = nr;
        }
    }
    if (!o.modePinned) {
        if (const json::Value *d = v->get("isDarkMode"); d && d->kind == json::Value::Bool) {
            changed |= d->b != o.p.night;
            o.p.night = d->b;
        }
    }
    return changed;
}

// The paint parameters for a picture of w x h device pixels at `scale` device px per logical
// px: the system's radius and mode with the wallpaper's settings.
wp::Params params(const Options &o, int w, int h, float scale) {
    wp::Params p = o.p;
    o.s.applyTo(p);
    p.width = w, p.height = h;
    p.radiusPx *= scale;
    return p;
}

void usage() {
    std::fprintf(stderr,
                 "usage: stillwater-wallpaper-viewer [--seed N] [--pitch DEG] [--yaw DEG] [--roll DEG] [--fov DEG]\n"
                 "                                   [--light-az DEG] [--light-el DEG]\n"
                 "                                   [--contrast-day K] [--contrast-night K]\n"
                 "                                   [--radius PX] [--night|--day]\n"
                 "                                   [--png FILE] [--svg FILE] [--apply [--random]]\n"
                 "                                   [--size WxH] [--scale S]\n"
                 "  With no output flag it opens the generator's window, sized for the monitor.\n"
                 "  --png/--svg render at --size (default 2560x1600) and exit.\n"
                 "  --apply renders the day and night pictures at --size, makes them the desktop's\n"
                 "  wallpapers and saves the settings; --random rolls a new scene first; --scale is\n"
                 "  the monitor's scale (the corner radius is in logical pixels).\n"
                 "  The radius and day/night follow ~/.config/stillwater/app_theme.json unless given;\n"
                 "  the rest defaults from ~/.config/myshell/wallpaper.json.\n");
}

bool parseArgs(int argc, char **argv, Options &o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : nullptr; };
        const char *v = nullptr;
        if (a == "--seed" && (v = next())) o.s.seed = std::strtoull(v, nullptr, 10);
        else if ((a == "--pitch" || a == "--tilt") && (v = next())) o.s.pitch = std::strtof(v, nullptr);
        else if (a == "--yaw" && (v = next())) o.s.yaw = std::strtof(v, nullptr);
        else if (a == "--roll" && (v = next())) o.s.roll = std::strtof(v, nullptr);
        else if (a == "--fov" && (v = next())) o.s.fov = std::strtof(v, nullptr);
        else if (a == "--light-az" && (v = next())) o.s.lightAzimuth = std::strtof(v, nullptr);
        else if (a == "--light-el" && (v = next())) o.s.lightElevation = std::strtof(v, nullptr);
        else if (a == "--contrast-day" && (v = next())) o.s.contrastDay = std::strtof(v, nullptr);
        else if (a == "--contrast-night" && (v = next())) o.s.contrastNight = std::strtof(v, nullptr);
        else if (a == "--radius" && (v = next())) o.p.radiusPx = std::strtof(v, nullptr), o.radiusPinned = true;
        else if (a == "--night") o.p.night = true, o.modePinned = true;
        else if (a == "--day") o.p.night = false, o.modePinned = true;
        else if (a == "--size" && (v = next())) {
            if (std::sscanf(v, "%dx%d", &o.outW, &o.outH) != 2 || o.outW < 64 || o.outH < 64) return false;
        } else if (a == "--scale" && (v = next())) o.scale = std::clamp(std::strtof(v, nullptr), 0.5f, 4.f);
        else if (a == "--png" && (v = next())) o.png = v;
        else if (a == "--svg" && (v = next())) o.svg = v;
        else if (a == "--apply") o.apply = true;
        else if (a == "--random") o.random = true;
        else return false;
    }
    o.s.clamp();
    return true;
}

// ---- rendering to files --------------------------------------------------------------------

bool writePng(const std::string &path, const wp::Params &p) {
    const wp::Scene sc = wp::generate(p);
    sk_sp<SkSurface> surf = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(p.width, p.height));
    if (!surf) return false;
    wp::paint(surf->getCanvas(), sc, p);
    SkPixmap pm;
    if (!surf->peekPixels(&pm)) return false;
    const std::string tmp = path + ".tmp";
    {
        SkFILEWStream out(tmp.c_str());
        if (!out.isValid() || !SkPngEncoder::Encode(&out, pm, {})) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;  // never a half-written wallpaper
}

bool writeSvg(const std::string &path, wp::Params p) {
    p.softShadows = false;
    const wp::Scene sc = wp::generate(p);
    SkFILEWStream out(path.c_str());
    if (!out.isValid()) return false;
    {
        std::unique_ptr<SkCanvas> cv = SkSVGCanvas::Make(SkRect::MakeWH(float(p.width), float(p.height)), &out);
        if (!cv) return false;
        wp::paint(cv.get(), sc, p);
    }  // the canvas writes its closing tag when destroyed
    return true;
}

// Makes the pictures the desktop's wallpapers: app_theme.json (what Settings reads first) and
// TelemetryService.conf's [Desktop] (what the plugin follows, and Settings' fallback).
bool setDesktopWallpapers(const std::string &day, const std::string &night) {
    bool ok = true;
    if (auto v = readJson(themePath())) {  // only when it exists: Settings creates it
        auto set = [&](const char *key, const std::string &val) {
            json::Value s;
            s.kind = json::Value::String;
            s.s = val;
            for (auto &[k, x] : v->o)
                if (k == key) { x = s; return; }
            v->o.emplace_back(key, s);
        };
        set("wallpaperPath", day);
        set("darkWallpaperPath", night);
        const std::string tmp = themePath() + ".tmp";
        std::ofstream f(tmp, std::ios::trunc);
        f << json::dump(*v) << '\n';
        f.close();
        ok &= f.good() && std::rename(tmp.c_str(), themePath().c_str()) == 0;
    }
    const std::string ini = stillwater::qs::shellConfPath();
    std::error_code ec;
    fs::create_directories(fs::path(ini).parent_path(), ec);
    ok &= stillwater::qs::setRaw(ini, "Desktop", "wallpaperPath", stillwater::qs::escapeString(day));
    ok &= stillwater::qs::setRaw(ini, "Desktop", "darkWallpaperPath", stillwater::qs::escapeString(night));
    return ok;
}

// Saves the settings, renders the day and night pictures at w x h and applies them. Each save
// writes new file names (the desktop re-reads a wallpaper when its path changes) and removes
// the generator's older pictures.
bool applyWallpaper(const Options &o, int w, int h, float scale) {
    const std::string dir = wallpaperDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    char stamp[32];
    std::snprintf(stamp, sizeof stamp, "%lld", (long long)std::time(nullptr));
    const std::string base = dir + "/coast-" + std::to_string(o.s.seed) + "-" + stamp;
    const std::string day = base + "-day.png", night = base + "-night.png";
    Options d = o, n = o;
    d.p.night = false, n.p.night = true;
    if (!writePng(day, params(d, w, h, scale)) || !writePng(night, params(n, w, h, scale))) {
        std::fprintf(stderr, "apply: could not write the pictures in %s\n", dir.c_str());
        return false;
    }
    if (!wp::saveSettings(wp::settingsPath(), o.s)) std::fprintf(stderr, "apply: could not save %s\n", wp::settingsPath().c_str());
    if (!setDesktopWallpapers(day, night)) {
        std::fprintf(stderr, "apply: could not set the desktop's wallpaper\n");
        return false;
    }
    for (const auto &e : fs::directory_iterator(dir, ec)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("coast-", 0) == 0 && e.path() != fs::path(day) && e.path() != fs::path(night)) fs::remove(e.path(), ec);
    }
    std::fprintf(stderr, "applied %s and %s (%dx%d)\n", day.c_str(), night.c_str(), w, h);
    return true;
}

// ---- the window ----------------------------------------------------------------------------

struct Buffer {
    wl_buffer *buf = nullptr;
    void *data = nullptr;
    size_t size = 0;
    int w = 0, h = 0;
    bool busy = false;
};

enum class Job { Apply, Export };

struct App {
    Options opt;
    wl_display *dpy = nullptr;
    wl_registry *reg = nullptr;
    wl_compositor *comp = nullptr;
    uint32_t compVersion = 0;
    wl_shm *shm = nullptr;
    xdg_wm_base *wm = nullptr;
    wl_seat *seat = nullptr;
    wl_keyboard *kbd = nullptr;
    wl_output *output = nullptr;
    int outputW = 0, outputH = 0, outputScale = 1;  // the monitor: current mode (px), scale
    wl_surface *surf = nullptr;
    xdg_surface *xsurf = nullptr;
    xdg_toplevel *top = nullptr;
    xkb_context *xkb = nullptr;
    xkb_keymap *keymap = nullptr;
    xkb_state *xstate = nullptr;

    int logicalW = 1280, logicalH = 800;
    int scale = 1;
    bool configured = false, dirty = true, running = true;
    Buffer bufs[2];

    std::optional<wp::Scene> scene;
    wp::Params sceneFor;  // the params the scene was generated with
    int64_t themeMtime = 0, settingsMtime = 0;
    bool unsaved = false;      // keys changed the settings since the last load or save
    bool overlay = true;       // the keys' overlay
    std::string status;        // the overlay's last line
    std::vector<std::pair<pid_t, Job>> jobs;  // background saves and exports

    sk_sp<SkFontMgr> fonts;
    sk_sp<SkTypeface> face, faceBold;

    // Key repeat (the compositor sends the rate; the client repeats).
    int32_t repeatRate = 25, repeatDelay = 400;
    xkb_keysym_t repeatSym = 0;
    std::chrono::steady_clock::time_point nextRepeat;

    // The wallpaper's size: the monitor's mode, or the window's when the output said nothing.
    int genW() const { return outputW > 0 ? outputW : logicalW * scale; }
    int genH() const { return outputH > 0 ? outputH : logicalH * scale; }
    bool busy(Job j) const {
        for (const auto &[pid, k] : jobs)
            if (k == j) return true;
        return false;
    }

    void title() {
        char t[200];
        std::snprintf(t, sizeof t, "Wallpaper generator%s — %d × %d, %s", unsaved ? " *" : "", genW(), genH(), opt.p.night ? "night" : "day");
        if (top) xdg_toplevel_set_title(top, t);
    }
};

void destroyBuffer(Buffer &b) {
    if (b.buf) wl_buffer_destroy(b.buf);
    if (b.data) munmap(b.data, b.size);
    b = Buffer{};
}

void bufferRelease(void *data, wl_buffer *) { static_cast<Buffer *>(data)->busy = false; }
const wl_buffer_listener kBufferListener = {bufferRelease};

bool makeBuffer(App &a, Buffer &b, int w, int h) {
    destroyBuffer(b);
    const int stride = w * 4;
    const size_t size = size_t(stride) * h;
    const int fd = memfd_create("wallpaper-viewer", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, off_t(size)) != 0) { close(fd); return false; }
    void *data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    wl_shm_pool *pool = wl_shm_create_pool(a.shm, fd, int32_t(size));
    b.buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    b.data = data, b.size = size, b.w = w, b.h = h;
    wl_buffer_add_listener(b.buf, &kBufferListener, &b);
    return true;
}

// The keys' overlay: a panel over the preview's top-left corner, in window pixels.
void drawOverlay(App &a, SkCanvas *cv, SkRect area) {
    if (!a.face) return;
    const float u = float(a.scale);
    const wp::Settings &s = a.opt.s;
    const bool night = a.opt.p.night;
    struct Row { const char *keys; std::string what; };
    char buf[96];
    std::vector<Row> rows;
    std::snprintf(buf, sizeof buf, "Turn round the scene  (%g°)", double(s.yaw));
    rows.push_back({"← →", buf});
    std::snprintf(buf, sizeof buf, "Tilt toward the horizon  (%g°)", double(s.pitch));
    rows.push_back({"↑ ↓", buf});
    std::snprintf(buf, sizeof buf, "Roll  (%g°)", double(s.roll));
    rows.push_back({"Z  X", buf});
    std::snprintf(buf, sizeof buf, "Field of view  (%g°)", double(s.fov));
    rows.push_back({"−  =", buf});
    std::snprintf(buf, sizeof buf, "Light direction  (%g°)", double(s.lightAzimuth));
    rows.push_back({"J  L", buf});
    std::snprintf(buf, sizeof buf, "Light height  (%g°)", double(s.lightElevation));
    rows.push_back({"I  K", buf});
    std::snprintf(buf, sizeof buf, "%s contrast  (%.2f)", night ? "Night" : "Day", double(night ? s.contrastNight : s.contrastDay));
    rows.push_back({"C  V", buf});
    rows.push_back({"N", night ? "Show day" : "Show night"});
    rows.push_back({"Space", "New scene"});
    rows.push_back({"R", "Reset the camera, light and contrast"});
    rows.push_back({"W", "Save and set as wallpaper"});
    rows.push_back({"S", "Export PNG and SVG to Pictures"});
    rows.push_back({"H", "Hide these keys"});
    rows.push_back({"Esc", "Close"});

    SkFont title(a.faceBold ? a.faceBold : a.face, 15.f * u), body(a.face, 13.f * u), key(a.faceBold ? a.faceBold : a.face, 12.f * u);
    title.setSubpixel(true), body.setSubpixel(true), key.setSubpixel(true);
    const float pad = 16.f * u, line = 21.f * u, keyW = 58.f * u;
    float textW = 0;
    for (const Row &r : rows) textW = std::max(textW, body.measureText(r.what.data(), r.what.size(), SkTextEncoding::kUTF8));
    std::snprintf(buf, sizeof buf, "%d × %d · %s", a.genW(), a.genH(), night ? "night" : "day");
    const std::string sub = buf;
    const float w = std::max(keyW + textW, body.measureText(sub.data(), sub.size(), SkTextEncoding::kUTF8)) + 2 * pad;
    const float h = pad + 20.f * u + line + 8.f * u + float(rows.size()) * line + (a.status.empty() ? 0.f : line + 6.f * u) + pad;
    const float m = 16.f * u;
    const SkRect panel = SkRect::MakeXYWH(area.left() + m, area.top() + m, std::min(w, area.width() - 2 * m), h);
    const float r = std::max(4.f, a.opt.p.radiusPx) * u;
    SkPaint bg;
    bg.setAntiAlias(true);
    bg.setColor(SkColorSetARGB(200, 18, 20, 24));
    cv->drawRRect(SkRRect::MakeRectXY(panel, r, r), bg);

    SkPaint fg;
    fg.setAntiAlias(true);
    float y = panel.top() + pad + 14.f * u;
    const float x = panel.left() + pad;
    fg.setColor(SK_ColorWHITE);
    cv->drawString("Wallpaper generator", x, y, title, fg);
    y += line;
    fg.setColor(SkColorSetARGB(255, 170, 178, 190));
    cv->drawString(sub.c_str(), x, y, body, fg);
    y += line + 8.f * u;
    for (const Row &rw : rows) {
        SkPaint chip;
        chip.setAntiAlias(true);
        chip.setColor(SkColorSetARGB(60, 255, 255, 255));
        const float kw = key.measureText(rw.keys, std::strlen(rw.keys), SkTextEncoding::kUTF8) + 10.f * u;
        cv->drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x, y - 14.f * u, kw, 18.f * u), 4.f * u, 4.f * u), chip);
        fg.setColor(SK_ColorWHITE);
        cv->drawString(rw.keys, x + 5.f * u, y, key, fg);
        fg.setColor(SkColorSetARGB(255, 214, 219, 226));
        cv->drawString(rw.what.c_str(), x + keyW, y, body, fg);
        y += line;
    }
    if (!a.status.empty()) {
        y += 6.f * u;
        fg.setColor(SkColorSetARGB(255, 255, 214, 140));
        cv->drawString(a.status.c_str(), x, y, body, fg);
    }
}

void redraw(App &a) {
    if (!a.configured || !a.dirty) return;
    const int w = a.logicalW * a.scale, h = a.logicalH * a.scale;
    Buffer *b = nullptr;
    for (Buffer &c : a.bufs)
        if (!c.busy) { b = &c; break; }
    if (!b) return;  // both with the compositor: wait for a release
    if ((b->w != w || b->h != h) && !makeBuffer(a, *b, w, h)) return;

    // The wallpaper as it will be made: the monitor's size and scale, then fitted to the window.
    const int gw = a.genW(), gh = a.genH();
    const wp::Params p = params(a.opt, gw, gh, float(a.outputScale));
    const wp::Params &g = a.sceneFor;
    if (!a.scene || g.seed != p.seed || g.width != gw || g.height != gh || g.cameraPitchDeg != p.cameraPitchDeg ||
        g.cameraYawDeg != p.cameraYawDeg || g.cameraRollDeg != p.cameraRollDeg || g.fovDeg != p.fovDeg) {
        a.scene = wp::generate(p);
        a.sceneFor = p;
    }
    const SkImageInfo info = SkImageInfo::Make(w, h, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
    sk_sp<SkSurface> s = SkSurfaces::WrapPixels(info, b->data, size_t(w) * 4);
    if (!s) return;
    SkCanvas *cv = s->getCanvas();
    cv->clear(SkColorSetRGB(24, 26, 30));
    const float k = std::min(float(w) / float(gw), float(h) / float(gh));
    const SkRect area = SkRect::MakeXYWH((float(w) - gw * k) * 0.5f, (float(h) - gh * k) * 0.5f, gw * k, gh * k);
    cv->save();
    cv->translate(area.left(), area.top());
    cv->scale(k, k);
    wp::paint(cv, *a.scene, p);
    cv->restore();
    if (a.overlay) drawOverlay(a, cv, area);

    if (a.compVersion >= 3) wl_surface_set_buffer_scale(a.surf, a.scale);
    wl_surface_attach(a.surf, b->buf, 0, 0);
    wl_surface_damage_buffer(a.surf, 0, 0, w, h);
    wl_surface_commit(a.surf);
    b->busy = true;
    a.dirty = false;
    a.title();
}

// Runs fn in a child process (the files take seconds; the window keeps answering), tracked
// in a.jobs until it ends.
template <typename Fn>
void startJob(App &a, Job kind, Fn fn) {
    wl_display_flush(a.dpy);
    const pid_t pid = fork();
    if (pid == 0) _exit(fn() ? 0 : 1);  // touches nothing of the parent's Wayland connection
    if (pid < 0) {
        a.status = "Could not start: fork failed";
        return;
    }
    a.jobs.push_back({pid, kind});
}

void saveAndApply(App &a) {
    if (a.busy(Job::Apply)) return;
    const Options o = a.opt;
    const int w = a.genW(), h = a.genH();
    const float sc = float(a.outputScale);
    startJob(a, Job::Apply, [o, w, h, sc] { return applyWallpaper(o, w, h, sc); });
    a.status = "Saving and setting the wallpaper…";
    a.dirty = true;
}

void exportAll(App &a) {
    if (a.busy(Job::Export)) return;
    std::string dir;
    if (const char *h = std::getenv("HOME"); h && *h) dir = std::string(h) + "/Pictures";
    else dir = ".";
    const Options o = a.opt;
    const int w = a.genW(), h = a.genH();
    const float sc = float(a.outputScale);
    startJob(a, Job::Export, [o, w, h, sc, dir] {
        std::error_code ec;
        fs::create_directories(dir, ec);
        bool ok = true;
        for (int night = 0; night < 2; ++night) {
            Options x = o;
            x.p.night = night;
            const wp::Params p = params(x, w, h, sc);
            const std::string base = dir + "/stillwater-coast-" + std::to_string(p.seed) + (night ? "-night" : "-day");
            ok &= writePng(base + ".png", p) && writeSvg(base + ".svg", p);
        }
        return ok;
    });
    a.status = "Exporting to " + dir + "…";
    a.dirty = true;
}

void reapJobs(App &a) {
    for (size_t i = 0; i < a.jobs.size();) {
        int st = 0;
        const pid_t r = ::waitpid(a.jobs[i].first, &st, WNOHANG);
        if (r == 0) { ++i; continue; }
        const bool ok = r > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        if (a.jobs[i].second == Job::Apply) {
            a.status = ok ? "Saved and set as the wallpaper" : "Could not set the wallpaper";
            if (ok) {
                a.unsaved = false;
                a.settingsMtime = mtimeNs(wp::settingsPath());  // our own save: nothing to reload
            }
        } else {
            a.status = ok ? "Exported to Pictures" : "Export failed";
        }
        a.dirty = true;
        a.jobs.erase(a.jobs.begin() + long(i));
    }
}

// -- listeners

void wmPing(void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }
const xdg_wm_base_listener kWmListener = {wmPing};

void xsurfConfigure(void *data, xdg_surface *xs, uint32_t serial) {
    auto &a = *static_cast<App *>(data);
    xdg_surface_ack_configure(xs, serial);
    a.configured = true;
    a.dirty = true;
}
const xdg_surface_listener kXsurfListener = {xsurfConfigure};

void topConfigure(void *data, xdg_toplevel *, int32_t w, int32_t h, wl_array *) {
    auto &a = *static_cast<App *>(data);
    if (w > 0 && h > 0 && (w != a.logicalW || h != a.logicalH)) a.logicalW = w, a.logicalH = h, a.dirty = true;
}
void topClose(void *data, xdg_toplevel *) { static_cast<App *>(data)->running = false; }
void topBounds(void *, xdg_toplevel *, int32_t, int32_t) {}
void topCaps(void *, xdg_toplevel *, wl_array *) {}
const xdg_toplevel_listener kTopListener = {topConfigure, topClose, topBounds, topCaps};

void surfEnter(void *, wl_surface *, wl_output *) {}
void surfLeave(void *, wl_surface *, wl_output *) {}
void surfScale(void *data, wl_surface *, int32_t s) {
    auto &a = *static_cast<App *>(data);
    if (s > 0 && s != a.scale) a.scale = s, a.dirty = true;
}
void surfTransform(void *, wl_surface *, uint32_t) {}
const wl_surface_listener kSurfListener = {surfEnter, surfLeave, surfScale, surfTransform};

void outGeometry(void *, wl_output *, int32_t, int32_t, int32_t, int32_t, int32_t, const char *, const char *, int32_t) {}
void outMode(void *data, wl_output *, uint32_t flags, int32_t w, int32_t h, int32_t) {
    auto &a = *static_cast<App *>(data);
    if ((flags & WL_OUTPUT_MODE_CURRENT) && (w != a.outputW || h != a.outputH)) a.outputW = w, a.outputH = h, a.dirty = true;
}
void outDone(void *, wl_output *) {}
void outScale(void *data, wl_output *, int32_t s) {
    auto &a = *static_cast<App *>(data);
    if (s > 0 && s != a.outputScale) a.outputScale = s, a.dirty = true;
}
void outName(void *, wl_output *, const char *) {}
void outDesc(void *, wl_output *, const char *) {}
const wl_output_listener kOutListener = {outGeometry, outMode, outDone, outScale, outName, outDesc};

void kbKeymap(void *data, wl_keyboard *, uint32_t format, int32_t fd, uint32_t size) {
    auto &a = *static_cast<App *>(data);
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    void *map = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    xkb_keymap *km = xkb_keymap_new_from_string(a.xkb, static_cast<const char *>(map), XKB_KEYMAP_FORMAT_TEXT_V1,
                                                XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (!km) return;
    if (a.xstate) xkb_state_unref(a.xstate);
    if (a.keymap) xkb_keymap_unref(a.keymap);
    a.keymap = km;
    a.xstate = xkb_state_new(km);
}
void kbEnter(void *, wl_keyboard *, uint32_t, wl_surface *, wl_array *) {}
void kbLeave(void *data, wl_keyboard *, uint32_t, wl_surface *) { static_cast<App *>(data)->repeatSym = 0; }

// One key's action. Returns true for keys that repeat while held.
bool keyAction(App &a, xkb_keysym_t sym) {
    wp::Settings &s = a.opt.s;
    auto change = [&](float &v, float d) {
        v += d;
        s.clamp();
        a.unsaved = true, a.dirty = true;
        a.status.clear();
        return true;
    };
    switch (sym) {
    case XKB_KEY_Left: return change(s.yaw, -5.f);
    case XKB_KEY_Right: return change(s.yaw, 5.f);
    case XKB_KEY_Up: return change(s.pitch, 3.f);
    case XKB_KEY_Down: return change(s.pitch, -3.f);
    case XKB_KEY_z: case XKB_KEY_Z: return change(s.roll, -2.f);
    case XKB_KEY_x: case XKB_KEY_X: return change(s.roll, 2.f);
    case XKB_KEY_minus: case XKB_KEY_KP_Subtract: return change(s.fov, -5.f);
    case XKB_KEY_equal: case XKB_KEY_plus: case XKB_KEY_KP_Add: return change(s.fov, 5.f);
    case XKB_KEY_j: case XKB_KEY_J: return change(s.lightAzimuth, -10.f);
    case XKB_KEY_l: case XKB_KEY_L: return change(s.lightAzimuth, 10.f);
    case XKB_KEY_i: case XKB_KEY_I: return change(s.lightElevation, 5.f);
    case XKB_KEY_k: case XKB_KEY_K: return change(s.lightElevation, -5.f);
    case XKB_KEY_c: case XKB_KEY_C: return change(s.contrast(a.opt.p.night), -0.05f);
    case XKB_KEY_v: case XKB_KEY_V: return change(s.contrast(a.opt.p.night), 0.05f);
    case XKB_KEY_space:
        s.seed = randomSeed();
        a.unsaved = true, a.dirty = true;
        a.status.clear();
        return false;
    case XKB_KEY_n: case XKB_KEY_N: a.opt.p.night = !a.opt.p.night, a.opt.modePinned = true, a.dirty = true; return false;
    case XKB_KEY_r: case XKB_KEY_R: {
        const uint64_t seed = s.seed;
        s = wp::Settings{};
        s.seed = seed;
        a.unsaved = true, a.dirty = true;
        a.status.clear();
        return false;
    }
    case XKB_KEY_w: case XKB_KEY_W: case XKB_KEY_Return: case XKB_KEY_KP_Enter: saveAndApply(a); return false;
    case XKB_KEY_h: case XKB_KEY_H: case XKB_KEY_question: a.overlay = !a.overlay, a.dirty = true; return false;
    case XKB_KEY_s: case XKB_KEY_S: exportAll(a); return false;
    case XKB_KEY_q: case XKB_KEY_Q: case XKB_KEY_Escape: a.running = false; return false;
    default: return false;
    }
}

void kbKey(void *data, wl_keyboard *, uint32_t, uint32_t, uint32_t key, uint32_t state) {
    auto &a = *static_cast<App *>(data);
    if (!a.xstate) return;
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(a.xstate, key + 8);
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (sym == a.repeatSym) a.repeatSym = 0;
        return;
    }
    if (keyAction(a, sym) && a.repeatRate > 0) {
        a.repeatSym = sym;
        a.nextRepeat = std::chrono::steady_clock::now() + std::chrono::milliseconds(a.repeatDelay);
    } else {
        a.repeatSym = 0;
    }
}
void kbMods(void *data, wl_keyboard *, uint32_t, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t group) {
    auto &a = *static_cast<App *>(data);
    if (a.xstate) xkb_state_update_mask(a.xstate, dep, lat, lock, 0, 0, group);
}
void kbRepeat(void *data, wl_keyboard *, int32_t rate, int32_t delay) {
    auto &a = *static_cast<App *>(data);
    a.repeatRate = rate, a.repeatDelay = delay;
}
const wl_keyboard_listener kKbListener = {kbKeymap, kbEnter, kbLeave, kbKey, kbMods, kbRepeat};

void seatCaps(void *data, wl_seat *seat, uint32_t caps) {
    auto &a = *static_cast<App *>(data);
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !a.kbd) {
        a.kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(a.kbd, &kKbListener, &a);
    }
}
void seatName(void *, wl_seat *, const char *) {}
const wl_seat_listener kSeatListener = {seatCaps, seatName};

void regGlobal(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    auto &a = *static_cast<App *>(data);
    if (!std::strcmp(iface, wl_compositor_interface.name)) {
        a.compVersion = std::min({version, 6u, uint32_t(wl_compositor_interface.version)});
        a.comp = static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, a.compVersion));
    } else if (!std::strcmp(iface, wl_shm_interface.name)) {
        a.shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
    } else if (!std::strcmp(iface, xdg_wm_base_interface.name)) {
        a.wm = static_cast<xdg_wm_base *>(wl_registry_bind(reg, name, &xdg_wm_base_interface, std::min(version, 4u)));
        xdg_wm_base_add_listener(a.wm, &kWmListener, &a);
    } else if (!std::strcmp(iface, wl_seat_interface.name) && !a.seat) {
        a.seat = static_cast<wl_seat *>(wl_registry_bind(reg, name, &wl_seat_interface, std::min(version, 5u)));  // v4: repeat_info
        wl_seat_add_listener(a.seat, &kSeatListener, &a);
    } else if (!std::strcmp(iface, wl_output_interface.name) && !a.output && version >= 2) {
        a.output = static_cast<wl_output *>(wl_registry_bind(reg, name, &wl_output_interface, std::min(version, 4u)));
        wl_output_add_listener(a.output, &kOutListener, &a);
    }
}
void regRemove(void *, wl_registry *, uint32_t) {}
const wl_registry_listener kRegListener = {regGlobal, regRemove};

int runWindow(Options opt) {
    App a;
    a.opt = std::move(opt);
    a.dpy = wl_display_connect(nullptr);
    if (!a.dpy) {
        std::fprintf(stderr, "no Wayland display (use --png/--svg/--apply to render without one)\n");
        return 1;
    }
    a.fonts = SkFontMgr_New_FontConfig(nullptr, SkFontScanner_Make_FreeType());
    if (a.fonts) {
        a.face = a.fonts->matchFamilyStyle("sans-serif", SkFontStyle::Normal());
        a.faceBold = a.fonts->matchFamilyStyle("sans-serif", SkFontStyle::Bold());
        if (!a.face) a.face = a.fonts->legacyMakeTypeface(nullptr, SkFontStyle::Normal());
    }
    a.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    a.reg = wl_display_get_registry(a.dpy);
    wl_registry_add_listener(a.reg, &kRegListener, &a);
    wl_display_roundtrip(a.dpy);
    if (!a.comp || !a.shm || !a.wm) {
        std::fprintf(stderr, "the compositor lacks wl_compositor, wl_shm or xdg_wm_base\n");
        return 1;
    }
    wl_display_roundtrip(a.dpy);  // seat capabilities, the output's mode and scale

    // A window of the monitor's shape, most of its size (the compositor may still choose).
    if (a.outputW > 0 && a.outputH > 0) {
        const float lw = float(a.outputW) / float(a.outputScale), lh = float(a.outputH) / float(a.outputScale);
        a.logicalW = int(lw * 0.7f), a.logicalH = int(lh * 0.7f);
    }

    a.surf = wl_compositor_create_surface(a.comp);
    wl_surface_add_listener(a.surf, &kSurfListener, &a);
    a.xsurf = xdg_wm_base_get_xdg_surface(a.wm, a.surf);
    xdg_surface_add_listener(a.xsurf, &kXsurfListener, &a);
    a.top = xdg_surface_get_toplevel(a.xsurf);
    xdg_toplevel_add_listener(a.top, &kTopListener, &a);
    xdg_toplevel_set_app_id(a.top, "stillwater-wallpaper-viewer");
    a.title();
    wl_surface_commit(a.surf);

    a.themeMtime = mtimeNs(themePath());
    a.settingsMtime = mtimeNs(wp::settingsPath());
    auto lastCheck = std::chrono::steady_clock::now();
    while (a.running) {
        // A held key repeats, but only once the last frame is out: a slow frame drops repeats
        // instead of queueing them.
        if (a.repeatSym && !a.dirty && std::chrono::steady_clock::now() >= a.nextRepeat) {
            keyAction(a, a.repeatSym);
            a.nextRepeat = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000 / std::max(1, a.repeatRate));
        }
        reapJobs(a);
        redraw(a);
        while (wl_display_prepare_read(a.dpy) != 0) wl_display_dispatch_pending(a.dpy);
        wl_display_flush(a.dpy);
        pollfd pfd{wl_display_get_fd(a.dpy), POLLIN, 0};
        int timeout = a.jobs.empty() ? 1000 : 200;
        if (a.repeatSym) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(a.nextRepeat - std::chrono::steady_clock::now()).count();
            timeout = std::min(timeout, int(std::clamp<int64_t>(left, 0, 1000)));
        }
        const int r = poll(&pfd, 1, timeout);
        if (r > 0 && (pfd.revents & POLLIN)) wl_display_read_events(a.dpy);
        else wl_display_cancel_read(a.dpy);
        if (r > 0 && (pfd.revents & (POLLERR | POLLHUP))) break;
        if (wl_display_dispatch_pending(a.dpy) < 0) break;

        const auto now = std::chrono::steady_clock::now();
        if (now - lastCheck >= std::chrono::seconds(1)) {
            lastCheck = now;
            const int64_t m = mtimeNs(themePath());
            if (m != a.themeMtime) {
                a.themeMtime = m;
                if (applyTheme(a.opt)) a.dirty = true;
            }
            // Someone else saved the wallpaper's settings (Settings, an editor): take them,
            // over any unsaved key changes. Our own saves land while a job runs: skip those.
            const int64_t sm = mtimeNs(wp::settingsPath());
            if (sm != a.settingsMtime && !a.busy(Job::Apply)) {
                a.settingsMtime = sm;
                if (wp::loadSettings(wp::settingsPath(), a.opt.s)) a.unsaved = false, a.dirty = true;
            }
        }
    }
    // A save still running finishes on its own (the wallpaper must not be left half-set).
    for (Buffer &b : a.bufs) destroyBuffer(b);
    if (a.top) xdg_toplevel_destroy(a.top);
    if (a.xsurf) xdg_surface_destroy(a.xsurf);
    if (a.surf) wl_surface_destroy(a.surf);
    if (a.xstate) xkb_state_unref(a.xstate);
    if (a.keymap) xkb_keymap_unref(a.keymap);
    if (a.xkb) xkb_context_unref(a.xkb);
    wl_display_disconnect(a.dpy);
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    Options o;
    wp::loadSettings(wp::settingsPath(), o.s);
    applyTheme(o);  // before the flags, so these pin over it
    if (!parseArgs(argc, argv, o)) {
        usage();
        return 2;
    }
    if (o.apply) {
        if (o.random) o.s.seed = randomSeed();
        const int w = o.outW > 0 ? o.outW : 2560, h = o.outH > 0 ? o.outH : 1600;
        return applyWallpaper(o, w, h, o.scale) ? 0 : 1;
    }
    if (!o.png.empty() || !o.svg.empty()) {
        const int w = o.outW > 0 ? o.outW : 2560, h = o.outH > 0 ? o.outH : 1600;
        const wp::Params p = params(o, w, h, o.scale);
        bool ok = true;
        if (!o.png.empty()) ok &= writePng(o.png, p);
        if (!o.svg.empty()) ok &= writeSvg(o.svg, p);
        if (!ok) std::fprintf(stderr, "could not write the output\n");
        return ok ? 0 : 1;
    }
    return runWindow(std::move(o));
}
