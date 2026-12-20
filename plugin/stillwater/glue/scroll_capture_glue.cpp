// Scroll capture: the whole of the scrolling area under a point of a window, down (a tall
// picture), sideways (a wide one) or both. The core gives the window's pixels, its clients' damage
// and a scroll that doesn't move the pointer (ms_host.window_read / window_damage / window_scroll);
// libs/vision measures.
//
//   probe-h  picture A, a small scroll right at the point, wait, picture B: findContainerH(A, B) is
//            the area that moved sideways, if any; back-h scrolls back
//   probe    the same downwards: findContainer (and what is live); back scrolls back
//   home     to the start, left then up, a measured step at a time (`here`: not)
//   capture  down only: step by the area's height less an overlap, wait, picture, registerVertical
//            against the last one, the new rows appended (Stitcher); ends when two steps don't
//            move, at the cap, or when lost
//   tiles    sideways (and down): vision::Scan's serpentine, down a column, right, up the next...,
//            into a Mosaic
//   after    scrolled back where the person had it, by what was measured (sideways, then down)
//
// "Wait" (settle): the fingers lift 120 ms after a scroll (no fling); then a
// tick with no damage in the area, or two pictures alike after 600 ms, or 2.5 s.
// Damage only says when to look: the pixels say what moved.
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

#include "interface.hpp"

#include "util/pe_icon.hpp"
#include "vision/scroll.hpp"
#ifdef MYSHELL_HAVE_SKIA
#include "ui/screenshot.hpp"
#include "ui/scroll_capture.hpp"

#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#endif

#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

std::string picturesDir();  // screenshot_glue.cpp

namespace {
constexpr uint32_t kTickMs = 40;
constexpr uint64_t kLiftMs = 150, kQuietFromMs = 160, kCompareFromMs = 600, kGiveUpMs = 2500;
constexpr int kOverlapPx = 64;        // rows each step keeps of the last (picture px)
constexpr int kDefaultCap = 30000;    // rows of the tall picture
constexpr int kMaxCap = 200000;
constexpr int kMaxTopSteps = 200;
constexpr uint64_t kRetryMs = 5000;   // a scroll refused (a button held over the editor): tried again this long
// A scroll is a finger's movement, not a flick: kStreamN deltas kStreamMs apart, each smaller than the
// last, then a rest of kLiftMs and the focus goes back, with no axis_stop (a stop is a fling).
constexpr int kStreamN = 8;
constexpr uint32_t kStreamMs = 16;
// The probe's scroll (logical px): small, as clients scale it as they like (Chrome x12); what it
// moved gives the gain every later scroll is divided by.
constexpr double kProbeLogical = 24;
// Sideways, smaller: a push past a page's side is "back" or "forward" to a browser.
constexpr double kProbeLogicalX = 8;
constexpr long long kMaxPixels = 64ll << 20;  // a 2D picture's most (4 bytes each, and a mask)

uint64_t nowMs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

sw::vision::ImageView viewOf(const std::vector<uint8_t> &px, int w, int h) { return {px.data(), w, h, w * 4}; }
}  // namespace

struct ScrollCapture {
    enum class Phase { ProbeH, BackH, Probe, Back, HomeLeft, HomeUp, Capture, Tiles } phase = Phase::ProbeH;
    uint64_t win = 0;
    double x = 0, y = 0;  // window-local logical px
    double scale = 1;     // picture px per logical px
    int cap = kDefaultCap;
    bool fromHere = false;  // `here`: no trip to the start
    ms_handle timer = 0;
    double gain = 1, gainX = 1;  // picture px the window moves per logical px asked (down, sideways)
    double asked = 0, askedX = 0;  // the last scroll asked (logical px)
    // Pictures: the last one kept (before this scroll), the newest, the last one read while settling.
    std::vector<uint8_t> before, cur, settle;
    int w = 0, h = 0;
    sw::vision::Container area, areaH;  // what moved down, sideways
    bool vert = false, horiz = false;
    std::string whyH;                   // why nothing moved sideways
    // 2D: the two areas as one.
    sw::vision::Rect tileArea;
    sw::vision::Mosaic::Bands bands;
    sw::vision::Scan scan;
    sw::vision::Stitcher stitch;
    std::vector<int> steps;
    int still = 0, homeSteps = 0;
    int homeX = 0, homeY = 0;  // px the trip to the start went left, up
    bool homeLost = false;     // a step of it wasn't measured: the way back is unknown
    double probeLogical = 0, probeLogicalX = 0;
    // The gains as measured so far: px moved over logical px asked, summed (the probe first).
    double sumPx = 0, sumAsked = 0, sumPxX = 0, sumAskedX = 0;
    // A step measured `px` after `askedLogical` was asked: what the gain is learned from. Not a step
    // that came up short (the page's end: anything under 90% of what the gain says), nor a tiny one.
    void learn(bool sideways, int px, double askedLogical) {
        const double asked = std::abs(askedLogical);
        double &g = sideways ? gainX : gain, &sp = sideways ? sumPxX : sumPx, &sa = sideways ? sumAskedX : sumAsked;
        if (px <= 0 || asked * scale < 48 || px < 0.9 * asked * g * scale) return;
        sp += px, sa += asked;
        g = sp / (sa * scale);
    }
    bool ui = false;          // started from the picker: the picture goes to the screenshot editor
    bool retry = false;       // a scroll was refused: tried again on the ticks
    double retryDx = 0, retryDy = 0;
    uint64_t retrySince = 0;
};

