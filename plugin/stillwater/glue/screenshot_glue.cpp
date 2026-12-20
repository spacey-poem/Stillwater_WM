// The screenshot tool's place in the interface (ui/screenshot.hpp, the
// editor; ui/screenshot_menu.hpp, the button's menu): the captures, the
// files, the clipboard, text recognition, and the shell's asks.
//
//   capture   a window: host.surfaceCapture (its own content, no focused
//             window: the screen); the screen: host.outputCapture, answered
//             after the next frame by onOutputCaptured
//   save      $XDG_PICTURES_DIR/Screenshots/<app id | Desktop>/<time>.png
//   copy      the clipboard (the core's selection) and its history, source stillwater.screenshot
//             clipboard: data-control, no keyboard focus needed
//   ocr       tesseract <png> <out> --psm N, its exit read in
//             onProcessExit (policy/supervisor.cpp)
//
// It exists while the Skia bar does (the scratchpad's lifetime), and is the
// shell's screenshot tool while the shell gives the bar's input over:
// EVENT:SHELL_FLAG skia_screenshot 1. The shell's screenshot actions then
// come here as SHELL_SHOT window | screen | menu | recording <0|1> <0|1>;
// the menu's Screencast is the plugin's recorder (ui/screencast_glue.cpp).
//
//   msg plugin shot [window|screen|menu|save|copy|close|ocr|crop x y w h|
//                    rect x0 y0 x1 y1|text x y words]

#include "interface.hpp"
#include "util/account.hpp"

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/mman.h>
#include <unistd.h>

#ifdef MYSHELL_HAVE_SKIA
#include "ui/hero.hpp"
#include "ui/screencast.hpp"
#include "ui/scroll_capture.hpp"
#include "ui/screenshot.hpp"
#include "ui/screenshot_menu.hpp"
#include "ui/shot_render.hpp"
#include "ui/skia_gpu.hpp"
#include "ui/topbar.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPixmap.h"
#endif

namespace stillwater::iface {

namespace {
std::string runtimeBase() {
    const char *rt = std::getenv("XDG_RUNTIME_DIR");
    return std::string(rt && *rt ? rt : "/tmp") + "/myshell-shot-" + std::to_string(getpid());
}

std::string quoted(const std::string &s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}

}  // namespace

// ~/Pictures, or what xdg-user-dirs says (XDG_PICTURES_DIR="$HOME/..."). Also scroll_capture_glue.cpp's.
std::string picturesDir() {
    const stillwater::account::Paths acct = stillwater::account::current();
    const std::string h = acct.home.empty() ? "/tmp" : acct.home;
    std::ifstream in(acct.config + "/user-dirs.dirs");
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("XDG_PICTURES_DIR=", 0) != 0) continue;
        std::string v = line.substr(17);
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        if (v.rfind("$HOME", 0) == 0) v = h + v.substr(5);
        if (!v.empty() && v != h && v != h + "/") return v;
    }
    return h + "/Pictures";
}

namespace {

// ScreenshotManager::sanitizeFolderName: a client's app id is never trusted as a path component.
// Letters, digits (any UTF-8 byte past ASCII counts), '.', '-', '_' and spaces stay; runs of
// anything else become one '_'; '_', ' ' and '.' trimmed from both ends; at most 80 bytes.
std::string sanitizeFolderName(const std::string &raw) {
    std::string out;
    bool gap = false;
    for (unsigned char c : raw) {
        const bool keep = std::isalnum(c) || c >= 0x80 || c == '.' || c == '-' || c == '_' || c == ' ';
        if (keep) {
            out += char(c);
            gap = false;
        } else if (!gap && !out.empty()) {
            out += '_';
            gap = true;
        }
    }
    auto trim = [](char c) { return c == '_' || c == ' ' || c == '.'; };
    while (!out.empty() && trim(out.back())) out.pop_back();
    size_t from = 0;
    while (from < out.size() && trim(out[from])) ++from;
    out = out.substr(from);
    if (out.size() > 80) out.resize(80);
    return out;
}

std::string readFile(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return f ? std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()) : std::string();
}

bool writeFile(const std::string &path, const std::string &data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(data.data(), std::streamsize(data.size()));
    return bool(out);
}
}  // namespace

#ifdef MYSHELL_HAVE_SKIA

