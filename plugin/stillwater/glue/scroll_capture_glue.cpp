// Scroll capture: the whole of the scrolling area under a point of a window, down (a tall
// picture), sideways (a wide one) or both. What to do and what the pictures show is worked out by a program
// of its own, stillwater-capture (crates/capture, Rust), started for each capture and gone with it: whatever a
// window shows, it can end that program and nothing here. This side has what only the interface can do: the
// window's pixels, its clients' damage and a scroll that doesn't move the pointer (ms_host.window_read /
// window_damage / window_scroll), the picker, the editor, the file saved.
//
// They talk over a socket pair (the program's standard input), a line of text a packet, pictures as
// files in memory beside it: crates/capture/src/wire.rs has the words. It asks (`scroll`, `damage`, `picture`), one
// thing at a time, and is answered; `view` is what is stitched so far, `done` the end. What it says is checked
// here as a stranger's would be: it can only scroll the window the person chose, and the pictures it
// gives are files that can't shrink (sealed), so they can be read where they are.
//
// msg plugin scrollcap <window id|focused|app:ID> <x> <y> [cap px] [here]   (x, y: window-local logical px;
//   here: from where it is, not the start; `top`, the old default's opposite, is taken and ignored)
// msg plugin scrollcap status|cancel
// msg plugin scrollcap ui [pick]   the overlay's state; pick opens the picker (the screenshot menu's third row)
// Out (msg): $XDG_PICTURES_DIR/Screenshots/scroll-<time>.png and a .json beside it
// (the area, each step's shift, the sticky bands, the live regions).
// Out (the picker): the screenshot editor, opened at once over the screen with its tools off; the
// picture grows in it as the steps come, and the tools come on when it ends. Nothing is saved but
// what the person saves. Covering the screen keeps the real pointer off the window (no hover in the
// pictures); the scrolls' own pointer leaves the window before each picture is read.
// STILLWATER_SCROLLCAP_DEBUG=DIR: every picture measured as DIR/pic-NNN.png, and what was made of it in the log.

#include "interface.hpp"

#include "glue/capture_program.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/capture/screenshot.hpp"
#include "shell_ui/capture/scroll_capture.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <utility>