void Interface::ScrollCaptureFree::operator()(ScrollCapture *c) const { delete c; }

namespace {
// The window's pixels into `px`; false if it can't be drawn or changed size.
bool readInto(const Host &host, ScrollCapture &c, std::vector<uint8_t> &px) {
    int w = 0, h = 0;
    if (!host.windowRead(c.win, px, w, h, c.scale)) return false;
    if (c.w && (w != c.w || h != c.h)) return false;
    c.w = w, c.h = h;
    return true;
}

bool sameIn(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, int w, int h, sw::vision::Rect r, const std::vector<sw::vision::Rect> &live) {
    if (a.size() != b.size() || a.empty()) return false;
    return sw::vision::registerVertical(viewOf(a, w, h), viewOf(b, w, h), r, 0, 0, live).same;
}
}  // namespace

void Interface::scrollCapScroll(double dxLogical, double dyLogical) {
    ScrollCapture &c = *scrollCap_;
    c.settle.clear();
    c.asked = dyLogical, c.askedX = dxLogical;
    if (!scrollCapMove(c.win, c.x, c.y, dxLogical, dyLogical)) {
        // A button held (the person clicking in the editor): again on the next ticks, for a while.
        if (!c.retry) c.retry = true, c.retrySince = nowMs();
        c.retryDx = dxLogical, c.retryDy = dyLogical;
        if (nowMs() - c.retrySince >= kRetryMs) return scrollCapFinish("the scroll was refused (locked, or a button held)");
        return;
    }
    c.retry = false;
    host.windowDamage(c.win, scrollCapDamage_);  // what came before doesn't count
}

// One movement of (dx, dy) logical px: the first delta now, the rest on the stream's timer, then the
// lift. A stream already going is taken over (its gesture goes on). `then`: a second movement after
// the lift (the way back: sideways, then down; one axis to a gesture).
bool Interface::scrollCapMove(uint64_t win, double x, double y, double dxLogical, double dyLogical, double thenDx, double thenDy) {
    if (scrollCapRestoreTimer_) host.timerCancel(scrollCapRestoreTimer_), scrollCapRestoreTimer_ = 0;
    if (!scrollCapQueue_.empty() || !scrollCapStreamDone_) {
        if (win != scrollCapRestoreWin_) scrollCapLift();
    }
    scrollCapQueue_.clear();
    scrollCapThen_ = {thenDx, thenDy};
    // Each delta a whole number of 1/256 px (wl_fixed, as the client gets it), and together exactly the
    // movement: deltas cut short on the way add up to a px less (an 8 px probe that moves 7).
    constexpr int total = kStreamN * (kStreamN + 1) / 2;
    const long long fx = std::llround(dxLogical * 256), fy = std::llround(dyLogical * 256);
    long long doneX = 0, doneY = 0;
    for (int i = kStreamN, parts = 0; i >= 1; --i) {
        parts += i;
        const long long toX = fx * parts / total, toY = fy * parts / total;
        scrollCapQueue_.push_back({double(toX - doneX) / 256, double(toY - doneY) / 256});
        doneX = toX, doneY = toY;
    }
    scrollCapRestoreWin_ = win, scrollCapRestoreX_ = x, scrollCapRestoreY_ = y;
    scrollCapStreamDone_ = 0;
    const auto first = scrollCapQueue_.front();
    scrollCapQueue_.erase(scrollCapQueue_.begin());
    if (!host.windowScroll(win, x, y, first.first, first.second, false, true)) {
        scrollCapQueue_.clear();
        scrollCapStreamDone_ = nowMs();
        return false;
    }
    scrollCapStreamLast_ = nowMs();
    scrollCapRestoreTimer_ = host.timerStart(kStreamMs, true);
    return true;
}