namespace {
// A capture's memfd as an image (ABGR8888 in DRM terms: R first in memory, premultiplied).
sk_sp<SkImage> imageOf(const ms_capture &cap) {
    if (cap.fd < 0 || cap.width == 0 || cap.height == 0 || cap.stride < cap.width * 4) return nullptr;
    const size_t len = size_t(cap.stride) * cap.height;
    void *p = ::mmap(nullptr, len, PROT_READ, MAP_PRIVATE, cap.fd, 0);
    if (p == MAP_FAILED) return nullptr;
    const SkImageInfo info = SkImageInfo::Make(int(cap.width), int(cap.height), kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    sk_sp<SkImage> img = SkImages::RasterFromPixmapCopy(SkPixmap(info, p, cap.stride));
    ::munmap(p, len);
    return img;
}
}  // namespace

void Interface::shotStart() {
    if (!gpu_) return;
    if (!shotEditor_) {
        shotEditor_ = new ui::ScreenshotEditor(host, *gpu_);
        shotEditor_->setHandler([this](const ui::ShotAction &a) { shotAction(a); });
    }
    if (!shotMenu_) {
        shotMenu_ = new ui::ScreenshotMenu(host, *gpu_);
        shotMenu_->setHandler([this](const std::string &what) {
            if (what == "screen") shotCaptureScreen();
            else if (what == "screencast") castOpen();
            else if (what == "scroll" && scrollCapUi_) scrollCapUi_->begin();
        });
    }
    if (!castOverlay_) {
        castOverlay_ = new ui::ScreencastOverlay(host, *gpu_);
        castOverlay_->setHandler([this](const ui::CastAction &a) {
            if (a.verb == "record") castRecord(a.region, a.audio);
            else if (a.verb == "stop") castStop();
        });
        if (castProcess_) castOverlay_->recording(castRegion_, castStart_);  // across a reload
    }
    if (!scrollCapUi_) {
        scrollCapUi_ = new ui::ScrollCaptureOverlay(host, *gpu_);
        scrollCapUi_->setHitTest([this](double x, double y) { return scrollCapWindowAt(x, y); });
        scrollCapUi_->setHandler([this](const ui::ScrollCapAction &a) {
            if (a.verb == "pick") scrollCapPick(a.x, a.y);
            else if (a.verb != "cancel") scrollCapUiAction(a.verb);
        });
    }
    castProbe();
    shotFlag_ = false;  // said again by skiaBarSync
}

void Interface::shotStop() {
    delete shotEditor_;
    shotEditor_ = nullptr;
    delete shotMenu_;
    shotMenu_ = nullptr;
    delete scrollCapUi_;
    scrollCapUi_ = nullptr;
    delete castOverlay_;  // a recording goes on (the core's); its frame and pill come back with the next
    castOverlay_ = nullptr;
    shotRequest_ = 0;
    if (shotFlag_) broadcast("EVENT:SHELL_FLAG skia_screenshot 0");
    shotFlag_ = false;
}

// From skiaBarSync: the flag, the screen and the theme.
void Interface::shotSync(const ui::PopoutFrame &frame, bool on) {
    const ui::Theme &theme = frame.theme;
    const double scale = frame.scale;
    const float windowRadius = frame.radius;
    on = on && shotEditor_;
    if (on != shotFlag_) {
        shotFlag_ = on;
        broadcast(std::string("EVENT:SHELL_FLAG skia_screenshot ") + (on ? "1" : "0"));
        if (!on) {
            if (shotEditor_) shotEditor_->close();
            if (shotMenu_) shotMenu_->close();
        }
    }
    // Its button: the pinned shortcut (the sidebar's "sc:" cell, the top bar's quick row).
    if (shotEditor_) {
        ui::ShotConfig c;
        c.theme = theme;
        c.x = world.output.rect.x, c.y = world.output.rect.y, c.w = world.output.rect.w, c.h = world.output.rect.h;
        c.scale = scale;
        c.z = heights_.zFor(3.f);  // over the popouts: a notice's height
        c.radius = windowRadius;
        shotEditor_->update(c);
    }
    if (castOverlay_) {
        ui::CastConfig cc;
        cc.theme = theme;
        cc.x = world.output.rect.x, cc.y = world.output.rect.y, cc.w = world.output.rect.w, cc.h = world.output.rect.h;
        cc.scale = scale;
        cc.z = heights_.zFor(3.f);
        cc.radius = windowRadius;
        castOverlay_->update(cc);
    }
    if (scrollCapUi_) {
        ui::ScrollCapConfig sc;
        sc.theme = theme;
        sc.x = world.output.rect.x, sc.y = world.output.rect.y, sc.w = world.output.rect.w, sc.h = world.output.rect.h;
        sc.scale = scale;
        sc.z = heights_.zFor(3.f);
        sc.radius = windowRadius;
        scrollCapUi_->update(sc);
    }
    if (shotMenu_) {
        ui::ShotMenuConfig mc;
        mc.frame() = frame;
        mc.castEnabled = castAvailable() && !castRecording();
        mc.scrollEnabled = host.hasWindowProbe();
        shotMenu_->update(mc);
        shotMenu_->setGlass(popoutGlass(theme, shotMenu_->box()));
    }
}

void Interface::shotCaptureWindow(uint64_t id) {
    if (!shotEditor_ || shotRequest_) return;
    const Window *w = nullptr;
    if (id) {
        auto it = world.windows.find(id);
        if (it != world.windows.end()) w = &it->second;
    } else {
        w = world.focused();
    }
    ms_capture cap{};
    if (!w || !w->mapped() || !host.surfaceCapture(w->surface, cap)) {
        shotCaptureScreen();  // nothing to picture: the whole screen, as the shell's did
        return;
    }
    sk_sp<SkImage> img = imageOf(cap);
    ::close(cap.fd);
    if (!img) {
        host.log(1, "screenshot: the window's capture could not be read");
        return;
    }
    if (shotMenu_) shotMenu_->close();
    shotAppId_ = w->appId;
    shotEditor_->open(std::move(img), cap.scale > 0 ? cap.scale : 1.0);
}

void Interface::shotCaptureScreen() {
    if (!shotEditor_ || shotRequest_) return;
    if (shotEditor_->isOpen()) shotEditor_->close();
    shotRequest_ = host.outputCapture(nullptr, false);
    if (!shotRequest_) host.log(1, "screenshot: this core can't capture the screen (output_capture)");
}

void Interface::onOutputCaptured(ms_handle request, const ms_capture *cap) {
    if (!cap || request != shotRequest_ || !shotEditor_) {
        if (request == shotRequest_) shotRequest_ = 0;
        if (cap && cap->fd >= 0) ::close(cap->fd);
        if (!cap && request) host.log(1, "screenshot: the screen capture failed");
        return;
    }
    shotRequest_ = 0;
    sk_sp<SkImage> img = imageOf(*cap);
    ::close(cap->fd);
    if (!img) return;
    shotAppId_.clear();
    shotEditor_->open(std::move(img), cap->scale > 0 ? cap->scale : 1.0);
}

void Interface::shotAction(const ui::ShotAction &a) {
    const std::string base = runtimeBase();
    if (a.verb == "save") {
        const std::string png = ui::shot::encodePng(a.image);
        std::string folder = shotAppId_.empty() ? "Desktop" : sanitizeFolderName(shotAppId_);
        if (folder.empty()) folder = "Unknown";
        const std::string dir = picturesDir() + "/Screenshots/" + folder;
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        char stamp[32];
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
        localtime_r(&now, &tm);
        std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &tm);
        std::string path = dir + "/" + stamp + ".png";
        for (int i = 1; std::filesystem::exists(path, ec); ++i) path = dir + "/" + stamp + "-" + std::to_string(i) + ".png";
        const bool ok = !png.empty() && writeFile(path, png);
        if (!ok) host.log(1, "screenshot: could not write " + path);
        if (ok) agentHandOver(path);  // another account's: into its own Pictures
        lastShotPath_ = ok ? path : std::string();
        const std::string home = stillwater::account::home();
        std::string shown = path;
        if (!home.empty() && shown.rfind(home, 0) == 0) shown = "~" + shown.substr(home.size());
        if (shotEditor_) shotEditor_->toast(ok ? "Saved to " + shown : "Could not save screenshot");
    } else if (a.verb == "copy") {
        // On the clipboard and into its history as the screenshot's (glue/clipboard_glue.cpp).
        const std::string png = ui::shot::encodePng(a.image);
        const bool ok = !png.empty();
        if (ok) clipboardCopy({{"image/png", png}}, "stillwater.screenshot");
        if (shotEditor_) {
            if (ok && a.close) shotEditor_->close();
            else shotEditor_->toast(ok ? "Image copied" : "Could not copy image");
        }
    } else if (a.verb == "copytext") {
        clipboardCopyText(a.text, "stillwater.screenshot");
    } else if (a.verb == "ocr") {
        if (shotOcr_) return;
        const std::string png = ui::shot::encodePng(a.image);
        if (png.empty() || !writeFile(base + "-ocr.png", png)) {
            if (shotEditor_) shotEditor_->ocrDone({}, "Could not prepare the image.");
            return;
        }
        shotOcr_ = host.processSpawn("exec tesseract " + quoted(base + "-ocr.png") + " " + quoted(base + "-ocr") + " --psm " + std::to_string(a.psm) +
                                         " 2> " + quoted(base + "-ocr.err"),
                                     "shot-ocr");
        if (!shotOcr_ && shotEditor_) shotEditor_->ocrDone({}, "Could not start tesseract.");
    } else if (a.verb == "stop") {
        scrollCapEditorAction("stop");
    } else if (a.verb == "closed") {
        scrollCapEditorAction("closed");
        shotAppId_.clear();
    }
}