namespace stillwater::iface {

std::string picturesDir();  // screenshot_glue.cpp
std::string timeStamp();    // likewise
capture::Fd openFolder(const std::string &dir);
using capture::Fd, capture::Picture, capture::plain;

namespace {
constexpr uint32_t kLiftMs = 150;
constexpr uint32_t kCheckMs = 500;
constexpr uint64_t kSilentMs = 20000;  // it owes a word this long: it hangs
constexpr uint64_t kStopMs = 10000, kCancelMs = 3000;  // told to end: this long for its last word, whatever else it says
constexpr int kUnloadMs = 500;         // a reload waits this long for the way back
constexpr int kDefaultCap = 30000;     // rows of the tall picture
constexpr int kMaxCap = 200000;
constexpr double kMaxScroll = 1e6;          // logical px
// A scroll is one delta, then a rest of kLiftMs and the focus goes back, with no axis_stop (a stop is a
// fling). One, not a stream: a client sends each to what is under the point by then, so that a list
// coming under it on the way would take the rest.

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

const char *debugDir() {
    const char *d = std::getenv("STILLWATER_SCROLLCAP_DEBUG");
    return d && *d ? d : nullptr;
}

std::string sentence(std::string s) {
    if (!s.empty()) s[0] = char(std::toupper((unsigned char)s[0]));
    return s;
}

}  // namespace

struct ScrollCapture {
    uint64_t win = 0;
    double x = 0, y = 0;  // where the person pointed (window-local logical px)
    double scale = 1;     // picture px per logical px
    int cap = kDefaultCap;
    bool ui = false;      // started from the picker: the picture goes to the screenshot editor
    Fd sock;              // the program's
    pid_t pid = -1;
    ms_handle watch = 0, timer = 0;
    uint64_t heard = 0;   // ms: its last word, or our last answer; once told to end, when that was
    bool scrolling = false;  // a scroll of its is under way: it's told once the fingers are off
    bool stopping = false;   // told to end: `why` is ours, and only `done` counts
    bool told = false;       // ...and the person has been told (nothing is kept)
    std::string why;
    std::string status = "starting";
    std::vector<uint8_t> px;  // the window's last picture
    int w = 0, h = 0;
    Picture view;     // what is stitched so far
    std::shared_ptr<Fd> viewFile;  // its file (it grows)
    bool tiles = false;
};

void Interface::ScrollCaptureFree::operator()(ScrollCapture *c) const { delete c; }

// A movement of (dx, dy) logical px now, then the lift on the timer. One not lifted yet is taken over (its
// gesture goes on). `then`: a second movement after the lift (the way back: sideways, then down; one
// axis to a gesture).
bool Interface::scrollCapMove(uint64_t win, double x, double y, double dxLogical, double dyLogical, double thenDx, double thenDy) {
    if (scrollCapRestoreTimer_) host.timerCancel(scrollCapRestoreTimer_), scrollCapRestoreTimer_ = 0;
    if (!scrollCapStreamDone_ && win != scrollCapRestoreWin_) scrollCapLift();
    scrollCapThen_ = {thenDx, thenDy};
    scrollCapRestoreWin_ = win, scrollCapRestoreX_ = x, scrollCapRestoreY_ = y;
    scrollCapStreamDone_ = 0;
    if (!host.windowScroll(win, x, y, dxLogical, dyLogical, false, true)) {
        scrollCapStreamDone_ = nowMs();
        return false;
    }
    scrollCapRestoreTimer_ = host.timerStart(kLiftMs, false);
    return true;
}

// The gesture ends: the window gives the pointer focus back. No axis_stop: Chrome flings on any stop,
// however still the fingers were (its speed guess skips the rest), as a lifted touchpad would.
void Interface::scrollCapLift() {
    if (scrollCapRestoreTimer_) host.timerCancel(scrollCapRestoreTimer_), scrollCapRestoreTimer_ = 0;
    scrollCapThen_ = {0, 0};
    if (!scrollCapStreamDone_ && scrollCapRestoreWin_ && world.windows.count(scrollCapRestoreWin_))
        host.windowScroll(scrollCapRestoreWin_, scrollCapRestoreX_, scrollCapRestoreY_, 0, 0, false);
    scrollCapStreamDone_ = nowMs();
}

// The capture is over: what it has is saved, or goes to the editor, or the person is told why there is nothing.
// `backX`, `backY`: the scroll at (x, y) that takes the window back to where the person had it.
void Interface::scrollCapEnd(const std::string &why, bool keep, double x, double y, double backX, double backY, const Fd &json) {
    if (!scrollCap_) return;
    ScrollCapture &c = *scrollCap_;
    if (c.timer) host.timerCancel(c.timer);
    host.fdUnwatch(c.watch);
    c.sock.reset();  // it ends with this, if it hasn't
    if (c.pid > 0) captureGone_.push_back({c.pid, nowMs()});
    captureReap();
    host.windowDamageStop(c.win);
    // Back sideways, then down, each a movement with a pause before the lift (no fling).
    if (!world.windows.count(c.win) || (std::abs(backX) < 0.5 && std::abs(backY) < 0.5)) scrollCapLift();
    else if (std::abs(backX) >= 0.5) scrollCapMove(c.win, x, y, backX, 0, 0, backY);
    else scrollCapMove(c.win, x, y, 0, backY);
    if (!c.told) scrollCapResult(why, keep && c.view, json);
    if (!scrollCapSaving_) host.info("scroll capture: " + scrollCapLast_);
    scrollCap_.reset();
}

// Where the picture goes, and what is said about it.
void Interface::scrollCapResult(const std::string &why, bool have, const Fd &json) {
    ScrollCapture &c = *scrollCap_;
    const Picture &p = c.view;
    const std::string size = std::to_string(p.w) + " \xC3\x97 " + std::to_string(p.h) + " px";
    const bool lost = why.rfind("lost track", 0) == 0;
#ifdef MYSHELL_HAVE_SKIA
    if (std::exchange(c.ui, false)) {  // (the editor's close below isn't a cancel)
        const bool busy = shotEditor_ && shotEditor_->busy();
        if (!have) {
            // The editor goes, and the picker's pill says why.
            if (busy) shotEditor_->close();
            if (scrollCapUi_ && !c.told) scrollCapUi_->done(false, sentence(why));
            scrollCapLast_ = why;
            return;
        }
        if (busy) {
            shotSource_ = std::make_shared<Picture>(p);  // what the editor saves and copies is this
            shotEditor_->setImage(capture::imageOf(p));
            shotEditor_->ready(size + (why == "the end" ? ", to the end" : why == "the cap" ? " (the size limit)" : lost ? " (the page changed as it scrolled)" : ""));
        }
        scrollCapLast_ = "in the editor (" + std::to_string(p.w) + "x" + std::to_string(p.h) + ", " + why + ")";
        return;
    }
#endif
    const auto tell = [this](bool saved, const std::string &said) {
#ifdef MYSHELL_HAVE_SKIA
        if (scrollCapUi_) scrollCapUi_->done(saved, said);
#else
        (void)saved, (void)said;
#endif
    };
    scrollCapLast_ = why;
    if (!have) return tell(false, sentence(why));
    const std::string dir = picturesDir() + "/Screenshots";
    const Fd folder = openFolder(dir);
    std::string line = "save scroll-" + timeStamp() + (json ? " 1 " : " 0 ") + std::to_string(p.w) + " " + std::to_string(p.h) + " " + std::to_string(p.stride) + " 0 0 0 0 0 0 0 0";
    const std::string end = why == "the cap" ? " (the size limit)" : lost ? " (the page changed)" : "";
    const auto done = [=, this, was = std::to_string(p.w) + "x" + std::to_string(p.h)](capture::Heard &h) {
        scrollCapSaving_ = false;
        scrollCapPath_ = capture::savedIn(dir, h);
        const bool saved = !scrollCapPath_.empty();
        scrollCapLast_ = saved ? "saved " + scrollCapPath_ + " (" + was + ", " + why + ")" : "couldn't save the picture: " + plain(h.line);
        host.info("scroll capture: " + scrollCapLast_);
        tell(saved, saved ? "Saved " + size + end : "Couldn't save the picture");
    };
    scrollCapSaving_ = true;
    if (json) captureJob(line, {p.file->fd, folder.fd, json.fd}, done);
    else captureJob(line, {p.file->fd, folder.fd}, done);
}

// Ends it from here: the program is told, and its `done` brings the picture and the way back. With nothing to
// keep, the person sees it end at once.
void Interface::scrollCapFinish(const std::string &why, bool keep) {
    if (!scrollCap_ || scrollCap_->stopping) return;
    ScrollCapture &c = *scrollCap_;
    c.stopping = true, c.scrolling = false;
    c.why = why;
    if (!keep) {
        c.told = true;
#ifdef MYSHELL_HAVE_SKIA
        if (std::exchange(c.ui, false)) {
            if (shotEditor_ && shotEditor_->busy()) shotEditor_->close();
        } else if (scrollCapUi_) {
            scrollCapUi_->done(false, sentence(why));
        }
#endif
        scrollCapLast_ = why;
    }
    c.heard = nowMs();
    if (!scrollCapSay(std::string("stop ") + (keep ? "1 " : "0 ") + why)) scrollCapEnd(why, keep, 0, 0, 0, 0, {});
}

// A packet to the program. False: it's gone (or doesn't read).
bool Interface::scrollCapSay(const std::string &line, int file) {
    ScrollCapture &c = *scrollCap_;
    if (!c.stopping) c.heard = nowMs();
    return file < 0 ? capture::say(c.sock, line) : capture::say(c.sock, line, {file});
}

// The program is gone, hangs, or says what it shouldn't: what it had stitched by then is kept.
void Interface::scrollCapBroke(const std::string &what) {
    host.warn("scroll capture: " + what);
    ScrollCapture &c = *scrollCap_;
    const std::string why = c.stopping ? c.why : std::string("the capture's program failed");
    scrollCapEnd(why, true, 0, 0, 0, 0, {});
}

bool Interface::scrollCapFdReady(ms_handle watch) {
    if (!scrollCap_ || !watch || watch != scrollCap_->watch) return false;
    // A few at a time: more bring us here again.
    for (int i = 0; i < 16 && scrollCap_ && scrollCap_->watch == watch; ++i)
        if (!scrollCapHear()) break;
    return true;
}

// One packet from the program. False: none there, or it is over.
bool Interface::scrollCapHear() {
    ScrollCapture &c = *scrollCap_;
    capture::Heard heard = capture::hear(c.sock);
    if (heard.what == capture::Heard::None) return false;
    if (heard.what == capture::Heard::Gone) return scrollCapBroke("its program ended by itself"), false;
    if (heard.what == capture::Heard::TooLong) return scrollCapBroke("a packet too long"), false;
    const std::string &line = heard.line;
    Fd *files = heard.files;
    if (!c.stopping) c.heard = nowMs();

    const size_t sp = line.find(' ');
    const std::string what = line.substr(0, sp), rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
    std::istringstream in(rest);
    in.imbue(std::locale::classic());
    const auto nonsense = [&] { return scrollCapBroke("its program said \"" + plain(line) + "\""), false; };
    if (what == "done") {
        int keep = 0, tiles = 0;
        long long w = 0, h = 0, stride = 0;
        double v[4] = {};
        std::string why;
        if (!(in >> keep >> tiles >> w >> h >> stride >> v[0] >> v[1] >> v[2] >> v[3])) return nonsense();
        std::getline(in >> std::ws, why);
        for (double d : v)
            if (!std::isfinite(d) || std::abs(d) > kMaxScroll) return nonsense();
        if (keep) {
            Picture p = capture::mapped(std::make_shared<Fd>(std::move(files[0])), w, h, stride);
            if (!p || !files[1]) return nonsense();
            c.view = std::move(p);
        }
        return scrollCapEnd(c.stopping ? c.why : plain(why), keep != 0, v[2], v[3], v[0], v[1], files[1]), false;
    }
    if (what == "log") return host.info("scroll capture: " + plain(rest)), true;
    if (c.stopping) return true;  // said before it heard
    if (!world.windows.count(c.win)) return scrollCapFinish("the window closed"), true;
    if (what == "scroll") {
        double v[4] = {};
        if (c.scrolling || !(in >> v[0] >> v[1] >> v[2] >> v[3])) return nonsense();
        for (double d : v)
            if (!std::isfinite(d) || std::abs(d) > kMaxScroll) return nonsense();
        if (!scrollCapMove(c.win, v[0], v[1], v[2], v[3])) return scrollCapSay("refused") || (scrollCapBroke("it doesn't listen"), false);
        c.scrolling = true;
        host.windowDamage(c.win, scrollCapDamage_);  // what came before doesn't count
        return true;
    }
    if (what == "damage") {
        host.windowDamage(c.win, scrollCapDamage_);
        std::string said = "damage " + std::to_string(scrollCapDamage_.size());
        for (const ms_rect &d : scrollCapDamage_)
            said += " " + std::to_string(d.x) + " " + std::to_string(d.y) + " " + std::to_string(d.w) + " " + std::to_string(d.h);
        return scrollCapSay(said) || (scrollCapBroke("it doesn't listen"), false);
    }
    if (what == "picture") {
        int w = 0, h = 0;
        Fd file;
        if (host.windowRead(c.win, c.px, w, h, c.scale) && w == c.w && h == c.h) file = capture::fileOf(c.px.data(), c.px.size());
        const std::string said = file.fd < 0 ? std::string("nopicture") : "picture " + std::to_string(w) + " " + std::to_string(h);
        return scrollCapSay(said, file.fd) || (scrollCapBroke("it doesn't listen"), false);
    }
    if (what == "status") {
        c.status = plain(rest);
#ifdef MYSHELL_HAVE_SKIA
        if (!c.ui && scrollCapUi_) scrollCapUi_->progress(c.view.h, bool(c.view));
#endif
        return true;
    }
    if (what == "view") {
        int tiles = 0;
        long long w = 0, h = 0, stride = 0;
        if (!(in >> tiles >> w >> h >> stride)) return nonsense();
        if (files[0]) c.viewFile = std::make_shared<Fd>(std::move(files[0]));
        Picture p = capture::mapped(c.viewFile, w, h, stride, &c.view);
        if (!p) return nonsense();
        c.view = std::move(p), c.tiles = tiles != 0;
        scrollCapUiProgress();
        return true;
    }
    return nonsense();
}

bool Interface::scrollCapTimer(ms_handle t) {
    if (t && t == scrollCapRestoreTimer_) {
        scrollCapRestoreTimer_ = 0;  // it fires once
        if (!world.windows.count(scrollCapRestoreWin_)) {
            scrollCapStreamDone_ = nowMs();  // nothing to lift
            scrollCapLift();
        } else {
            const auto then = scrollCapThen_;
            scrollCapLift();
            if (scrollCap_) host.windowDamage(scrollCap_->win, scrollCapDamage_);  // the scroll's own frames don't count
            if ((then.first != 0 || then.second != 0) && world.windows.count(scrollCapRestoreWin_))
                scrollCapMove(scrollCapRestoreWin_, scrollCapRestoreX_, scrollCapRestoreY_, then.first, then.second);
        }
        if (scrollCap_ && std::exchange(scrollCap_->scrolling, false) && !scrollCapSay("lifted")) scrollCapBroke("it doesn't listen");
        return true;
    }
    if (t && t == scrollCapPickTimer_) {
        scrollCapPickTimer_ = 0;
        scrollCapPickNow();
        return true;
    }
    if (!scrollCap_ || t != scrollCap_->timer) return false;
    if (!world.windows.count(scrollCap_->win)) scrollCapFinish("the window closed");
    if (!scrollCap_ || scrollCap_->scrolling) return true;
    const uint64_t most = !scrollCap_->stopping ? kSilentMs : scrollCap_->told ? kCancelMs : kStopMs;
    if (nowMs() - scrollCap_->heard > most) scrollCapBroke("its program doesn't answer");
    return true;
}

void Interface::scrollCapButton(bool pressed) {
    if (pressed && scrollCap_) scrollCapFinish("cancelled (a click), nothing saved", false);
}

std::string Interface::scrollCapMsg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string what;
    in >> what;
    if (what.empty() || what == "status") {
        if (!scrollCap_ && scrollCapSaving_) return "running: saving";
        if (!scrollCap_) return scrollCapLast_.empty() ? "idle" : "idle; last: " + scrollCapLast_;
        return "running: " + (scrollCap_->stopping ? std::string("stopping") : scrollCap_->status);
    }
    if (what == "ui") {
#ifdef MYSHELL_HAVE_SKIA
        if (!scrollCapUi_) return "no overlay (the Skia bar is off)";
        std::string verb;
        in >> verb;
        if (verb == "pick") scrollCapUi_->begin();
        return scrollCapUi_->describe();
#else
        return "built without Skia";
#endif
    }
    if (what == "cancel") {
        if (!scrollCap_) return scrollCapSaving_ ? "saving already" : "idle";
        scrollCapFinish("cancelled, nothing saved", false);
        return "cancelled, nothing saved";
    }
    if (!host.hasWindowProbe()) return "error: this core has no window_scroll (rebuild myshell-core)";
    if (scrollCap_) return "error: one is running (scrollcap cancel)";
    uint64_t win = 0;
    if (what == "focused") {
        for (const auto &[id, w] : world.windows)
            if (w.focused()) win = id;
    } else if (what.rfind("app:", 0) == 0) {
        for (const auto &[id, w] : world.windows)
            if (w.appId == what.substr(4)) win = id;
    } else {
        win = std::strtoull(what.c_str(), nullptr, 0);
    }
    if (!win || !world.windows.count(win)) return "error: no such window";
    double x = 0, y = 0;
    if (!(in >> x >> y)) return "usage: scrollcap <window id|focused|app:ID> <x> <y> [cap px] [here]";
    int cap = kDefaultCap;
    bool here = false;
    for (std::string opt; in >> opt;) {
        if (opt == "here") here = true;
        else if (opt != "top") cap = std::atoi(opt.c_str());
    }
    const std::string err = scrollCapStart(win, x, y, cap, here);
    return err.empty() ? "started" : "error: " + err;
}