// The gesture ends: the window gives the pointer focus back. No axis_stop: Chrome flings on any stop,
// however still the fingers were (its speed guess skips the rest), as a lifted touchpad would.
void Interface::scrollCapLift() {
    if (scrollCapRestoreTimer_) host.timerCancel(scrollCapRestoreTimer_), scrollCapRestoreTimer_ = 0;
    scrollCapQueue_.clear();
    scrollCapThen_ = {0, 0};
    if (!scrollCapStreamDone_ && scrollCapRestoreWin_ && world.windows.count(scrollCapRestoreWin_))
        host.windowScroll(scrollCapRestoreWin_, scrollCapRestoreX_, scrollCapRestoreY_, 0, 0, false);
    scrollCapStreamDone_ = nowMs();
}

void Interface::scrollCapFinish(const std::string &why, bool keep) {
    if (!scrollCap_) return;
    // What the pill says: the picture's size and how it ended, else why there is none.
    std::string said = why.empty() ? why : std::string(1, char(std::toupper((unsigned char)why[0]))) + why.substr(1);
    bool saved = false;
    ScrollCapture &c = *scrollCap_;
    if (c.timer) host.timerCancel(c.timer);
    host.windowDamageStop(c.win);
    // Back where the person had it: as far as it measurably went (the trip to the start too),
    // sideways then down, each a movement with a pause before the lift (no fling).
    using Phase = ScrollCapture::Phase;
    int atX = -c.homeX, atY = -c.homeY;  // px right and down of where it was
    if (c.phase == Phase::Tiles) atX += c.scan.x(), atY += c.scan.y();
    if (c.phase == Phase::Capture)
        for (int d : c.steps) atY += d;
    const double backX = c.homeLost ? 0 : -atX / (c.gainX * c.scale), backY = c.homeLost ? 0 : -atY / (c.gain * c.scale);
    if (!world.windows.count(c.win) || (std::abs(backX) < 0.5 && std::abs(backY) < 0.5)) scrollCapLift();
    else if (std::abs(backX) >= 0.5) scrollCapMove(c.win, c.x, c.y, backX, 0, 0, backY);
    else scrollCapMove(c.win, c.x, c.y, 0, backY);
    std::string result = why;
#ifdef MYSHELL_HAVE_SKIA
    if (c.ui) {
        c.ui = false;  // the editor's close below isn't a cancel
        scrollCapFinishUi(why, keep);
        result = scrollCapLast_;
        host.info("scroll capture: " + result);
        scrollCap_.reset();
        return;
    }
#endif
    if (keep && scrollCapHasPicture()) {
        const sw::vision::Image img = scrollCapPicture();
        const std::string dir = picturesDir() + "/Screenshots";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        char stamp[32];
        const std::time_t t = std::time(nullptr);
        std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", std::localtime(&t));
        std::string base = dir + "/scroll-" + stamp;
        for (int i = 1; std::filesystem::exists(base + ".png", ec); ++i) base = dir + "/scroll-" + stamp + "-" + std::to_string(i);
        const bool ok = stillwater::pe::writeFile(base + ".png", stillwater::pe::encodePng(img.px.data(), img.w, img.h));
        const bool tiles = c.phase == ScrollCapture::Phase::Tiles;
        const sw::vision::Rect &r = tiles ? c.tileArea : c.area.rect;
        std::ostringstream j;
        j << "{\"window\":" << c.win << ",\"scale\":" << c.scale << ",\"mode\":\"" << (tiles ? (c.vert ? "2d" : "sideways") : "down")
          << "\",\"container\":{\"x\":" << r.x << ",\"y\":" << r.y << ",\"w\":" << r.w << ",\"h\":" << r.h << "},";
        if (tiles)
            j << "\"bands\":{\"top\":" << c.bands.top << ",\"bottom\":" << c.bands.bottom << ",\"left\":" << c.bands.left << ",\"right\":" << c.bands.right
              << "},\"columns\":" << c.scan.columns() << ",\"pictures\":" << c.scan.pictures() << ",";
        else
            j << "\"top_static\":" << c.area.top << ",\"bottom_static\":" << c.area.bottom << ",";
        j << "\"steps\":[";
        for (size_t i = 0; i < c.steps.size(); ++i) j << (i ? "," : "") << c.steps[i];
        j << "],\"live\":[";
        std::vector<sw::vision::Rect> live = c.area.live;
        if (tiles) live.insert(live.end(), c.areaH.live.begin(), c.areaH.live.end());
        for (size_t i = 0; i < live.size(); ++i) {
            const auto &l = live[i];
            j << (i ? "," : "") << "{\"x\":" << l.x << ",\"y\":" << l.y << ",\"w\":" << l.w << ",\"h\":" << l.h << "}";
        }
        j << "],\"width\":" << img.w << ",\"height\":" << img.h << ",\"end\":\"" << why << "\"}\n";
        const std::string json = j.str();
        stillwater::pe::writeFile(base + ".json", std::vector<uint8_t>(json.begin(), json.end()));
        result = ok ? "saved " + base + ".png (" + std::to_string(img.w) + "x" + std::to_string(img.h) + ", " + why + ")" : "couldn't write " + base + ".png";
        scrollCapPath_ = ok ? base + ".png" : std::string();
        saved = ok;
        const std::string size = std::to_string(img.w) + " \xC3\x97 " + std::to_string(img.h) + " px";
        if (!ok) said = "Couldn't save the picture";
        else if (why == "the end") said = "Saved " + size;
        else if (why == "the cap") said = "Saved " + size + " (the size limit)";
        else if (why.rfind("lost track", 0) == 0) said = "Saved " + size + " (the page changed)";
        else said = "Saved " + size;
    }
#ifdef MYSHELL_HAVE_SKIA
    if (scrollCapUi_) scrollCapUi_->done(saved, said);
#endif
    host.info("scroll capture: " + result);
    scrollCapLast_ = result;
    scrollCap_.reset();
}

