// Picture-in-picture windows (the original's pip.cpp): the browsers' own
// video PiP windows and the shell's player, as item properties: out of the
// tiling, fixed to the screen (on every workspace), at PiP height (level
// 1.5, over the windows and the chrome, under popouts), at the remembered
// spot and size ($XDG_CONFIG_HOME/myshell/pip.conf, "x y w h", shared with
// the original) or 30 % of the screen's width in the bottom-right corner.
// It folds away (its box closing to nothing) while the overview is open, covers the screen while
// fullscreen, and the user moves it through the client's own move requests
// (the plugin carries it; dropped, it's kept on screen and remembered).
// A player's controls window ("<app id>-overlay", same process) sits
// exactly over its video, just above it.
// Which windows: title "Picture-in-Picture" / "Picture in picture" from a
// browser (Chrome's has no app id: one with a browser window in the same
// process counts), app id "myshell-pip", every window of myshell-player.
// Its controls window hides and shows by unmapping and mapping (the skin
// fades its controls first): no open or close motion for it, it just goes.
// Resized from its edges (the client's resize request), keeping its shape.
//
// Plugin apps (docs/plugins.md) whose first window asks for the PiP layer (manifest
// `"layer": "pip"`) share the layer: screen-fixed on every workspace, over the windows, folding with
// the overview, moved by their own header (begin-move) and resized from their edges (any shape, from
// the manifest's minimum; not one with resizable false). Their box is the app's (ext::Host::appPlace:
// where it last closed, beside the bar button that started it, or centred), not the video box, and
// place "last" is remembered per app as it is dropped (app-places.conf), never in pip.conf.

#include "interface.hpp"
#include "util/config.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>

namespace stillwater::iface {

namespace {
constexpr double kDefaultWidthFraction = 0.3, kMaxScreenFraction = 0.9;
constexpr int kDefaultMargin = 24;
constexpr float kPipLevel = 1.5f;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}
bool startsWith(const std::string &s, const char *p) { return s.rfind(p, 0) == 0; }
bool isBrowserAppId(const std::string &a) {
    return startsWith(a, "firefox") || startsWith(a, "org.mozilla.firefox") || startsWith(a, "ffpwa-") || startsWith(a, "librewolf") ||
           startsWith(a, "chromium") || startsWith(a, "brave") || a.find("chrome") != std::string::npos;
}
bool isPipTitle(const std::string &t) { return t.find("picture-in-picture") == 0 || t.find("picture in picture") == 0; }
// /proc/<pid>/comm, not the exe link: that one only its own user (or root) may read, and the
// compositor runs as its own account while people's apps run as them (phase 7). "myshell-player"
// fits comm's 15 characters.
bool isPlayerProcess(uint32_t pid) {
    if (!pid) return false;
    std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
    std::string comm;
    return std::getline(f, comm) && comm == "myshell-player";
}
}  // namespace

bool Interface::pipMatches(const Window &w) const {
    if (pipApps_.count(w.id)) return true;
    const std::string appId = lower(w.appId), title = lower(w.title);
    if (appId == "myshell-pip" || isPlayerProcess(w.pid)) return true;
    if (!isPipTitle(title)) return false;
    if (appId == "myshell-watchlist" || isBrowserAppId(appId)) return true;
    if (!appId.empty() || !w.pid) return false;
    for (auto &[id, o] : world.windows)
        if (o.id != w.id && o.pid == w.pid && isBrowserAppId(lower(o.appId))) return true;
    return false;
}

// The video a player's controls window goes over (0: it's no overlay).
uint64_t Interface::pipVideoFor(const Window &w) const {
    const std::string a = lower(w.appId);
    const std::string suffix = "-overlay";
    if (a.size() <= suffix.size() || a.compare(a.size() - suffix.size(), suffix.size(), suffix) != 0) return 0;
    const std::string video = a.substr(0, a.size() - suffix.size());
    for (auto &[id, o] : world.windows)
        if (o.id != w.id && o.pid == w.pid && lower(o.appId) == video) return id;
    return 0;
}

std::string Interface::pipConfPath() const { return accountConfigPath("pip.conf"); }