bool Interface::shotProcessExit(ms_handle process, int32_t status) {
    if (!process || process != shotOcr_) return false;
    shotOcr_ = 0;
    const std::string base = runtimeBase();
    const std::string text = readFile(base + "-ocr.txt");
    std::string err = readFile(base + "-ocr.err");
    for (const char *f : {"-ocr.png", "-ocr.txt", "-ocr.err"}) std::remove((base + f).c_str());
    if (!shotEditor_ || !shotEditor_->isOpen()) return true;
    if (status == 127) err = "Tesseract is not installed (tesseract, tesseract-langpack-eng).";
    else if (status != 0) {
        // Its last line says why (a missing language pack, ...).
        while (!err.empty() && (err.back() == '\n' || err.back() == ' ')) err.pop_back();
        const size_t nl = err.rfind('\n');
        err = nl == std::string::npos ? err : err.substr(nl + 1);
        if (err.empty()) err = "Text recognition failed.";
    } else {
        err.clear();
    }
    shotEditor_->ocrDone(text, err);
    return true;
}

namespace {
ui::hero::Launch shotLaunch(const ui::BarView *bar, const std::string &key) {
    ui::hero::Launch l;
    ms_rect r;
    if (bar && !key.empty() && bar->targetRect(key, r)) l.origin = r, l.hasOrigin = true, l.originRadius = bar->targetRadius(key);
    return l;
}
}  // namespace