bool Interface::scrollCapHasPicture() const {
    if (!scrollCap_) return false;
    const ScrollCapture &c = *scrollCap_;
    if (c.phase == ScrollCapture::Phase::Tiles) return c.scan.mosaic().width() > 0;
    return c.phase == ScrollCapture::Phase::Capture && !c.before.empty() && c.stitch.height() > 0;
}

// The whole picture (once: the stitcher gives its rows away; the mosaic's canvases stay, and a
// borrowed view of them, until the capture goes).
sw::vision::Image Interface::scrollCapPicture() {
    ScrollCapture &c = *scrollCap_;
    if (c.phase == ScrollCapture::Phase::Tiles) return c.scan.mosaic().take();
    c.stitch.finish(viewOf(c.before, c.w, c.h));
    return c.stitch.take();
}

bool Interface::scrollCapTimer(ms_handle t) {
    if (t && t == scrollCapRestoreTimer_) {
        if (!world.windows.count(scrollCapRestoreWin_)) {
            scrollCapStreamDone_ = nowMs();  // nothing to lift
            scrollCapLift();
        } else if (!scrollCapQueue_.empty()) {
            const auto d = scrollCapQueue_.front();
            scrollCapQueue_.erase(scrollCapQueue_.begin());
            host.windowScroll(scrollCapRestoreWin_, scrollCapRestoreX_, scrollCapRestoreY_, d.first, d.second, false, true);
            scrollCapStreamLast_ = nowMs();
        } else if (nowMs() - scrollCapStreamLast_ >= kLiftMs) {
            const auto then = scrollCapThen_;
            scrollCapLift();
            if (scrollCap_) host.windowDamage(scrollCap_->win, scrollCapDamage_);  // the scroll's own frames don't count
            if ((then.first != 0 || then.second != 0) && world.windows.count(scrollCapRestoreWin_))
                scrollCapMove(scrollCapRestoreWin_, scrollCapRestoreX_, scrollCapRestoreY_, then.first, then.second);
        }
        return true;
    }
    if (t && t == scrollCapPickTimer_) {
        scrollCapPickTimer_ = 0;
        scrollCapPickNow();
        return true;
    }
    if (!scrollCap_ || t != scrollCap_->timer) return false;
    ScrollCapture &c = *scrollCap_;
    if (!world.windows.count(c.win)) {
        scrollCapFinish("the window closed");
        return true;
    }
    if (c.retry) {
        scrollCapScroll(c.retryDx, c.retryDy);
        return true;
    }
    if (!scrollCapStreamDone_) return true;  // still moving
    const uint64_t since = nowMs() - scrollCapStreamDone_;
    if (since < kQuietFromMs) return true;
    // Settled? No damage in the area (the whole window while probing) since the last tick...
    host.windowDamage(c.win, scrollCapDamage_);
    bool quiet = true;
    const bool probing = c.phase == ScrollCapture::Phase::Probe;
    for (const ms_rect &d : scrollCapDamage_) {
        const sw::vision::Rect dr{int(std::floor(d.x * c.scale)), int(std::floor(d.y * c.scale)), int(std::ceil(d.w * c.scale)), int(std::ceil(d.h * c.scale))};
        if (probing || !dr.intersect(c.area.rect).empty()) quiet = false;
    }
    if (!quiet && since >= kCompareFromMs && since < kGiveUpMs) {
        // ...or two pictures alike (a caret or a video keeps damaging).
        std::vector<uint8_t> now;
        if (!readInto(host, c, now)) {
            scrollCapFinish("the window changed size");
            return true;
        }
        const sw::vision::Rect r = probing ? sw::vision::Rect{0, 0, c.w, c.h} : c.area.rect;
        quiet = sameIn(now, c.settle, c.w, c.h, r, c.area.live);
        c.settle = std::move(now);
        if (!quiet) return true;
    } else if (!quiet && since < kGiveUpMs) {
        return true;
    }
    if (!readInto(host, c, c.cur)) {
        scrollCapFinish("the window changed size");
        return true;
    }
    scrollCapSettled();
    return true;
}