ms_rect Interface::pipBox(const Window &w) const {
    const ms_rect u = world.output.usable, s = world.output.rect;
    if (auto a = pipApps_.find(w.id); a != pipApps_.end()) {
        // An app's: where it is (or was placed), kept on screen at its own size.
        auto r = pipRects_.find(w.id);
        ms_rect b = r != pipRects_.end() ? r->second : a->second.rect;
        b.x = std::clamp(b.x, 0, std::max(0, s.w - b.w));
        b.y = std::clamp(b.y, 0, std::max(0, s.h - b.h));
        return b;
    }
    ms_rect b = pipSaved_;
    if (b.w <= 0 || b.h <= 0) {
        // A video's shape (the window's own rect is still a tile's here).
        const double aspect = 16.0 / 9.0;
        b.w = static_cast<int>(s.w * kDefaultWidthFraction);
        b.h = static_cast<int>(std::lround(b.w / aspect));
        b.x = u.x + u.w - b.w - kDefaultMargin;
        b.y = u.y + u.h - b.h - kDefaultMargin;
    }
    b.w = std::min(b.w, static_cast<int>(s.w * kMaxScreenFraction));
    b.h = std::min(b.h, static_cast<int>(s.h * kMaxScreenFraction));
    // On screen.
    b.x = std::clamp(b.x, 0, std::max(0, s.w - b.w));
    b.y = std::clamp(b.y, 0, std::max(0, s.h - b.h));
    return b;
}

// Where a PiP video is now: the screen while fullscreen, else its box.
ms_rect Interface::pipRectNow(const Window &w) {
    if (w.fullscreen()) return {0, 0, world.output.rect.w, world.output.rect.h};
    return pipRects_.count(w.id) ? pipRects_[w.id] : (pipRects_[w.id] = pipBox(w));
}

// A window is (still) PiP: its item, and the overlay over it. Both are
// rounded like any window (square fullscreen); the overlay is exactly the
// video's box, fullscreen too, so its controls (and where they take the
// pointer) are where they're drawn.
void Interface::applyPip(const Window &w) {
    pips_.insert(w.id);
    const float z = heights_.zFor(kPipLevel);
    if (const uint64_t video = pipVideoFor(w)) {
        auto v = world.windows.find(video);
        if (v != world.windows.end()) {
            const ms_rect r = pipRectNow(v->second);
            const float radius = v->second.fullscreen() ? 0.f : windowRadius();
            host.item(w.surface, Item().space(MS_SPACE_SCREEN).rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).radius(radius).z(z + 0.01f).shadow(false));
            pipFold(w, r);
        }
        return;
    }
    const ms_rect r = pipRectNow(w);
    const float radius = w.fullscreen() ? 0.f : windowRadius();
    host.item(w.surface, Item().space(MS_SPACE_SCREEN).rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).radius(radius).z(z).shadow(!w.fullscreen()));
    pipFold(w, r);
    // Its overlay follows.
    for (auto &[id, o] : world.windows)
        if (pipVideoFor(o) == w.id) applyPip(o);
}

// Every window event: a window that turns out to be PiP (also by a title
// that came late) leaves the tiling; one that stops being PiP gets it back.
bool Interface::pipWindow(uint32_t what, const Window &w) {
    if (what == MS_REMOVED) {
        if (auto a = pipApps_.find(w.id); a != pipApps_.end()) {
            if (a->second.remember && ext_ && pipRects_.count(w.id)) ext_->rememberPlace(a->second.appId, pipRects_[w.id]);
            pipApps_.erase(a);
        }
        pips_.erase(w.id);
        pipRects_.erase(w.id);
        pipFolded_.erase(w.id);
        pipUnfolding_.erase(w.id);
        return false;
    }
    // A plugin app's window on the PiP layer: placed once, when it first shows up.
    if (ext_ && !pipApps_.count(w.id) && w.appId.rfind("sw.", 0) == 0) {
        if (auto a = ext_->appPlace(w, false); a && a->pip) {
            a = ext_->appPlace(w, true);  // the opener is used up
            appMorphNote(w, *a);
            pipApps_[w.id] = *a;
            pipRects_[w.id] = a->rect;
        }
    }
    if (!pipMatches(w)) {
        if (pips_.erase(w.id)) {
            host.item(w.surface, Item().reset(MS_ITEM_SPACE | MS_ITEM_RECT | MS_ITEM_CONFIGURE | MS_ITEM_Z | MS_ITEM_OPACITY));
            if (pipFolded_.erase(w.id) + pipUnfolding_.erase(w.id)) host.itemReveal(w.surface, nullptr);
        }
        return false;
    }
    applyPip(w);
    return true;
}

