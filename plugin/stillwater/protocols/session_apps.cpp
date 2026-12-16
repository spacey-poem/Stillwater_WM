// The session's own apps (docs/plugins.md "Apps: in the app list"): the enabled plugin packages'
// apps, listed with the installed ones while this session runs and nowhere else.
//
//   the list   util/session_apps.hpp, replaced when the plugins' contributions change: the app list
//              (services/apps.hpp: the start panel, the dock, the palette) and the icon lookup
//              (util/icons.hpp: window icons, the taskbar) read it in this process. No .desktop
//              file is written, so GNOME or any other desktop on the account never lists them.
//   icons      an app's assets/ picture as it is; a glyph drawn once as a PNG tile in
//              $XDG_RUNTIME_DIR/stillwater/app-icons (gone at logout, in no icon theme's path)
//   launching  through ext::Host::startApp, as its bar button does (the morph from the button)
//   clients    zmyshell_apps_v1 (protocols/myshell-apps-v1.xml): this session's other processes
//              (Files' "Open with", a launcher) get the list, its changes and a launch request

#include "interface.hpp"

#include "util/session_apps.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "ui/kit/palette.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkRRect.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/core/SkTextBlob.h"
#include "include/encode/SkPngEncoder.h"
#endif

#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>

namespace stillwater::iface {

namespace {

enum : uint32_t { kReqDestroy = 0, kReqLaunch };
enum : uint32_t { kEvApp = 0, kEvRemoved, kEvDone };

std::string shq(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

bool isFile(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string iconDir() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return rt && *rt ? std::string(rt) + "/stillwater/app-icons" : std::string();
}

}  // namespace

// An app's icon file: its assets/ picture, else its glyph on a tile in the theme's colours (drawn
// once per app, glyph and palette). "" when there is none to give.
std::string Interface::sessionAppIcon(const ext::AppInfo &a) {
    if (a.icon.rfind("assets/", 0) == 0) {
        const std::string p = a.packageDir + "/" + a.icon;
        return isFile(p) ? p : std::string();
    }
#ifdef MYSHELL_HAVE_SKIA
    if (a.icon.empty()) return {};
    const std::string dir = iconDir();
    if (dir.empty()) return {};
    ui::Theme t;
    ui::loadTheme(t);
    const ui::kit::Palette P = ui::kit::Palette::from(t);
    auto hex = [](const ui::Rgba &c) {
        char b[16];
        std::snprintf(b, sizeof b, "%02x%02x%02x", int(c.r * 255), int(c.g * 255), int(c.b * 255));
        return std::string(b);
    };
    const std::string path = dir + "/sw." + a.package + "." + a.app + "-" + a.icon + "-" + hex(P.primaryContainer) + ".png";
    // Drawn already (by an earlier version, before a reload): no GPU needed, and no gap without one.
    if (isFile(path)) return path;
    if (!gpu_) {  // no drawing yet (early in the start): extPoll asks again once there is
        appsIconPending_ = true;
        return {};
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    constexpr int kSize = 128;
    sk_sp<SkSurface> s = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(kSize, kSize));
    if (!s) return {};
    SkCanvas *c = s->getCanvas();
    c->clear(SK_ColorTRANSPARENT);
    auto col = [](const ui::Rgba &v) { return SkColor4f{v.r, v.g, v.b, v.a}; };
    SkPaint tile;
    tile.setAntiAlias(true);
    tile.setColor4f(col(P.primaryContainer));
    c->drawRRect(SkRRect::MakeRectXY(SkRect::MakeWH(kSize, kSize), kSize * 0.25f, kSize * 0.25f), tile);
    SkFont font(gpu_->icons(1.f, 400.f), kSize * 0.56f);
    font.setEdging(SkFont::Edging::kAntiAlias);
    sk_sp<SkTextBlob> blob = gpu_->icon(a.icon, font);
    if (!blob) return {};
    float dy = kSize * 0.28f;
    if (sk_sp<SkTextBlob> ref = gpu_->icon("circle", font)) dy = -ref->bounds().centerY();
    const SkRect b = blob->bounds();
    SkPaint g;
    g.setAntiAlias(true);
    g.setColor4f(col(P.colorOnPrimaryContainer));
    c->drawTextBlob(blob, kSize / 2.f - b.centerX(), kSize / 2.f + dy, g);
    SkPixmap px;
    if (!s->peekPixels(&px)) return {};
    const std::string tmp = path + ".tmp";
    {
        SkFILEWStream out(tmp.c_str());
        if (!out.isValid() || !SkPngEncoder::Encode(&out, px, {})) return {};
    }
    std::filesystem::rename(tmp, path, ec);
    return ec ? std::string() : path;
#else
    return {};
#endif
}

void Interface::sessionAppsSync() {
    std::vector<SessionApp> list;
    appsIconPending_ = false;
    if (ext_) {
        const char *bin = std::getenv("STILLWATER_APP_BIN");
        const std::string app = bin && *bin ? bin : "stillwater-app";
        for (const ext::AppInfo &a : ext_->apps()) {
            SessionApp s;
            s.id = "sw." + a.package + "." + a.app;
            s.package = a.package;
            s.app = a.app;
            s.name = a.title;
            s.comment = a.description;
            s.icon = sessionAppIcon(a);
            s.exec = "exec " + shq(app) + " " + shq(a.package) + " " + shq(a.app);
            list.push_back(std::move(s));
        }
    }
    setSessionApps(list);
    // The clients: what's new or changed, what went, then done.
    if (appsObjs_.empty()) {
        appsSent_ = std::move(list);
        return;
    }
    bool any = false;
    for (const SessionApp &old : appsSent_) {
        bool kept = false;
        for (const SessionApp &now : list) kept |= now.id == old.id;
        if (!kept) {
            for (ms_handle o : appsObjs_) host.send(o, kEvRemoved, {arg::s(old.id)});
            any = true;
        }
    }
    for (const SessionApp &now : list) {
        bool same = false;
        for (const SessionApp &old : appsSent_)
            same |= old.id == now.id && old.name == now.name && old.comment == now.comment && old.icon == now.icon;
        if (same) continue;
        for (ms_handle o : appsObjs_) host.send(o, kEvApp, {arg::s(now.id), arg::s(now.name), arg::s(now.comment), arg::s(now.icon)});
        any = true;
    }
    if (any)
        for (ms_handle o : appsObjs_) host.send(o, kEvDone, {});
    appsSent_ = std::move(list);
}

void Interface::sessionAppsBound(ms_handle obj) {
    appsObjs_.insert(obj);
    for (const SessionApp &a : sessionApps()) host.send(obj, kEvApp, {arg::s(a.id), arg::s(a.name), arg::s(a.comment), arg::s(a.icon)});
    host.send(obj, kEvDone, {});
}

void Interface::sessionAppsGone(ms_handle obj) { appsObjs_.erase(obj); }

void Interface::sessionAppsRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    if (opcode != kReqLaunch) return;
    SessionApp s;
    if (!findSessionApp(std::string(a.s(0)), s) || !ext_) return;
    std::vector<std::string> args;
    const std::string all(a.s(1));
    size_t at = 0;
    while (at < all.size() && args.size() < 64) {
        const size_t nl = all.find('\n', at);
        const std::string one = all.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        if (!one.empty()) args.push_back(one);
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    if (const std::string why = ext_->startApp(s.package, s.app, args); !why.empty()) host.warn("myshell-apps launch " + s.id + ": " + why);
    else host.info("myshell-apps launch " + s.id);
}

}  // namespace stillwater::iface