namespace {
const char *debugDir() {
    const char *d = std::getenv("STILLWATER_SCROLLCAP_DEBUG");
    return d && *d ? d : nullptr;
}
void dumpPair(const char *name, const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, int w, int h) {
    if (const char *dbg = debugDir()) {
        stillwater::pe::writeFile(std::string(dbg) + "/" + name + "-a.png", stillwater::pe::encodePng(a.data(), w, h));
        stillwater::pe::writeFile(std::string(dbg) + "/" + name + "-b.png", stillwater::pe::encodePng(b.data(), w, h));
    }
}
int bodyH(const sw::vision::Container &a) { return a.rect.h - a.top - a.bottom; }
int bodyW(const sw::vision::Container &a) { return a.rect.w - a.top - a.bottom; }  // a sideways find: top/bottom are its left/right
}  // namespace

// The trip to the start (left, then up) or, with `here`, the capture at once.
void Interface::scrollCapHome() {
    ScrollCapture &c = *scrollCap_;
    using Phase = ScrollCapture::Phase;
    c.before = c.cur;
    c.homeSteps = 0;
    if (!c.fromHere && c.horiz && c.phase != Phase::HomeLeft && c.phase != Phase::HomeUp) {
        // The first step as small as the probe's: most pages are at their left side already, and a
        // push past it is a browser's "back".
        c.phase = Phase::HomeLeft;
        return scrollCapScroll(-c.probeLogicalX, 0);
    }
    if (!c.fromHere && c.vert && c.phase != Phase::HomeUp) {
        c.phase = Phase::HomeUp;
        return scrollCapScroll(0, -std::max(bodyH(c.area) - kOverlapPx, 16) / (c.gain * c.scale));
    }
    const auto cur = viewOf(c.cur, c.w, c.h);
    if (!c.horiz) {
        c.phase = Phase::Capture;
        c.stitch.begin(cur, c.area.rect, c.area.bottom, c.cap);
        scrollCapUiProgress();
        return scrollCapScroll(0, std::max(bodyH(c.area) - kOverlapPx, 16) / (c.gain * c.scale));
    }
    c.phase = Phase::Tiles;
    std::vector<sw::vision::Rect> live = c.areaH.live;
    if (c.vert) live.insert(live.end(), c.area.live.begin(), c.area.live.end());
    c.scan.begin(cur, c.tileArea, c.bands, c.vert, c.cap, c.cap, live);
    scrollCapUiProgress();
    const sw::vision::Scan::Move m = c.scan.next();
    scrollCapScroll(m.dx / (c.gainX * c.scale), m.dy / (c.gain * c.scale));
}