// Folded away while the overview is open: its box closes to nothing at its
// centre, the content covered by the edge, and opens again when it shuts.
// Only when that changes (a running fold isn't restarted).
void Interface::pipFold(const Window &w, const ms_rect &r) {
    const bool fold = viewAimedOut();
    if (fold == (pipFolded_.count(w.id) > 0)) return;
    if (fold) pipFolded_.insert(w.id);
    else pipFolded_.erase(w.id);
    if (fold) pipUnfolding_.erase(w.id);
    else pipUnfolding_.insert(w.id);
    if (!host.canReveal()) {
        host.item(w.surface, Item().opacity(fold ? 0.f : 1.f).instant());
        return;
    }
    const ms_rect full{0, 0, r.w, r.h}, dot{r.w / 2, r.h / 2, 0, 0};
    const float radius = w.fullscreen() ? 0.f : windowRadius();
    ms_reveal rv{};
    rv.box = fold ? dot : full;
    rv.radius = fold ? 0.f : radius;
    rv.curve = MS_CURVE_OVERVIEW;
    host.itemReveal(w.surface, &rv);
}

// Opened back out: the reveal goes, so the item is the window's own box
// again. A reveal left on holds the box it had at the fold, surface-local:
// resized or fullscreen afterwards, the rounded box and the content no
// longer matched (square corners beside the rounded glass edge).
bool Interface::pipSettled(const Window &w) {
    if (!pipUnfolding_.erase(w.id)) return false;
    host.itemReveal(w.surface, nullptr);
    return true;
}

// The overview opened or closed: PiP windows fold with it.
void Interface::pipOverview() {
    for (uint64_t id : pips_) {
        auto it = world.windows.find(id);
        if (it == world.windows.end()) continue;
        const ms_rect r = pipRects_.count(id) ? pipRects_[id] : it->second.rect;
        pipFold(it->second, r);
        for (auto &[oid, o] : world.windows)
            if (pipVideoFor(o) == id) pipFold(o, r);
    }
}

// ---- moving it (the client's own move request) ----
// From its controls window too (the skin's drag is there): the video moves,
// the controls with it.
bool Interface::pipMoveRequest(uint64_t id) {
    if (!pips_.count(id)) return false;
    if (const uint64_t video = pipVideoFor(world.windows[id])) id = video;
    if (!pips_.count(id) || world.windows[id].fullscreen()) return false;
    pipMove_ = id;
    pipMoveFrom_ = pipRects_[id];
    pipMovePress_ = {pointerX_, pointerY_};
    return true;
}

void Interface::pipMovePointer() {
    if (!pipMove_) return;
    auto it = world.windows.find(pipMove_);
    if (it == world.windows.end()) return;
    ms_rect r = pipMoveFrom_;
    r.x += static_cast<int>(std::lround(pointerX_ - pipMovePress_.first));
    r.y += static_cast<int>(std::lround(pointerY_ - pipMovePress_.second));
    pipRects_[pipMove_] = r;
    host.item(it->second.surface, Item().rect(r.x, r.y, r.w, r.h).instant());
    for (auto &[id, o] : world.windows)
        if (pipVideoFor(o) == pipMove_) host.item(o.surface, Item().rect(r.x, r.y, r.w, r.h).instant());
}

// ---- resizing it (the client's own resize request, from its edges) ----
// The video keeps its shape; the side opposite the dragged edge stays put
// (the original's anchor), both windows asked for the new size as it goes.
bool Interface::onResizeRequest(uint64_t id, uint32_t edges) {
    if (!pips_.count(id)) return false;
    if (const uint64_t video = pipVideoFor(world.windows[id])) id = video;
    if (!pips_.count(id) || world.windows[id].fullscreen() || !edges) return true;  // a PiP never resizes otherwise
    if (auto a = pipApps_.find(id); a != pipApps_.end() && !a->second.resizable) return true;
    pipResize_ = id;
    pipResizeEdges_ = edges;
    pipMoveFrom_ = pipRects_[id];
    pipMovePress_ = {pointerX_, pointerY_};
    return true;
}

