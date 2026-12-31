// The overview's monitor previews: zoomed out, every extra monitor
// (roles/extra_outputs.cpp) as a small picture of itself beside the strip,
// all at one scale, in a line along the strip in the order the monitors are
// arranged:
//  - a column strip (the side bar, the islands) moves left, the previews down
//    the right side under the monitors' symbolic; a row strip (the top and
//    bottom bars) moves down, the previews along the top, left of it
//    (overviewParams() asks outPreviewBoxes() for the room);
//  - each shows its monitor's wallpaper and windows. A window's picture is a
//    SNAPSHOT node, taken again after its commits and its subsurfaces'
//    (onWindowContent: Firefox's content, a player's video), at most every
//    kShotMs. An older core doesn't tell of the subsurfaces': every kRefreshMs
//    regardless, there;
//  - the pointer over one (or over its symbol, or on the monitor itself)
//    lights it and its symbol, and the window under it on both;
//  - a click on a window goes to it, elsewhere on a preview to that monitor's
//    last used window; a window pressed and moved is carried off it as off
//    the monitor (roles/tile_drag.cpp); one carried over it shows the tiles as
//    the drop would leave them, and lands from the pointer into its tile.
// The nodes are there only while the view is zoomed out.

#include "interface.hpp"
#include "ui/picture.hpp"
#include "ui/draw_util.hpp"
#include "ui/kit/palette.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::iface {