// SHELL_SHOT window [id] | screen | menu [key]. While a screencast records, the button
// (window) stops it.
void Interface::shotCommand(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string verb;
    in >> verb;
    if (!shotFlag_) return;
    if (verb == "window" && castRecording()) {
        castStop();
    } else if (verb == "window") {
        uint64_t id = 0;
        in >> id;
        shotCaptureWindow(id);
    } else if (verb == "screen") {
        shotCaptureScreen();
    } else if (verb == "menu") {
        std::string key;
        in >> key;
        if (key.empty()) key = !shotKey_.empty() ? shotKey_ : "square";
        if (shotMenu_) shotMenu_->toggle(shotLaunch(skiaBar_, key));
    }
}

bool Interface::shotPointer(double x, double y) {
    if (shotMenu_) shotMenu_->pointer(x, y);
    if (scrollCapUi_) {
        scrollCapUi_->pointer(x, y);
        if (scrollCapUi_->picking()) return true;  // picking covers everything
    }
    if (castOverlay_) {
        castOverlay_->pointer(x, y);
        if (castOverlay_->selecting()) return true;  // placing a region covers everything
    }
    if (!shotEditor_) return false;
    shotEditor_->pointer(x, y);
    return shotEditor_->isOpen();
}

bool Interface::shotButton(uint32_t button, bool pressed) {
    if (scrollCapUi_ && scrollCapUi_->button(button, pressed)) return true;
    // A click elsewhere stops a running capture (nothing saved); over the editor it's the editor's.
    if (!(shotEditor_ && shotEditor_->busy())) scrollCapButton(pressed);
    if (castOverlay_ && castOverlay_->button(button, pressed)) return true;
    if (shotEditor_ && shotEditor_->button(button, pressed)) return true;
    return shotMenu_ && shotMenu_->button(button, pressed);
}

bool Interface::shotAxis(double dy, int32_t v120y, uint32_t source) { return shotEditor_ && shotEditor_->axis(dy, v120y, source); }

bool Interface::shotKey(uint32_t sym, uint32_t mods) {
    if (scrollCapUi_ && scrollCapUi_->key(sym)) return true;
    if (castOverlay_ && castOverlay_->key(sym, mods)) return true;
    if (shotEditor_ && shotEditor_->key(sym, mods)) return true;
    return shotMenu_ && shotMenu_->key(sym);
}

void Interface::shotKeyUp(uint32_t sym) {
    if (shotEditor_) shotEditor_->keyUp(sym);
}

bool Interface::shotTimer(ms_handle t) {
    if (castTimer(t)) return true;
    if (scrollCapUi_ && scrollCapUi_->timer(t)) return true;
    if (castOverlay_ && castOverlay_->timer(t)) return true;
    if (shotEditor_ && shotEditor_->timer(t)) return true;
    return shotMenu_ && shotMenu_->timer(t);
}