void Interface::pipResizePointer() {
    if (!pipResize_) return;
    auto it = world.windows.find(pipResize_);
    if (it == world.windows.end()) return;
    constexpr uint32_t kTop = 1, kBottom = 2, kLeft = 4, kRight = 8;
    constexpr int kMinW = 200;
    const ms_rect f = pipMoveFrom_;
    if (auto a = pipApps_.find(pipResize_); a != pipApps_.end()) {
        // An app's: any shape, each dragged edge on its own, from its minimum to the screen (less a
        // margin), the opposite side staying put.
        const int dx = static_cast<int>(std::lround(pointerX_ - pipMovePress_.first));
        const int dy = static_cast<int>(std::lround(pointerY_ - pipMovePress_.second));
        const ms_rect s = world.output.rect;
        const int minW = std::max(1, a->second.minW), minH = std::max(1, a->second.minH);
        int x0 = f.x, y0 = f.y, x1 = f.x + f.w, y1 = f.y + f.h;
        if (pipResizeEdges_ & kLeft) x0 = std::clamp(f.x + dx, 0, std::max(0, x1 - minW));
        if (pipResizeEdges_ & kRight) x1 = std::clamp(f.x + f.w + dx, x0 + minW, std::max(x0 + minW, s.w));
        if (pipResizeEdges_ & kTop) y0 = std::clamp(f.y + dy, 0, std::max(0, y1 - minH));
        if (pipResizeEdges_ & kBottom) y1 = std::clamp(f.y + f.h + dy, y0 + minH, std::max(y0 + minH, s.h));
        const ms_rect r{x0, y0, x1 - x0, y1 - y0};
        pipRects_[pipResize_] = r;
        host.item(it->second.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).instant());
        return;
    }
    const double aspect = f.h > 0 ? static_cast<double>(f.w) / f.h : 16.0 / 9.0;
    const double dx = pointerX_ - pipMovePress_.first, dy = pointerY_ - pipMovePress_.second;
    // The width each dragged edge asks for; a corner takes the larger.
    double w = f.w;
    if (pipResizeEdges_ & kRight) w = f.w + dx;
    if (pipResizeEdges_ & kLeft) w = f.w - dx;
    double fromH = f.h;
    if (pipResizeEdges_ & kBottom) fromH = f.h + dy;
    if (pipResizeEdges_ & kTop) fromH = f.h - dy;
    if (pipResizeEdges_ & (kTop | kBottom)) {
        const double wh = fromH * aspect;
        w = (pipResizeEdges_ & (kLeft | kRight)) ? std::max(w, wh) : wh;
    }
    const int maxW = static_cast<int>(world.output.rect.w * kMaxScreenFraction);
    const int maxH = static_cast<int>(world.output.rect.h * kMaxScreenFraction);
    w = std::clamp(w, static_cast<double>(kMinW), static_cast<double>(std::max(kMinW, std::min(maxW, static_cast<int>(maxH * aspect)))));
    ms_rect r;
    r.w = static_cast<int>(std::lround(w));
    r.h = static_cast<int>(std::lround(w / aspect));
    r.x = (pipResizeEdges_ & kLeft) ? f.x + f.w - r.w : f.x;
    r.y = (pipResizeEdges_ & kTop) ? f.y + f.h - r.h : f.y;
    pipRects_[pipResize_] = r;
    host.item(it->second.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).instant());
    for (auto &[id, o] : world.windows)
        if (pipVideoFor(o) == pipResize_) host.item(o.surface, Item().rect(r.x, r.y, r.w, r.h).configure(r.w, r.h).instant());
}

// Dropped: kept on screen, and remembered for the next PiP window.
bool Interface::pipGrabEnd() {
    if (!pipMove_ && !pipResize_) return false;
    const uint64_t id = pipMove_ ? pipMove_ : pipResize_;
    pipMove_ = 0;
    pipResize_ = 0;
    auto it = world.windows.find(id);
    if (it == world.windows.end()) return true;
    if (auto a = pipApps_.find(id); a != pipApps_.end()) {
        // An app's: kept on screen, remembered for the app (place "last"), pip.conf left alone.
        pipRects_[id] = pipBox(it->second);
        if (a->second.remember) ext_->rememberPlace(a->second.appId, pipRects_[id]);
        applyPip(it->second);
        return true;
    }
    pipSaved_ = pipRects_[id];
    pipRects_[id] = pipBox(it->second);
    pipSaved_ = pipRects_[id];
    std::ofstream(pipConfPath(), std::ios::trunc) << pipSaved_.x << ' ' << pipSaved_.y << ' ' << pipSaved_.w << ' ' << pipSaved_.h << '\n';
    applyPip(it->second);
    return true;
}

std::string Interface::pipMsg() const {
    std::string o;
    for (uint64_t id : pips_) {
        auto w = world.windows.find(id);
        if (w == world.windows.end()) continue;
        auto r = pipRects_.find(id);
        const ms_rect b = r != pipRects_.end() ? r->second : ms_rect{};
        auto a = pipApps_.find(id);
        o += std::to_string(id) + (a != pipApps_.end() ? " app " + a->second.appId : std::string(" video")) + " " + w->second.appId + " " +
             std::to_string(b.x) + " " + std::to_string(b.y) + " " + std::to_string(b.w) + " " + std::to_string(b.h) +
             (pipFolded_.count(id) ? " folded" : "") + (appMorphs_.count(id) && appMorphs_.at(id).opening ? " opening" : "") + "\n";
    }
    return o.empty() ? "no PiP windows\n" : o;
}

void Interface::loadPip() {
    std::ifstream in(pipConfPath());
    ms_rect b{};
    if (in >> b.x >> b.y >> b.w >> b.h && b.w > 0 && b.h > 0) pipSaved_ = b;
}

}  // namespace stillwater::iface