namespace {
constexpr int kMargin = 28;        // from the screen's edges (the symbolic's)
constexpr int kGap = 24;           // between the previews and the symbolic
constexpr int kBetween = 20;       // between two previews
constexpr float kAcross = 0.20f;   // how much of the screen they take across the strip, at most
constexpr float kAlong = 0.42f;    // one preview's most along it
constexpr float kRadius = 10.f;
constexpr float kSlide = 0.25f;    // in from the edge with the zoom: this much of its size
constexpr float kLift = 0.02f;     // over the windows, under anything carried and the popouts
constexpr uint32_t kShotMs = 33, kRefreshMs = 250;
constexpr int kWallPx = 1024;      // the wallpaper kept for them, its longer side
constexpr float kCardPx = 128.f;   // the carried card (tile_drag.cpp's)

bool inside(const ms_frect &r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
bool same(const ms_frect &a, const ms_frect &b) {
    return std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f && std::abs(a.w - b.w) < 0.01f && std::abs(a.h - b.h) < 0.01f;
}
}  // namespace

// ---- where they are ----------------------------------------------------------

// Each extra monitor's preview at rest zoomed out (main px), in their order
// along the strip. Empty without extra monitors, or without room.
std::vector<std::pair<uint32_t, ms_frect>> Interface::outPreviewBoxes() const {
    const ms_rect sym = outSymbolsBox();
    if (sym.w <= 0) return {};
    std::vector<const OutputInfo *> outs;
    for (auto &o : world.outputs)
        if (!o.primary && o.rect.w > 0 && o.rect.h > 0) outs.push_back(&o);
    if (outs.empty()) return {};
    const StripAxis ax = axis();
    std::sort(outs.begin(), outs.end(), [&](const OutputInfo *a, const OutputInfo *b) {
        const int aa = ax.along(a->rect.x, a->rect.y), ba = ax.along(b->rect.x, b->rect.y);
        const int ac = ax.across(a->rect.x, a->rect.y), bc = ax.across(b->rect.x, b->rect.y);
        return aa != ba ? aa < ba : ac != bc ? ac < bc : a->id < b->id;
    });
    const ms_rect u = world.output.usable.w > 0 ? world.output.usable : world.output.rect;
    const float L = static_cast<float>(ax.length(world.output.rect)), B = static_cast<float>(ax.breadth(world.output.rect));
    // Along the strip: below the symbolic (column), left of it (row).
    const float from = ax.row ? u.x + kMargin : sym.y + sym.h + kGap;
    const float to = ax.row ? sym.x - kGap : u.y + u.h - kMargin;
    const float room = to - from - kBetween * static_cast<float>(outs.size() - 1);
    if (room < 40.f) return {};
    float sum = 0.f, longest = 1.f, broadest = 1.f;
    for (const OutputInfo *o : outs) {
        sum += ax.length(o->rect);
        longest = std::max(longest, static_cast<float>(ax.length(o->rect)));
        broadest = std::max(broadest, static_cast<float>(ax.breadth(o->rect)));
    }
    const float k = std::min({B * kAcross / broadest, L * kAlong / longest, room / sum});
    const float total = sum * k + kBetween * static_cast<float>(outs.size() - 1);
    // On the middle of the workspace in view, as far as the room goes.
    const float middle = ax.row ? u.x + u.w / 2.f : u.y + u.h / 2.f;
    float at = std::clamp(middle - total / 2.f, from, std::max(from, to - total));
    std::vector<std::pair<uint32_t, ms_frect>> out;
    for (const OutputInfo *o : outs) {
        const float w = o->rect.w * k, h = o->rect.h * k;
        out.emplace_back(o->id, ax.row ? ms_frect{at, static_cast<float>(sym.y), w, h} : ms_frect{static_cast<float>(u.x + u.w - kMargin) - w, at, w, h});
        at += (ax.row ? w : h) + kBetween;
    }
    return out;
}

// The preview there (0 if none), and where on its monitor (that monitor's px).
uint32_t Interface::outPreviewAt(double x, double y, double *lx, double *ly) const {
    if (!ownsOverview_ || world.outputs.size() < 2 || viewProgress() < 0.5f) return 0;
    for (auto &[id, b] : outPreviewBoxes()) {
        if (!inside(b, x, y)) continue;
        const OutputInfo *o = world.extraOutput(id);
        if (!o) return 0;
        if (lx) *lx = (x - b.x) * o->rect.w / b.w;
        if (ly) *ly = (y - b.y) * o->rect.h / b.h;
        return id;
    }
    return 0;
}

// Zoomed out, the extra monitor a screen point stands for: its preview, or its symbol.
uint32_t Interface::outStandInAt(double x, double y, double *lx, double *ly) const {
    if (const uint32_t id = outPreviewAt(x, y, lx, ly)) return id;
    return outSymbolAt(x, y, lx, ly);
}

// The windows a monitor shows, bottom first, each in its px.
std::vector<std::pair<uint64_t, ms_rect>> Interface::outShownWindows(uint32_t id) const {
    std::vector<std::pair<uint64_t, ms_rect>> tiled, floating, covering;
    for (auto &[wid, w] : world.windows) {
        const uint32_t in = outputOf(wid);
        if ((in ? in : w.output) != id || !w.mapped() || w.minimized() || pips_.count(wid)) continue;
        if (w.fullscreen() || w.maximized()) covering.emplace_back(wid, windowBox(w));
        else if (w.floating()) floating.emplace_back(wid, w.rect);
        else tiled.emplace_back(wid, windowBox(w));
    }
    tiled.insert(tiled.end(), floating.begin(), floating.end());
    tiled.insert(tiled.end(), covering.begin(), covering.end());
    return tiled;
}

uint64_t Interface::outShownWindowAt(uint32_t id, double lx, double ly) const {
    uint64_t hit = 0;
    for (auto &[wid, r] : outShownWindows(id))
        if (lx >= r.x && ly >= r.y && lx < r.x + r.w && ly < r.y + r.h) hit = wid;
    return hit;
}

// `r` (monitor `id`'s px) on its preview.
ms_frect Interface::outPreviewRect(uint32_t id, const ms_rect &r) const {
    const OutputInfo *o = world.extraOutput(id);
    if (o)
        for (auto &[bid, b] : outPreviewBoxes())
            if (bid == id) {
                const float k = b.w / o->rect.w;
                return {b.x + r.x * k, b.y + r.y * k, r.w * k, r.h * k};
            }
    return {};
}

// ---- pointed at ----------------------------------------------------------------

// The monitor (and its window) the pointer means in the zoomed-out view with
// nothing carried; a carried window's target is outHover_'s.
void Interface::outPointed(uint32_t &output, uint64_t &window) const {
    output = 0;
    window = 0;
    if (!viewAimedOut() || drag_.phase == Drag::Dragging) return;
    double lx = 0, ly = 0;
    if (const OutputInfo *o = pointerOutput()) {
        output = o->id;
        lx = pointerX_ - o->rect.x, ly = pointerY_ - o->rect.y;
    } else if (!outPointShell_) {
        output = outStandInAt(pointerX_, pointerY_, &lx, &ly);
    }
    if (output) window = outShownWindowAt(output, lx, ly);
}

void Interface::outPreviewPointer() {
    if (world.outputs.size() < 2) return;
    // Asked here only, and kept: pointer_focus() takes the core's pointer lock, which is held
    // through grab_end() (asked there, the compositor hangs), and the sync runs from a drop too.
    outPointShell_ = viewAimedOut() && drag_.phase != Drag::Dragging && host.pointerFocus() != 0;
    uint32_t o = 0;
    uint64_t w = 0;
    outPointed(o, w);
    if (o != outPoint_ || w != outPointWin_) outSymbolsSync();
}

// A click on a preview (the press's window `pressed`, 0: none): to that
// window; elsewhere on it, the monitor's last used one. False: not on one.
bool Interface::outPreviewClick(double x, double y, uint64_t pressed) {
    double lx = 0, ly = 0;
    const uint32_t id = outPreviewAt(x, y, &lx, &ly);
    if (!id) return false;
    uint64_t to = outShownWindowAt(id, lx, ly);
    if (to != pressed) return true;  // let go of somewhere else: nothing
    if (!to) {
        const auto shown = outShownWindows(id);
        for (uint64_t w : focusOrder_) {
            if (std::none_of(shown.begin(), shown.end(), [&](auto &p) { return p.first == w; })) continue;
            to = w;
            break;
        }
        if (!to && !shown.empty()) to = shown.back().first;
    }
    closeOverview();
    if (to) host.activate(to);
    return true;
}

// ---- the wallpaper ---------------------------------------------------------------

// Decoded and shrunk once per wallpaper, on a thread of its own (a 4K picture
// takes longer than a frame); outPreviewTimer() takes it.
void Interface::outWallLoad() {
    if (outWall_.path == shownWallpaper_ || outWall_.thread.joinable()) return;
    outWall_.path = shownWallpaper_;
    outWall_.px.clear();
    ++outWall_.serial;
    if (outWall_.path.empty()) return;  // the core's built-in one: the theme's gradient stands in
    outWall_.done = false;
    outWall_.thread = std::thread([this, path = outWall_.path] {
        const sk_sp<SkImage> img = ui::picture::ofFile(path, {.most = kWallPx});
        if (img && img->width() > 0 && img->height() > 0) {
            const float s = std::min(1.f, float(kWallPx) / std::max(img->width(), img->height()));
            const int w = std::max(1, int(std::lround(img->width() * s))), h = std::max(1, int(std::lround(img->height() * s)));
            const SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
            std::vector<uint8_t> px(size_t(w) * h * 4);
            if (const sk_sp<SkSurface> surf = SkSurfaces::WrapPixels(info, px.data(), size_t(w) * 4)) {
                surf->getCanvas()->drawImageRect(img, SkRect::MakeWH(float(w), float(h)), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
                outWall_.loaded = std::move(px);
                outWall_.loadedW = w;
                outWall_.loadedH = h;
            }
        }
        outWall_.done = true;
    });
}

// The wallpaper as that monitor shows it (filling it, centred), on its desk node.
void Interface::outDeskPaint(OutPreview &p, const ms_frect &box) {
    const float scale = world.output.scale > 0 ? world.output.scale : 1.f;
    const int w = std::max(1, int(std::lround(box.w * scale))), h = std::max(1, int(std::lround(box.h * scale)));
    if (p.deskW == w && p.deskH == h && p.deskSerial == outWall_.serial && (!outWall_.px.empty() || p.deskOf == splash_)) return;
    std::vector<uint8_t> px;
    if (outWall_.px.empty()) {
        px = renderGradient(splash_, w, h);
    } else {
        const SkPixmap from(SkImageInfo::Make(outWall_.w, outWall_.h, kRGBA_8888_SkColorType, kPremul_SkAlphaType), outWall_.px.data(), size_t(outWall_.w) * 4);
        const sk_sp<SkImage> img = SkImages::RasterFromPixmap(from, nullptr, nullptr);
        px.resize(size_t(w) * h * 4);
        const sk_sp<SkSurface> surf = SkSurfaces::WrapPixels(SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType), px.data(), size_t(w) * 4);
        if (!img || !surf) return;
        const float s = std::min(float(outWall_.w) / w, float(outWall_.h) / h);
        const SkRect src = SkRect::MakeXYWH((outWall_.w - w * s) / 2, (outWall_.h - h * s) / 2, w * s, h * s);
        surf->getCanvas()->drawImageRect(img, src, SkRect::MakeWH(float(w), float(h)), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr,
                                         SkCanvas::kStrict_SrcRectConstraint);
    }
    host.nodePixels(p.desk, w, h, px.data());
    p.deskW = w;
    p.deskH = h;
    p.deskSerial = outWall_.serial;
    p.deskOf = splash_;
}

// ---- drawn -----------------------------------------------------------------------

void Interface::outPreviewDrop(OutPreview &p) {
    for (ms_handle n : {p.desk, p.ring, p.winRing})
        if (n) host.nodeDestroy(n);
    for (auto &[id, w] : p.wins) host.nodeDestroy(w.node);
    for (auto &[id, n] : p.outlines) host.nodeDestroy(n);
    p = OutPreview{};
}

void Interface::outPreviewsClear() {
    for (auto &[id, p] : outPreviews_) outPreviewDrop(p);
    outPreviews_.clear();
    for (ms_handle *t : {&outShotTimer_, &outRefreshTimer_})
        if (*t) {
            host.timerCancel(*t);
            *t = 0;
        }
}

// With the plugin's code going: the thread's is some of it.
void Interface::outPreviewsUnload() {
    outPreviewsClear();
    if (outWall_.thread.joinable()) outWall_.thread.join();
}

// The previews as things stand, with the symbolic (outSymbolsSync): on the
// zoom's progress, in from their edge.
void Interface::outPreviewsSync() {
    const float open = ownsOverview_ ? viewProgress() : 0.f;
    const auto boxes = open > 0.f ? outPreviewBoxes() : std::vector<std::pair<uint32_t, ms_frect>>{};
    if (boxes.empty()) {
        if (!outPreviews_.empty()) outPreviewsClear();
        return;
    }
    for (auto it = outPreviews_.begin(); it != outPreviews_.end();) {
        if (std::any_of(boxes.begin(), boxes.end(), [&](auto &b) { return b.first == it->first; })) {
            ++it;
            continue;
        }
        outPreviewDrop(it->second);
        it = outPreviews_.erase(it);
    }
    outWallLoad();
    const bool row = axis().row;
    const bool carrying = drag_.phase == Drag::Dragging;
    const float z = heights_.window + kLift;
    const ui::kit::Palette &P = themePalette();
    const ui::Rgba tint = P.primary;
    for (auto &[id, b] : boxes) {
        const OutputInfo *o = world.extraOutput(id);
        if (!o) continue;
        OutPreview &p = outPreviews_[id];
        const float k = b.w / o->rect.w;
        const float off = (1.f - open) * kSlide * (row ? b.h : b.w);
        const ms_frect box{b.x + (row ? 0.f : off), b.y - (row ? off : 0.f), b.w, b.h};
        // Moving with the zoom everything is placed; held still, it springs.
        const bool moved = !same(box, p.box) || open != p.open;
        auto map = [&](const ms_rect &r) { return ms_frect{box.x + r.x * k, box.y + r.y * k, r.w * k, r.h * k}; };
        auto make = [&](uint32_t kind, float lift) {
            const ms_handle n = host.nodeCreate(kind);
            host.nodeSet(n, Node().screen().z(z + lift).shadow(false).rim(false).catchPointer(false).opacity(0.f).instant());
            return n;
        };
        if (!p.desk) {
            p.desk = make(MS_NODE_SNAPSHOT, 0.f);
            host.nodeSet(p.desk, Node().radius(kRadius).shadow(true).rim(true)
                                     .color(P.surfaceContainerHighest.r, P.surfaceContainerHighest.g, P.surfaceContainerHighest.b, 1.f).instant());
            p.ring = make(MS_NODE_OUTLINE, 0.008f);
            host.nodeSet(p.ring, Node().radius(kRadius).color(tint.r, tint.g, tint.b, 1.f).color2(0, 0, 0, 0.25f).ring(3.f).instant());
            p.winRing = make(MS_NODE_OUTLINE, 0.007f);
            host.nodeSet(p.winRing, Node().radius(5.f).color(tint.r, tint.g, tint.b, 1.f).color2(0, 0, 0, 0.25f).ring(2.f).instant());
        }
        if (moved) {
            host.nodeSet(p.desk, Node().rectF(box.x, box.y, box.w, box.h).opacity(open).instant());
            host.nodeSet(p.ring, Node().rectF(box.x, box.y, box.w, box.h).instant());
        }
        outDeskPaint(p, b);
        const bool lit = id == outHover_ || id == outLit_ || id == outPoint_;
        if (moved || lit != p.lit) host.nodeSet(p.ring, Node().opacity(lit ? open : 0.f).curve(MS_CURVE_WINDOW_FADE));
        p.lit = lit;

        // Its windows; the one carried is in the hand.
        const auto shown = outShownWindows(id);
        for (auto it = p.wins.begin(); it != p.wins.end();) {
            if (std::any_of(shown.begin(), shown.end(), [&](auto &s) { return s.first == it->first; })) {
                ++it;
                continue;
            }
            host.nodeDestroy(it->second.node);
            it = p.wins.erase(it);
        }
        bool pointed = false;
        int level = 0;
        for (auto &[wid, r] : shown) {
            OutPreview::Win &w = p.wins[wid];
            const ms_frect at = map(r);
            const float lift = 0.0005f * static_cast<float>(std::min(++level, 12));
            const bool fresh = !w.node;
            if (fresh) {
                w.node = make(MS_NODE_SNAPSHOT, lift);
                host.nodeSet(w.node, Node().radius(std::max(3.f, windowRadius() * k)).instant());
            } else if (lift != w.lift) {
                host.nodeSet(w.node, Node().z(z + lift).instant());
            }
            w.lift = lift;
            if (fresh) outPreviewShot(wid, w);
            const bool held = carrying && wid == drag_.win;
            // Just dropped: from the card under the pointer into its tile.
            const bool landing = !held && (w.held || fresh) && drag_.phase == Drag::Landing && wid == drag_.win && !pointerOutput();
            if (landing)
                host.nodeSet(w.node, Node().rectF(float(pointerX_) - kCardPx / 2, float(pointerY_) - kCardPx / 2, kCardPx, kCardPx).instant());
            if (landing) host.nodeSet(w.node, Node().rectF(at.x, at.y, at.w, at.h).curve(MS_CURVE_HERO, true));
            else if (moved || fresh || w.held != held) host.nodeSet(w.node, Node().rectF(at.x, at.y, at.w, at.h).instant());
            else if (!same(at, w.rect)) host.nodeSet(w.node, Node().rectF(at.x, at.y, at.w, at.h).curve(MS_CURVE_WINDOW_RESIZE));
            if (moved || fresh || w.held != held) host.nodeSet(w.node, Node().opacity(held ? 0.f : open).instant());
            w.rect = at;
            w.held = held;
            if (wid == outPointWin_ && id == outPoint_) {
                pointed = true;
                host.nodeSet(p.winRing, Node().rectF(at.x, at.y, at.w, at.h).instant());
            }
        }
        if (moved || pointed != p.winLit) host.nodeSet(p.winRing, Node().opacity(pointed ? open : 0.f).curve(MS_CURVE_WINDOW_FADE));
        p.winLit = pointed;
        p.box = box;
        p.open = open;

        // A window carried over it: the tiles as the drop would leave them
        // (the same outlines are on the monitor itself: dragOutlines).
        std::vector<std::pair<uint64_t, ms_rect>> drop;
        if (carrying && drag_.target == Drag::Output && drag_.targetOutput == id) drop = outPreview(id);
        for (auto it = p.outlines.begin(); it != p.outlines.end();) {
            if (std::any_of(drop.begin(), drop.end(), [&](auto &d) { return d.first == it->first; })) {
                ++it;
                continue;
            }
            host.nodeDestroy(it->second);
            it = p.outlines.erase(it);
        }
        for (auto &[wid, r] : drop) {
            const ms_frect at = map(r);
            const bool self = wid == drag_.win;
            auto it = p.outlines.find(wid);
            if (it == p.outlines.end()) {
                const ms_handle n = make(MS_NODE_OUTLINE, self ? 0.0095f : 0.009f);
                host.nodeSet(n, Node().rectF(at.x, at.y, at.w, at.h).radius(5.f).color(tint.r, tint.g, tint.b, self ? 1.f : 0.6f)
                                    .color2(0, 0, 0, 0.25f).ring(self ? 3.f : 2.f).instant());
                p.outlines[wid] = n;
                host.nodeSet(n, Node().opacity(1.f).curve(MS_CURVE_WINDOW_FADE));
            } else {
                host.nodeSet(it->second, Node().rectF(at.x, at.y, at.w, at.h).curve(moved ? MS_CURVE_INSTANT : MS_CURVE_WINDOW_RESIZE));
            }
        }
    }
    const bool any = std::any_of(outPreviews_.begin(), outPreviews_.end(), [](auto &p) { return !p.second.wins.empty(); });
    if (((any && !host.tellsWindowContent()) || outWall_.thread.joinable()) && !outRefreshTimer_) outRefreshTimer_ = host.timerStart(kRefreshMs, true);
}

// ---- kept current ------------------------------------------------------------------

void Interface::outPreviewShot(uint64_t id, OutPreview::Win &w) {
    auto it = world.windows.find(id);
    if (it == world.windows.end() || !w.node) return;
    host.nodeSnapshot(w.node, it->second.surface);
    w.dirty = false;
    w.shot = std::chrono::steady_clock::now();
}

void Interface::outPreviewCommit(ms_handle surface) {
    for (auto &[id, p] : outPreviews_)
        for (auto &[wid, w] : p.wins) {
            auto it = world.windows.find(wid);
            if (it != world.windows.end() && it->second.surface == surface) return outPreviewDirty(wid);
        }
}

void Interface::outPreviewDirty(uint64_t window) {
    for (auto &[id, p] : outPreviews_)
        if (auto w = p.wins.find(window); w != p.wins.end()) {
            w->second.dirty = true;
            if (!outShotTimer_) outShotTimer_ = host.timerStart(kShotMs, false);
            return;
        }
}

void Interface::onWindowContent(uint64_t window) {
    quiet_ = true;
    if (!outPreviews_.empty()) outPreviewDirty(window);
    if (growths_.empty()) return;
    if (auto w = world.windows.find(window); w != world.windows.end()) growthDrew(w->second.surface);
}

bool Interface::outPreviewTimer(ms_handle t) {
    if (!t || (t != outShotTimer_ && t != outRefreshTimer_)) return false;
    const bool refresh = t == outRefreshTimer_;
    if (!refresh) outShotTimer_ = 0;
    if (refresh && outWall_.thread.joinable() && outWall_.done) {
        outWall_.thread.join();
        outWall_.px = std::move(outWall_.loaded);
        outWall_.loaded.clear();
        outWall_.w = outWall_.loadedW;
        outWall_.h = outWall_.loadedH;
        ++outWall_.serial;
        outPreviewsSync();
    }
    if (refresh && host.tellsWindowContent()) {  // it was for the wallpaper only
        if (!outWall_.thread.joinable()) {
            host.timerCancel(outRefreshTimer_);
            outRefreshTimer_ = 0;
        }
        return true;
    }
    bool left = false;  // in the hand: taken once it's back
    const auto now = std::chrono::steady_clock::now();
    for (auto &[id, p] : outPreviews_)
        for (auto &[wid, w] : p.wins) {
            left |= w.held && w.dirty;
            if (!w.held && (refresh ? now - w.shot > std::chrono::milliseconds(kRefreshMs / 2) : w.dirty)) outPreviewShot(wid, w);
        }
    if (left && !outShotTimer_) outShotTimer_ = host.timerStart(kRefreshMs, false);
    return true;
}

// msg plugin outputs: where each preview is and what it shows.
std::string Interface::outPreviewStatus() const {
    std::ostringstream s;
    for (auto &[id, p] : outPreviews_) {
        s << "preview " << id << ' ' << std::lround(p.box.x) << ' ' << std::lround(p.box.y) << ' ' << std::lround(p.box.w) << ' ' << std::lround(p.box.h)
          << " lit " << p.lit << " outlines " << p.outlines.size() << " windows";
        for (auto &[wid, w] : p.wins)
            s << ' ' << wid << '@' << std::lround(w.rect.x) << ',' << std::lround(w.rect.y) << ',' << std::lround(w.rect.w) << ',' << std::lround(w.rect.h);
        s << '\n';
    }
    if (!outPreviews_.empty()) s << "pointed " << outPoint_ << ' ' << outPointWin_ << " hover " << outHover_ << '\n';
    return s.str();
}

}  // namespace stillwater::iface