bool Interface::shotSettled(ms_handle node) { return shotMenu_ && shotMenu_->settled(node); }

bool Interface::shotPaint(ms_handle node, const ms_canvas_target &t) {
    if (shotEditor_ && node == shotEditor_->canvas()) return shotEditor_->paint(t), true;
    if (shotMenu_ && node == shotMenu_->canvas()) return shotMenu_->paint(t), true;
    if (castOverlay_ && castOverlay_->owns(node)) return castOverlay_->paint(node, t), true;
    if (scrollCapUi_ && scrollCapUi_->owns(node)) return scrollCapUi_->paint(node, t), true;
    return false;
}

std::string Interface::shotMsg(std::string_view arg) {
    if (!shotEditor_) return "no screenshot tool (the Skia bar is off)";
    std::istringstream in{std::string(arg)};
    std::string verb;
    in >> verb;
    if (verb == "window") {
        uint64_t id = 0;
        in >> id;
        shotCaptureWindow(id);
        return shotRequest_ ? "screen capture asked (no window)" : shotEditor_->describe();
    }
    if (verb == "screen") {
        shotCaptureScreen();
        return shotRequest_ ? "screen capture asked: request " + std::to_string(shotRequest_) : "refused";
    }
    if (verb == "menu") {
        std::string key;
        in >> key;
        if (key.empty()) key = !shotKey_.empty() ? shotKey_ : "square";
        shotMenu_->toggle(shotLaunch(skiaBar_, key));
        const ms_rect b = shotMenu_->box();
        return shotMenu_->isOpen() ? "menu open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) : "menu closed";
    }
    if (verb == "save") {
        lastShotPath_.clear();
        shotEditor_->save();
        return lastShotPath_.empty() ? "not saved" : "saved " + lastShotPath_;
    }
    if (verb == "copy") return shotEditor_->copy(false), "copied";
    if (verb == "close") return shotEditor_->close(), "closed";
    if (verb == "ocr") return shotEditor_->runOcr(), "recognizing";
    if (verb == "crop") {
        int x = 0, y = 0, w = 0, h = 0;
        in >> x >> y >> w >> h;
        shotEditor_->setCrop(x, y, w, h);
    } else if (verb == "rect" || verb == "arrow" || verb == "pen") {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        in >> x0 >> y0 >> x1 >> y1;
        ui::shot::Annotation a;
        a.kind = verb == "rect" ? ui::shot::Kind::Rect : verb == "arrow" ? ui::shot::Kind::Arrow : ui::shot::Kind::Pen;
        a.width = 6;
        a.pts = {{x0, y0}, {x1, y1}};
        shotEditor_->addAnnotation(a);
    } else if (verb == "text") {
        float x = 0, y = 0;
        in >> x >> y;
        ui::shot::Annotation a;
        a.kind = ui::shot::Kind::Text;
        std::getline(in >> std::ws, a.text);
        a.size = 48;
        a.halo = ui::shot::haloFor(a.color);
        a.pts = {{x, y}};
        shotEditor_->addAnnotation(a);
    }
    return shotEditor_->describe();
}

#else  // no Skia

void Interface::shotStart() {}
void Interface::shotStop() {}
void Interface::shotSync(const ui::PopoutFrame &, bool) {}
void Interface::shotCaptureWindow(uint64_t) {}
void Interface::shotCaptureScreen() {}
void Interface::onOutputCaptured(ms_handle, const ms_capture *cap) {
    if (cap && cap->fd >= 0) ::close(cap->fd);
}
bool Interface::shotProcessExit(ms_handle, int32_t) { return false; }
void Interface::shotCommand(std::string_view) {}
bool Interface::shotPointer(double, double) { return false; }
bool Interface::shotButton(uint32_t, bool pressed) {
    scrollCapButton(pressed);
    return false;
}
bool Interface::shotAxis(double, int32_t, uint32_t) { return false; }
bool Interface::shotKey(uint32_t, uint32_t) { return false; }
void Interface::shotKeyUp(uint32_t) {}
bool Interface::shotTimer(ms_handle) { return false; }
bool Interface::shotSettled(ms_handle) { return false; }
bool Interface::shotPaint(ms_handle, const ms_canvas_target &) { return false; }
std::string Interface::shotMsg(std::string_view) {
    (void)sanitizeFolderName;
    (void)readFile;
    (void)writeFile;
    (void)runtimeBase;
    (void)quoted;
    return "built without Skia";
}

#endif

}  // namespace stillwater::iface
