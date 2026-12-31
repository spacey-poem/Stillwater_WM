// The screenshot tool's place in the interface (shell_ui/capture/screenshot.hpp, the
// editor; shell_ui/bar/shortcut_menu.hpp, the button's menu): the captures, the
// files, the clipboard, text recognition, and the shell's asks.
//
//   capture   a window: host.surfaceCapture (its own content, no focused
//             window: the screen); the screen: host.outputCapture, answered
//             after the next frame by onOutputCaptured
//   save      $XDG_PICTURES_DIR/Screenshots/<app id | Desktop>/<time>.png
//   copy      the clipboard (the core's selection) and its history, source stillwater.screenshot
//             clipboard: data-control, no keyboard focus needed
//   ocr       tesseract
//
// The last three are done by stillwater-capture, a program started for each (crates/capture/src/still.rs,
// glue/capture_program.hpp): it is handed the core's own picture file, the part wanted and what was drawn on
// it, and cuts, blends, encodes, saves or reads. Nothing here touches the picture but to show it.
//
// It exists while the Skia bar does (the scratchpad's lifetime), and is the
// shell's screenshot tool while the shell gives the bar's input over:
// EVENT:SHELL_FLAG skia_screenshot 1. The shell's screenshot actions then
// come here as SHELL_SHOT window | screen | menu | recording <0|1> <0|1>;
// the menu's Screencast is the plugin's recorder (ui/screencast_glue.cpp).
//
//   msg plugin shot [window|screen|menu|save|copy|close|ocr|crop x y w h|
//                    rect x0 y0 x1 y1|text x y words|middle press|release]

#include "interface.hpp"
#include "glue/capture_program.hpp"
#include "util/account.hpp"

#include <cstdlib>
#include <fcntl.h>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/base/hero.hpp"
#include "shell_ui/capture/screencast.hpp"
#include "shell_ui/capture/scroll_capture.hpp"
#include "shell_ui/capture/screenshot.hpp"
#include "shell_ui/bar/shortcut_menu.hpp"
#include "shell_ui/capture/shot_render.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/topbar.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#endif

namespace stillwater::iface {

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

// Now, as captures' files are named. Also scroll_capture_glue.cpp's and screencast_glue.cpp's.
std::string timeStamp() {
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &tm);
    return stamp;
}