std::string Interface::scrollCapStart(uint64_t win, double x, double y, int cap, bool here, bool ui) {
    if (!host.hasWindowProbe()) return "this core has no window_scroll (rebuild myshell-core)";
    if (scrollCap_ || scrollCapSaving_) return "one is running";
    if (!world.windows.count(win)) return "no such window";
    std::unique_ptr<ScrollCapture, ScrollCaptureFree> made(new ScrollCapture);
    ScrollCapture &c = *made;
    c.win = win;
    c.x = x, c.y = y;
    c.cap = std::clamp(cap, 100, kMaxCap);
    c.scale = world.outputs.empty() ? 1.0 : world.outputs.front().scale;
    host.windowDamage(win, scrollCapDamage_);  // starts watching it
    const auto refuse = [&](const std::string &why) { return host.windowDamageStop(win), why; };
    if (!host.windowRead(win, c.px, c.w, c.h, c.scale)) return refuse("the window can't be drawn");
    const Fd picture = capture::fileOf(c.px.data(), c.px.size());
    if (!picture) return refuse("out of memory");
    if (const std::string err = capture::start(c.sock, c.pid, false); !err.empty()) return refuse(err);
    const Fd dump = debugDir() ? openFolder(debugDir()) : Fd();
    c.watch = host.fdWatch(c.sock.fd);
    c.timer = host.timerStart(kCheckMs, true);
    scrollCap_ = std::move(made);
    std::ostringstream o;
    o.imbue(std::locale::classic());
    o.precision(17);
    o << "start " << win << ' ' << x << ' ' << y << ' ' << c.scale << ' ' << c.cap << ' ' << int(here) << ' ' << int(bool(dump)) << ' ' << c.w << ' ' << c.h;
    c.heard = nowMs();
    if (!(dump ? capture::say(c.sock, o.str(), {picture.fd, dump.fd}) : capture::say(c.sock, o.str(), {picture.fd}))) {
        scrollCapFinish("its program doesn't listen", false);
        return scrollCapLast_;
    }
#ifdef MYSHELL_HAVE_SKIA
    // From the picker: the editor over the screen at once, the window's picture in it until rows come.
    c.ui = ui && shotEditor_;
    if (c.ui) {
        if (shotEditor_->isOpen()) shotEditor_->close();
        const SkImageInfo info = SkImageInfo::Make(c.w, c.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
        shotEditor_->openBusy(SkImages::RasterFromPixmapCopy(SkPixmap(info, c.px.data(), size_t(c.w) * 4)), c.scale,
                              "Finding the scrolling area\xE2\x80\xA6");
        shotAppId_ = world.windows.at(win).appId;  // Save puts it in that app's folder
        if (!shotEditor_->busy()) c.ui = false;
    }
    if (scrollCapUi_ && !c.ui) scrollCapUi_->running();
#endif
    return {};
}

// The window under a point of the screen (output px) that scroll capture can take: mapped, on the
// workspace shown, on the main output; floating ones over tiled ones, the focused first.
ms_rect Interface::scrollCapWindowAt(double x, double y, uint64_t *win) const {
    const Window *best = nullptr;
    ms_rect bestRect{};
    int bestRank = -1;
    for (const auto &[id, w] : world.windows) {
        if (!w.mapped() || w.minimized() || w.output != 0 || w.workspace != world.workspaces.active) continue;
        const ms_rect r = onScreen(w.workspace, w.rect);
        if (r.w <= 0 || r.h <= 0 || x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) continue;
        const int rank = (w.fullscreen() ? 4 : 0) + (w.floating() ? 2 : 0) + (w.focused() ? 1 : 0);
        if (rank > bestRank) best = &w, bestRect = r, bestRank = rank;
    }
    if (win) *win = best ? best->id : 0;
    return best ? bestRect : ms_rect{};
}

// The click is still being handled (the core holds the pointer until it's over, and would refuse
// the scroll): the capture starts on the next timer.
void Interface::scrollCapPick(double x, double y) {
    scrollCapPickX_ = x, scrollCapPickY_ = y;
    if (scrollCapPickTimer_) host.timerCancel(scrollCapPickTimer_);
    scrollCapPickTimer_ = host.timerStart(30, false);
}

void Interface::scrollCapPickNow() {
    const double x = scrollCapPickX_, y = scrollCapPickY_;
    uint64_t win = 0;
    const ms_rect r = scrollCapWindowAt(x, y, &win);
    const auto it = world.windows.find(win);
    std::string err = "no window there";
    if (it != world.windows.end() && r.w > 0 && r.h > 0) {
        // Window-local logical px (the rect on screen may be drawn at another size than the window's).
        const double lx = (x - r.x) * it->second.rect.w / r.w, ly = (y - r.y) * it->second.rect.h / r.h;
        err = scrollCapStart(win, lx, ly, kDefaultCap, false, true);
        if (err.empty()) return;
    }
#ifdef MYSHELL_HAVE_SKIA
    if (scrollCapUi_) scrollCapUi_->done(false, "Couldn't start: " + err);
#endif
}

void Interface::scrollCapUiAction(const std::string &verb) {
    if (verb == "stop") {
        scrollCapFinish("stopped", true);
    } else if (verb == "open" && !scrollCapPath_.empty()) {
        std::string q = "'";
        for (char ch : scrollCapPath_) q += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
        host.processSpawn("xdg-open " + q + "'", "file-open");
    } else if (verb == "copy" && !scrollCapPath_.empty()) {
        std::ifstream f(scrollCapPath_, std::ios::binary);
        const std::string png((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!png.empty()) clipboard_.copy({{"image/png", png}}, "stillwater.screenshot");
    }
}

// The editor while it shows a capture going on: Stop keeps what's there, closing it drops it.
void Interface::scrollCapEditorAction(const std::string &verb) {
    if (!scrollCap_ || !scrollCap_->ui) return;
    if (verb == "stop") scrollCapFinish("stopped", true);
    else if (verb == "closed") scrollCapFinish("cancelled, nothing kept", false);
}

// The picture so far, in the editor.
void Interface::scrollCapUiProgress() {
#ifdef MYSHELL_HAVE_SKIA
    const ScrollCapture &c = *scrollCap_;
    if (!c.ui) {
        if (scrollCapUi_) scrollCapUi_->progress(c.view.h, true);
        return;
    }
    if (!shotEditor_) return;
    shotEditor_->setImage(capture::imageOf(c.view));
    shotEditor_->setStatus("Capturing\xE2\x80\xA6 " + (c.tiles ? std::to_string(c.view.w) + " \xC3\x97 " : std::string()) + std::to_string(c.view.h) + " px");
#endif
}

void Interface::scrollCapStop() {
    if (scrollCapPickTimer_) host.timerCancel(scrollCapPickTimer_), scrollCapPickTimer_ = 0;
    scrollCapFinish("the plugin reloaded, nothing saved", false);
    // The way back comes with its last word: waited for, but not long.
    for (const uint64_t until = nowMs() + kUnloadMs; scrollCap_;) {
        const uint64_t now = nowMs();
        pollfd p{scrollCap_->sock.fd, POLLIN, 0};
        if (now >= until || (::poll(&p, 1, int(until - now)) == 0)) scrollCapBroke("no answer before the reload");
        else scrollCapHear();
    }
    scrollCapLift();
}

}  // namespace stillwater::iface