void Interface::scrollCapSettled() {
    ScrollCapture &c = *scrollCap_;
    using Phase = ScrollCapture::Phase;
    const auto cur = viewOf(c.cur, c.w, c.h);
    const int px = int(std::lround(c.x * c.scale)), py = int(std::lround(c.y * c.scale));
    switch (c.phase) {
    case Phase::ProbeH: {
        // Sideways first: whether it moves that way decides the walk.
        dumpPair("probe-h", c.before, c.cur, c.w, c.h);
        auto found = sw::vision::findContainerH(viewOf(c.before, c.w, c.h), cur, px, py, &c.whyH);
        if (found) {
            c.areaH = *found;
            c.horiz = true;
            c.gainX = found->dy / (c.probeLogicalX * c.scale);
            c.sumPxX = found->dy, c.sumAskedX = c.probeLogicalX;
            c.phase = Phase::BackH;
            return scrollCapScroll(-c.probeLogicalX, 0);
        }
        [[fallthrough]];
    }
    case Phase::BackH:
        c.phase = Phase::Probe;
        c.before = c.cur;
        return scrollCapScroll(0, c.probeLogical);
    case Phase::Probe: {
        std::string why;
        auto found = sw::vision::findContainer(viewOf(c.before, c.w, c.h), cur, px, py, &why);
        // STILLWATER_SCROLLCAP_DEBUG=DIR: the two pictures each probe compared (and lost-a/b where it lost track).
        dumpPair("probe", c.before, c.cur, c.w, c.h);
        if (!found && !c.horiz) return scrollCapFinish("not scrollable here: " + why);
        if (found) {
            c.area = *found;
            c.vert = true;
            c.gain = found->dy / (c.probeLogical * c.scale);
            c.sumPx = found->dy, c.sumAsked = c.probeLogical;
        }
        if (c.horiz) {
            // Both ways: one area, if the two are the same one (else the page's, down only).
            if (!c.vert) {
                c.tileArea = c.areaH.rect;
                c.bands = {0, 0, c.areaH.top, c.areaH.bottom};
            } else if (!sw::vision::combineAreas(c.area, c.areaH, c.tileArea, c.bands)) {
                host.info("scroll capture: the sideways area isn't the one that scrolls down; down only");
                c.horiz = false;
            }
            if (c.vert) {
                c.phase = Phase::Back;
                return scrollCapScroll(0, -c.probeLogical);
            }
        } else {
            c.phase = Phase::Back;
            return scrollCapScroll(0, -c.probeLogical);
        }
        return scrollCapHome();
    }
    case Phase::Back: return scrollCapHome();
    case Phase::HomeLeft:
    case Phase::HomeUp: {
        // A step towards the start, measured (the way back adds it up): it came the other way, so
        // the pictures go in swapped. Done when it stops, or moves short of the step (at the edge:
        // no push past it).
        const bool left = c.phase == Phase::HomeLeft;
        const sw::vision::Container &a = left ? c.areaH : c.area;
        const int want = int(std::lround(-(left ? c.askedX * c.gainX : c.asked * c.gain) * c.scale));
        const sw::vision::Shift s = left ? sw::vision::registerHorizontal(cur, viewOf(c.before, c.w, c.h), a.rect, bodyW(a), want, a.live)
                                         : sw::vision::registerVertical(cur, viewOf(c.before, c.w, c.h), a.rect, bodyH(a), want, a.live);
        bool done = s.same;
        if (!s.same) {
            if (s.dy > 0 && s.confidence >= 0.5) (left ? c.homeX : c.homeY) += s.dy, c.learn(left, s.dy, left ? c.askedX : c.asked);
            else c.homeLost = true;  // too far, or the page changed: still going, but not measured
            done = (s.dy > 0 && s.dy * 2 < want) || ++c.homeSteps >= kMaxTopSteps;
        }
        if (debugDir())
            host.info(std::string("scroll capture home ") + (left ? "left" : "up") + ": dy " + std::to_string(s.dy) + " want " + std::to_string(want) +
                      (s.same ? " same" : "") + (done ? " done" : ""));
        if (!done) {
            c.before = c.cur;
            return left ? scrollCapScroll(-std::max(bodyW(c.areaH) - kOverlapPx, 16) / (c.gainX * c.scale), 0) : scrollCapScroll(0, c.asked);
        }
        return scrollCapHome();
    }
    case Phase::Tiles: {
        const sw::vision::Scan::Move m = c.scan.next();
        const auto r = c.scan.feed(cur);
        const sw::vision::Shift &s = c.scan.last();
        if (debugDir())
            host.info("scroll capture tile: move " + std::to_string(m.dx) + "," + std::to_string(m.dy) + " measured " + std::to_string(s.dy) +
                      " conf " + std::to_string(s.confidence) + (s.same ? " same" : "") + " at " + std::to_string(c.scan.x()) + "," +
                      std::to_string(c.scan.y()));
        if (!s.same && r != sw::vision::Scan::Result::Lost) c.learn(m.dx != 0, s.dy, m.dx ? c.askedX : c.asked);
        if (c.scan.mended()) host.info("scroll capture: mended " + std::to_string(c.scan.mended()) + " pop-up box(es)");
        scrollCapUiProgress();
        using R = sw::vision::Scan::Result;
        if (r == R::End) return scrollCapFinish("the end");
        if (r == R::Cap || (long long)c.scan.mosaic().width() * c.scan.mosaic().height() > kMaxPixels) return scrollCapFinish("the cap");
        if (r == R::Lost) {
            dumpPair("lost", c.before, c.cur, c.w, c.h);
            return scrollCapFinish("lost track (the page changed as it scrolled)");
        }
        c.before = c.cur;
        const sw::vision::Scan::Move n = c.scan.next();
        return scrollCapScroll(n.dx / (c.gainX * c.scale), n.dy / (c.gain * c.scale));
    }
    case Phase::Capture: {
        const sw::vision::Rect &r = c.area.rect;
        const int body = bodyH(c.area);
        const int step = std::max(body - kOverlapPx, 16);
        const sw::vision::Shift s = sw::vision::registerVertical(viewOf(c.before, c.w, c.h), cur, r, body, step, c.area.live);
        if (debugDir())
            host.info("scroll capture step: dy " + std::to_string(s.dy) + " want " + std::to_string(c.asked * c.gain * c.scale) + " conf " +
                      std::to_string(s.confidence) + " matched " + std::to_string(s.matched) + "/" + std::to_string(s.compared) +
                      (s.same ? " same" : ""));
        if (s.same) {
            if (++c.still >= 2) {
                return scrollCapFinish("the end");
            }
        } else if (s.dy <= 0 || s.confidence < 0.5) {
            dumpPair("lost", c.before, c.cur, c.w, c.h);
            if (debugDir())
                host.info("scroll capture lost: dy " + std::to_string(s.dy) + " conf " + std::to_string(s.confidence) + " matched " +
                          std::to_string(s.matched) + "/" + std::to_string(s.compared) + " gain " + std::to_string(c.gain));
            return scrollCapFinish("lost track (the page changed as it scrolled)");
        } else {
            c.still = 0;
            c.learn(false, s.dy, c.asked);
            c.steps.push_back(s.dy);
            scrollCapUiProgress();
            // A pop-up the last picture had (a tooltip, a status bubble) where these rows show again: mended.
            if (const int n = c.stitch.repair(cur, s.dy, c.area.top)) host.info("scroll capture: mended " + std::to_string(n) + " pop-up box(es)");
            const bool room = c.stitch.add(cur, s.dy);
            c.before = c.cur;
            if (!room) {
                return scrollCapFinish("the cap");
            }
        }
        return scrollCapScroll(0, step / (c.gain * c.scale));
    }
    }
}