// A folder for the capture's program to put a file in, made if need be. Also scroll_capture_glue.cpp's.
capture::Fd openFolder(const std::string &dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return capture::Fd(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
}

#ifdef MYSHELL_HAVE_SKIA

void Interface::shotStart() {
    if (!gpu_) return;
    if (!shotEditor_) {
        shotEditor_ = new ui::ScreenshotEditor(host, *gpu_);
        shotEditor_->setHandler([this](const ui::ShotAction &a) { shotAction(a); });
    }
    if (!shotMenu_) {
        shotMenu_ = new ui::ShortcutMenu(host, *gpu_);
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
        ui::ShortcutMenuConfig mc;
        mc.frame() = frame;
        mc.rows = {{"screen", "screenshot_monitor", "Screenshot"},
                   {"screencast", "screen_record", "Screencast", castAvailable() && !castRecording()},
                   {"scroll", "swipe_vertical", "Scrolling capture", host.hasWindowProbe()}};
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
    auto picture = std::make_shared<capture::Picture>(capture::mapped(cap));
    if (!*picture) {
        host.log(1, "screenshot: the window's capture could not be read");
        return;
    }
    if (shotMenu_) shotMenu_->close();
    shotAppId_ = w->appId;
    shotSource_ = picture;
    shotEditor_->open(capture::imageOf(*picture), cap.scale > 0 ? cap.scale : 1.0);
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
    auto picture = std::make_shared<capture::Picture>(capture::mapped(*cap));
    if (!*picture) return;
    shotAppId_.clear();
    shotSource_ = picture;
    shotEditor_->open(capture::imageOf(*picture), cap->scale > 0 ? cap->scale : 1.0);
}

void Interface::shotAction(const ui::ShotAction &a) {
    if (a.verb == "copytext") {
        clipboard_.copyText(a.text, "stillwater.screenshot");
        return;
    }
    if (a.verb == "stop") {
        scrollCapEditorAction("stop");
        return;
    }
    if (a.verb == "closed") {
        scrollCapEditorAction("closed");
        shotAppId_.clear();
        shotSource_.reset();
        return;
    }
    if (!shotSource_) return;
    // The picture, the part of it, and what was drawn over it (still.rs: PICTURE).
    const std::shared_ptr<capture::Picture> source = shotSource_;
    std::ostringstream picture;
    const auto box = [&](const SkIRect &r) { picture << ' ' << r.x() << ' ' << r.y() << ' ' << r.width() << ' ' << r.height(); };
    picture << ' ' << source->w << ' ' << source->h << ' ' << source->stride;
    box(a.crop);
    capture::Fd layer;
    if (SkPixmap pm; a.layer && a.layer->peekPixels(&pm) && pm.rowBytes() == size_t(pm.width()) * 4) layer = capture::fileOf(pm.addr(), pm.computeByteSize());
    if (a.layer && !layer) {
        if (shotEditor_) shotEditor_->toast("Out of memory");  // never without what was drawn: it may cover something
        return;
    }
    box(layer ? a.layerAt : SkIRect::MakeEmpty());
    const auto failed = [this](const std::string &what, const capture::Heard &h) { host.log(1, "screenshot: " + what + ": " + capture::plain(h.line)); };
    if (a.verb == "save") {
        const std::string dir = picturesDir() + "/Screenshots";
        const capture::Fd folder = openFolder(dir);
        const std::string line = "save " + timeStamp() + " 0" + picture.str() + " " + (shotAppId_.empty() ? "Desktop" : capture::plain(shotAppId_));
        const auto done = [this, dir, failed](capture::Heard &h) {
            const std::string path = capture::savedIn(dir, h);
            const bool ok = !path.empty();
            if (!ok) failed("not saved", h);
            if (ok) agentHandOver(path);  // another account's: into its own Pictures
            lastShotPath_ = path;
            const std::string home = stillwater::account::home();
            std::string shown = path;
            if (!home.empty() && shown.rfind(home, 0) == 0) shown = "~" + shown.substr(home.size());
            if (shotEditor_) shotEditor_->toast(ok ? "Saved to " + shown : "Could not save screenshot");
        };
        if (layer) captureJob(line, {source->file->fd, layer.fd, folder.fd}, done);
        else captureJob(line, {source->file->fd, folder.fd}, done);
    } else if (a.verb == "copy") {
        // On the clipboard and into its history as the screenshot's (parts/clipboard_part.cpp).
        const auto done = [this, source, close = a.close, failed](capture::Heard &h) {
            const std::string png = h.what == capture::Heard::Line && h.line == "copied" ? capture::bytesOf(h.files[0], size_t(1) << 30) : std::string();
            const bool ok = !png.empty();
            if (ok) clipboard_.copy({{"image/png", png}}, "stillwater.screenshot");
            else failed("not copied", h);
            if (!shotEditor_ || shotSource_ != source) return;  // it shows another by now
            if (ok && close) shotEditor_->close();
            else shotEditor_->toast(ok ? "Image copied" : "Could not copy image");
        };
        if (layer) captureJob("copy" + picture.str(), {source->file->fd, layer.fd}, done);
        else captureJob("copy" + picture.str(), {source->file->fd}, done);
    } else if (a.verb == "ocr") {
        if (shotOcr_) return;
        shotOcr_ = true;
        std::ostringstream line;
        line.imbue(std::locale::classic());
        line << "ocr " << a.scale << picture.str();
        captureJob(line.str(), {source->file->fd}, [this, source](capture::Heard &h) {
            shotOcr_ = false;
            const bool ok = h.what == capture::Heard::Line && h.line == "text";
            if (!shotEditor_ || !shotEditor_->isOpen()) return;
            if (shotSource_ != source) return shotEditor_->ocrDone({}, "The picture changed.");
            std::string why = ok ? std::string() : capture::plain(h.line);
            if (why.rfind("failed ", 0) == 0) why = why.substr(7);
            shotEditor_->ocrDone(ok ? capture::bytesOf(h.files[0], 4u << 20) : std::string(), why);
        });
    }
}

namespace {
ui::hero::Launch shotLaunch(const ui::BarView *bar, const std::string &key) {
    return bar ? bar->launch(key) : ui::hero::Launch{};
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
        if (key.empty()) key = !shotKey_.empty() ? shotKey_ : overflowKey();
        if (shotMenu_) shotMenu_->toggle(shotLaunch(skiaBar_, key));
    }
}

// A finger came down on something of ours: whether it takes hold of it at once, or scrolls (and drags once held).
bool Interface::onTouch() {
    if (shotEditor_ && shotEditor_->isOpen()) return true;  // it is drawn in
    float x = 0, y = 0;
    if (split_.hover || gripEdges() || decorationAt(x, y)) return true;
    const ui::kit::Ui *ui = ui::kit::Ui::pointed();
    return ui && ui->grabs();
}

bool Interface::shotPointer(double x, double y) {
    if (shotMenu_) shotMenu_->pointer(x, y);
    osk_.menuPointer(x, y);
    if (rotationMenu_) rotationMenu_->pointer(x, y);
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
    return (shotMenu_ && shotMenu_->button(button, pressed)) || osk_.menuButton(button, pressed) || (rotationMenu_ && rotationMenu_->button(button, pressed));
}

bool Interface::shotAxis(double dx, double dy, int32_t v120x, int32_t v120y, uint32_t source) {
    return shotEditor_ && shotEditor_->axis(dx, dy, v120x, v120y, source);
}

bool Interface::shotPinch(const ms_gesture &g) {
    return shotEditor_ && shotEditor_->pinch(g.phase, g.scale, g.dx, g.dy);
}

bool Interface::shotKey(uint32_t sym, uint32_t mods) {
    if (scrollCapUi_ && scrollCapUi_->key(sym)) return true;
    if (castOverlay_ && castOverlay_->key(sym, mods)) return true;
    if (shotEditor_ && shotEditor_->key(sym, mods)) return true;
    return (shotMenu_ && shotMenu_->key(sym)) || osk_.menuKey(sym) || (rotationMenu_ && rotationMenu_->key(sym));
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

bool Interface::shotMenuOpen() const { return shotMenu_ && shotMenu_->isOpen(); }
bool Interface::shotSettled(ms_handle node) { return osk_.settled(node) || (rotationMenu_ && rotationMenu_->settled(node)) || (shotMenu_ && shotMenu_->settled(node)); }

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
        if (key.empty()) key = !shotKey_.empty() ? shotKey_ : overflowKey();
        shotMenu_->toggle(shotLaunch(skiaBar_, key));
        const ms_rect b = shotMenu_->box();
        return shotMenu_->isOpen() ? "menu open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) : "menu closed";
    }
    if (verb == "save") {
        lastShotPath_.clear();
        shotEditor_->save();
        captureWait(5000);  // (tests only)
        return lastShotPath_.empty() ? "not saved" : "saved " + lastShotPath_;
    }
    if (verb == "copy") return shotEditor_->copy(false), captureWait(5000), "copied";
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
    } else if (verb == "middle") {
        // The middle button where the pointer is (msg pointer has none).
        std::string what;
        in >> what;
        shotEditor_->button(0x112, what != "release");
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
void Interface::shotCommand(std::string_view) {}
bool Interface::shotPointer(double, double) { return false; }
bool Interface::onTouch() { return false; }
bool Interface::shotButton(uint32_t, bool pressed) {
    scrollCapButton(pressed);
    return false;
}
bool Interface::shotAxis(double, double, int32_t, int32_t, uint32_t) { return false; }
bool Interface::shotPinch(const ms_gesture &) { return false; }
bool Interface::shotKey(uint32_t, uint32_t) { return false; }
void Interface::shotKeyUp(uint32_t) {}
bool Interface::shotTimer(ms_handle) { return false; }
bool Interface::shotSettled(ms_handle) { return false; }
bool Interface::shotPaint(ms_handle, const ms_canvas_target &) { return false; }
std::string Interface::shotMsg(std::string_view) {
    return "built without Skia";
}

#endif

}  // namespace stillwater::iface