void Interface::scrollCapButton(bool pressed) {
    if (pressed && scrollCap_) scrollCapFinish("cancelled (a click), nothing saved", false);
}

std::string Interface::scrollCapMsg(std::string_view args) {
    std::istringstream in{std::string(args)};
    std::string what;
    in >> what;
    if (what.empty() || what == "status") {
        if (!scrollCap_) return scrollCapLast_.empty() ? "idle" : "idle; last: " + scrollCapLast_;
        static const char *names[] = {"probe-h", "back-h", "probe", "back", "home-left", "home-up", "capture", "tiles"};
        const ScrollCapture &c = *scrollCap_;
        if (c.phase == ScrollCapture::Phase::Tiles)
            return std::string("running: tiles, ") + std::to_string(c.scan.pictures()) + " pictures, " + std::to_string(c.scan.columns()) + " columns, " +
                   std::to_string(c.scan.mosaic().width()) + "x" + std::to_string(c.scan.mosaic().height());
        return std::string("running: ") + names[int(c.phase)] + ", " + std::to_string(c.steps.size()) + " steps, " + std::to_string(c.stitch.height()) + " rows";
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
        if (!scrollCap_) return "idle";
        scrollCapFinish("cancelled, nothing saved", false);
        return scrollCapLast_;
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
    if (scrollCap_) return "one is running";
    if (!world.windows.count(win)) return "no such window";
    std::unique_ptr<ScrollCapture, ScrollCaptureFree> c(new ScrollCapture);
    c->win = win;
    c->x = x;
    c->y = y;
    c->fromHere = here;
    c->cap = std::clamp(cap, 100, kMaxCap);
    c->scale = world.outputs.empty() ? 1.0 : world.outputs.front().scale;
    scrollCap_ = std::move(c);
    ScrollCapture &s = *scrollCap_;
    host.windowDamage(win, scrollCapDamage_);  // starts watching it
    if (!readInto(host, s, s.before)) {
        scrollCap_.reset();
        host.windowDamageStop(win);
        return "the window can't be drawn";
    }
#ifdef MYSHELL_HAVE_SKIA
    // From the picker: the editor over the screen at once, the window's picture in it until rows come.
    s.ui = ui && shotEditor_;
    if (s.ui) {
        if (shotEditor_->isOpen()) shotEditor_->close();
        const SkImageInfo info = SkImageInfo::Make(s.w, s.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
        shotEditor_->openBusy(SkImages::RasterFromPixmapCopy(SkPixmap(info, s.before.data(), size_t(s.w) * 4)), s.scale,
                              "Finding the scrolling area\xE2\x80\xA6");
        shotAppId_ = world.windows.at(win).appId;  // Save puts it in that app's folder
        if (!shotEditor_->busy()) s.ui = false;
    }
    if (scrollCapUi_ && !s.ui) scrollCapUi_->running();
#endif
    s.probeLogical = std::min(kProbeLogical, 0.25 * s.h / s.scale);
    s.probeLogicalX = std::min(kProbeLogicalX, 0.25 * s.w / s.scale);
    s.timer = host.timerStart(kTickMs, true);
    scrollCapScroll(s.probeLogicalX, 0);
    return scrollCap_ ? std::string() : scrollCapLast_;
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
        if (!png.empty()) clipboardCopy({{"image/png", png}}, "stillwater.screenshot");
    }
}

// The editor while it shows a capture going on: Stop keeps what's there, closing it drops it.
void Interface::scrollCapEditorAction(const std::string &verb) {
    if (!scrollCap_ || !scrollCap_->ui) return;
    if (verb == "stop") scrollCapFinish("stopped", true);
    else if (verb == "closed") scrollCapFinish("cancelled, nothing kept", false);
}

void Interface::scrollCapUiProgress() {
#ifdef MYSHELL_HAVE_SKIA
    if (!scrollCap_) return;
    ScrollCapture &c = *scrollCap_;
    const bool tiles = c.phase == ScrollCapture::Phase::Tiles;
    const bool capturing = c.phase == ScrollCapture::Phase::Capture || tiles;
    const sw::vision::ImageView v = tiles ? c.scan.mosaic().view() : c.stitch.view();
    if (!c.ui) {
        if (scrollCapUi_) scrollCapUi_->progress(tiles ? v.h : c.stitch.height(), capturing);
        return;
    }
    if (!shotEditor_ || !capturing) return;
    // The picture so far, borrowed: the stitcher keeps its rows in place until take() (finish replaces
    // it first); the mosaic's body moves when it grows, so it's given again after every picture fed.
    if (v.w <= 0 || v.h <= 0) return;
    const SkImageInfo info = SkImageInfo::Make(v.w, v.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    shotEditor_->setImage(SkImages::RasterFromPixmap(SkPixmap(info, v.px, size_t(v.stride)), nullptr, nullptr));
    shotEditor_->setStatus(tiles ? "Capturing\xE2\x80\xA6 " + std::to_string(v.w) + " \xC3\x97 " + std::to_string(v.h) + " px"
                                 : "Capturing\xE2\x80\xA6 " + std::to_string(v.h) + " px");
#endif
}

#ifdef MYSHELL_HAVE_SKIA
namespace {
// Owned pixels as an image, without a copy.
sk_sp<SkImage> imageOwning(sw::vision::Image &&img) {
    if (img.w <= 0 || img.h <= 0) return nullptr;
    auto *px = new std::vector<uint8_t>(std::move(img.px));
    sk_sp<SkData> data = SkData::MakeWithProc(px->data(), px->size(), [](const void *, void *ctx) { delete static_cast<std::vector<uint8_t> *>(ctx); }, px);
    const SkImageInfo info = SkImageInfo::Make(img.w, img.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    return SkImages::RasterFromData(info, std::move(data), size_t(img.w) * 4);
}
}  // namespace

// The picker's capture ends: the tall picture stays in the editor (its tools on), or the editor
// goes and the picker's pill says why there is none.
void Interface::scrollCapFinishUi(const std::string &why, bool keep) {
    const bool have = keep && scrollCapHasPicture();
    if (!have) {
        // Its borrowed picture goes with it, before the stitcher does.
        if (shotEditor_ && shotEditor_->busy()) shotEditor_->close();
        std::string said = why.empty() ? why : std::string(1, char(std::toupper((unsigned char)why[0]))) + why.substr(1);
        if (scrollCapUi_ && keep) scrollCapUi_->done(false, said);
        scrollCapLast_ = why;
        return;
    }
    sw::vision::Image img = scrollCapPicture();
    const int w = img.w, h = img.h;
    const std::string size = std::to_string(w) + " \xC3\x97 " + std::to_string(h) + " px";
    std::string said = size;
    if (why == "the end") said += ", to the end";
    else if (why == "the cap") said += " (the size limit)";
    else if (why.rfind("lost track", 0) == 0) said += " (the page changed as it scrolled)";
    if (shotEditor_ && shotEditor_->busy()) {
        shotEditor_->setImage(imageOwning(std::move(img)));
        shotEditor_->ready(said);
    }
    scrollCapLast_ = "in the editor (" + std::to_string(w) + "x" + std::to_string(h) + ", " + why + ")";
}
#endif

void Interface::scrollCapStop() {
    if (scrollCapPickTimer_) host.timerCancel(scrollCapPickTimer_), scrollCapPickTimer_ = 0;
    if (scrollCap_) scrollCapFinish("the plugin reloaded, nothing saved", false);
    scrollCapLift();
}

}  // namespace stillwater::iface
