// A plugin's bar style (ext_bar.hpp).
#include "ext/ext_bar.hpp"
#include "shell_ui/base/emerge.hpp"
#include "shell_ui/bar/tray_icon.hpp"

#include "ui/bar_theme.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/state_glyph.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkImage.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <ctime>
#include <time.h>
#include <deque>
#include <set>
#include <sstream>
#include <utility>

namespace stillwater::ext {

namespace {
constexpr float kGap = 8.f;  // an island card's gap off the bar
constexpr int kSealedMin = 43, kSealedMax = 64;  // a sealed bar's thickness (the built-in bottom bar: 42 at most)
constexpr int kDockMax = 88;                      // a dock's, beside a strip

// Flattening for the diff: every field, unambiguously (lengths before strings).
void put(std::string &o, const std::string &s) {
    o += std::to_string(s.size());
    o += ':';
    o += s;
}
void put(std::string &o, uint64_t v) {
    o += std::to_string(v);
    o += ';';
}
}  // namespace

std::string styleIdFor(const std::string &packageId, const std::string &styleId) {
    std::string id = "ext-";
    for (char c : packageId) id += c == '.' ? '-' : c;
    return id + "-" + styleId;
}

// ---- the registry entry ------------------------------------------------------------------------

bar::BarStyleSpec BarStyle::spec() const {
    bar::BarStyleSpec s;
    s.id = styleIdFor(inst_.id(), decl_.id);
    s.title = decl_.title.empty() ? decl_.id : decl_.title;
    s.description = decl_.description.empty() ? "From " + inst_.pkg.manifest.name : decl_.description;
    s.edge = decl_.edge == "bottom" ? bar::StyleEdge::Bottom
             : decl_.edge == "left" ? bar::StyleEdge::Left
             : decl_.edge == "right" ? bar::StyleEdge::Right
                                     : bar::StyleEdge::Top;
    s.mirrorable = decl_.mirrorable;
    s.frame = decl_.frame == "fused" ? bar::PopoutFrame::Fused : bar::PopoutFrame::Island;
    s.horizontalWorkspaces = decl_.horizontalWorkspaces;
    s.thickness = int(std::lround(decl_.thickness));
    s.position = 200;  // after the built-ins
    if (decl_.sealed || !inst_.pkg.system) {
        // Sealed (a third party's always): a bottom bar the host fills, taller than the built-in's;
        // one that lays the host's content out itself keeps the edge it asks for.
        if (!decl_.hints.layout) {
            s.edge = bar::StyleEdge::Bottom;
            s.mirrorable = false;
            s.horizontalWorkspaces = true;
        }
        s.strip = decl_.hints.layout && s.edge == bar::StyleEdge::Bottom ? decl_.hints.strip : 0;
        s.floats = decl_.hints.layout && decl_.hints.floats;
        s.flights = (decl_.hints.minimizeMs || decl_.hints.restoreMs) && (inst_.perms & plugins::PermWindowsAnimate);
        s.minThickness = kSealedMin, s.maxThickness = s.strip ? kDockMax : kSealedMax;
        s.thickness = std::clamp(s.thickness, s.minThickness, s.maxThickness);
        s.sealed = true;
    }
    s.package = inst_.id();
    s.packageName = inst_.pkg.manifest.name.empty() ? inst_.id() : inst_.pkg.manifest.name;
    return s;
}

ui::BarView *BarStyle::create(const bar::BarStyleContext &ctx) {
    if (!wakeForBar(inst_)) return nullptr;
    return new WasmBarView(ctx, inst_, decl_, spec());
}

// ---- the bar -----------------------------------------------------------------------------------

WasmBarView::WasmBarView(const bar::BarStyleContext &ctx, Instance &inst, const plugins::BarStyleDecl &d, const bar::BarStyleSpec &spec)
    : host_(ctx.host), gpu_(ctx.gpu), inst_(&inst), decl_(d), spec_(spec) {
    if (ctx.thickness > 0) spec_.thickness = std::clamp(ctx.thickness, spec.minThickness, spec.maxThickness);  // the person's height
    sealed_ = d.sealed || !inst.pkg.system;
    if (sealed_) {
        icons_ = std::make_unique<ui::AppIcons>(ctx.host, ctx.gpu, ctx.iconPath);
        if (d.edge != "bottom" && !d.hints.layout)
            inst.log(1, "bar style " + d.id + ": a sealed bar is a bottom bar (its edge \"" + d.edge + "\" is ignored; \"layout\": true places it)");
        // Told where the pointer is (hover effects, magnification) only if it can't send it anywhere.
        pointerToPlugin_ = d.hints.layout && !(inst.pkg.manifest.permissions & plugins::PermNet);
    }
    auto s = std::make_unique<Surface>();
    s->kind = Surface::Bar;
    s->owner = &inst;
    s->widget = d.id;
    s->serial = nextSurfaceSerial();
    s->wake = [this] { invalidate(); };
    s->user = this;  // bar-layout's callback finds the bar by its surface
    surface_ = s.get();
    inst.surfaces.push_back(std::move(s));
    if (sealed_ && paintsFrames()) ui::setFramePainter(this);  // the style in force paints the frames it lists
}

// Asked for, and its package sees the desktop as granted now: taken back, the host draws again.
bool WasmBarView::showsMenus() const {
    return wantsMenus() && std::any_of(cells_.begin(), cells_.end(), [](const Cell &c) { return c.kind == Cell::Menu && c.shown; });
}
bool WasmBarView::drawsContent() const { return layout() && decl_.hints.drawsContent && inst_->seesDesktop() && inst_->alive(); }

// A tray icon's picture as the built-in bars find it (its pixels, its theme, the system's), on a plate where it
// wouldn't be seen beside the bar's `ink`; a glyph if there is none.
void WasmBarView::drawTray(kit::Ui &ui, const Cell &c, float cx, float cy, float px, float platePx, ui::Rgba ink) {
    if (!ui::drawTrayIcon(ui.canvas(), c.trayName, c.trayTheme, c.trayPixels.get(), theme_, ui::darkBehind(ink), cx, cy, px, platePx))
        kit::glyph(ui, "apps", cx, cy, px, ink);
}

const std::pair<float, float> *WasmBarView::drawsPopout(const std::string &kind) const {
    const auto it = decl_.hints.popouts.find(kind);
    const uint32_t needs = plugins::popoutNeeds(kind);
    if (it == decl_.hints.popouts.end() || !needs || !drawsContent() || (inst_->perms & needs) != needs) return nullptr;
    return &it->second;
}

bool WasmBarView::paintsFrames() const { return decl_.hints.frameLauncher || decl_.hints.framePopout || decl_.hints.frameCard; }

WasmBarView::~WasmBarView() {
    if (ui::framePainter() == this) ui::setFramePainter(nullptr);
    if (surface_) {
        if (surface_->obj && inst_->alive()) {
            Surface *s = surface_;
            guarded(*inst_, "drop", [&] { return swr_obj_drop(inst_->p, s->obj); });
        }
        auto &v = inst_->surfaces;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const auto &p) { return p.get() == surface_; }), v.end());
    }
    for (auto &[node, fl] : flights_) flightDrop(node, fl);
    if (hideTimer_) host_.timerCancel(hideTimer_);
    if (dragTimer_) host_.timerCancel(dragTimer_);
    for (const ms_handle n : {canvas_, stripCanvas_, dockGlass_})
        if (n) gpu_.forget(n), host_.nodeDestroy(n);
}

WasmBarView::Edge WasmBarView::edge() const {
    switch (spec_.edge) {
    case bar::StyleEdge::Bottom: return Edge::Bottom;
    case bar::StyleEdge::Top: return Edge::Top;
    case bar::StyleEdge::Left:
    case bar::StyleEdge::Right:
        if (spec_.mirrorable) return model_.edge == 1 ? Edge::Left : Edge::Right;
        return spec_.edge == bar::StyleEdge::Left ? Edge::Left : Edge::Right;
    }
    return Edge::Top;
}

ms_rect WasmBarView::rect() const {
    const int32_t W = std::max(1, model_.width), H = std::max(1, model_.height > 0 ? model_.height : 800);
    const int32_t T = std::max(1, spec_.thickness) + headroom();
    switch (edge()) {
    case Edge::Top: return {0, 0, W, T};
    case Edge::Bottom: return {0, H - T, W, T};
    case Edge::Left: return {0, 0, T, H};
    case Edge::Right: return {W - T, 0, T, H};
    }
    return {0, 0, W, T};
}

ms_rect WasmBarView::shownRect() const {
    ms_rect r = rect();
    if (revealed_) return r;
    constexpr int kPast = 8;
    switch (edge()) {
    case Edge::Top: r.y -= r.h + kPast; break;
    case Edge::Bottom: r.y += r.h + kPast; break;
    case Edge::Left: r.x -= r.w + kPast; break;
    case Edge::Right: r.x += r.w + kPast; break;
    }
    return r;
}

// ---- a bar in two parts ----

ms_rect WasmBarView::origin(float y) const {
    ms_rect r = rect();
    if (const int s = strip()) r.x = 0, r.y = y < float(s) ? 0 : r.y - s;
    return r;
}

ms_rect WasmBarView::onScreen(const kit::Box &b) const {
    const ms_rect o = origin(b.y + b.h / 2);
    return {o.x + int32_t(std::lround(b.x)), o.y + int32_t(std::lround(b.y)), int32_t(std::lround(b.w)), int32_t(std::lround(b.h))};
}

bool WasmBarView::toBar(double x, double y, float &lx, float &ly) const {
    if (!placed_) return false;
    const ms_rect r = rect();
    if (const int s = strip(); s && stripShown_ && x >= 0 && y >= 0 && x < r.w && y < s) return lx = float(x), ly = float(y), true;
    lx = float(x - r.x), ly = float(y - r.y);
    const bool in = revealed_ && lx >= 0 && ly >= 0 && lx < float(r.w) && ly < float(r.h);
    ly += float(strip());
    return in;
}

// The strip's canvas: bare, on the wallpaper. Away only for a full-screen window (a maximized one leaves it its place).
void WasmBarView::placeStrip(bool fresh) {
    if (!strip()) return;
    if (!stripCanvas_ && !(stripCanvas_ = host_.nodeCreate(MS_NODE_CANVAS))) return;
    if (fresh) stripShown_ = !model_.fullscreenActive || model_.held;
    const int s = strip(), W = rect().w;
    Node n = Node().screen().rect(0, stripShown_ ? 0 : -s - 8, W, s).z(model_.z).shadow(false).rim(false).material(MS_MATERIAL_NONE).instant();
    if (model_.order >= 0) n.order(model_.order);
    host_.nodeSet(stripCanvas_, n);
    host_.canvasSize(stripCanvas_, int32_t(std::lround(W * model_.scale)), int32_t(std::lround(s * model_.scale)), false);
}

void WasmBarView::updateStrip() {
    if (!stripCanvas_) return;
    const bool want = !model_.fullscreenActive || model_.held;
    if (want == stripShown_) return;
    stripShown_ = want;
    stripAt_ = want ? host_.timeMs() : 0;
    host_.nodeSet(stripCanvas_, Node().rect(0, want ? 0 : -strip() - 8, rect().w, strip()).curve(MS_CURVE_DEFAULT));
    syncCatch();
}

// The dock's glass, rim and shadow: a canvas of its own under it, cut to the plugin's outline.
void WasmBarView::setDockGlass() {
    if (!strip()) return;
    const ms_rect r = shownRect();
    if (!dockGlass_) {
        if (!(dockGlass_ = host_.nodeCreate(MS_NODE_CANVAS))) return;
        dockGlassDirty_ = true, dockGlassAt_ = {};
    }
    if (!dockGlassDirty_) return;
    dockGlassDirty_ = false;
    Node n = Node().screen().z(model_.z).order((model_.order >= 0 ? model_.order : model_.z) - 0.004f).catchPointer(false).instant();
    // On its way with the dock (reveal) it stays on its way: only its outline is new, as an icon grows.
    const auto same = [](const ms_rect &a, const ms_rect &b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; };
    if (!same(r, dockGlassAt_)) n.rect(r.x, r.y, r.w, r.h), dockGlassAt_ = r;
    host_.nodeSet(dockGlass_, n);
    host_.canvasSize(dockGlass_, int32_t(std::lround(r.w * model_.scale)), int32_t(std::lround(r.h * model_.scale)), false);
    std::vector<swr_point> o = dockOutline_;
    glassInside(dockGlass_, o, decl_.hints.radius >= 0 ? decl_.hints.radius : model_.windowRadius, material_, 1.f);
    host_.canvasDamage(dockGlass_);
}

ms_rect WasmBarView::dockBox() const {
    const ms_rect r = rect();
    if (!strip() || dockOutline_.empty()) return {0, headroom(), r.w, r.h - headroom()};
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f;
    for (const swr_point &p : dockOutline_) x0 = std::min(x0, p.x), x1 = std::max(x1, p.x), y0 = std::min(y0, p.y);
    const int from = int(std::floor(x0)), top = int(std::floor(y0));
    return {from, top, int(std::ceil(x1)) - from, r.h - top};
}

kit::Box WasmBarView::restBox(const Cell &c) const {
    kit::Box b = boxOf(c);
    if (!headroom() || b.y < float(strip())) return b;
    const float top = std::min(float(strip() + dockBox().y), b.y + b.h);
    if (b.y < top) b.h -= top - b.y, b.y = top;
    return b;
}

std::vector<ms_rect> WasmBarView::dockRects() const {
    std::vector<ms_rect> out{dockBox()};
    if (headroom())
        for (const Cell &c : cells_)
            if (const kit::Box b = boxOf(c); c.shown && b.y >= float(strip()) && b.y < float(strip() + out[0].y))
                out.push_back({int32_t(std::floor(b.x)), int32_t(std::floor(b.y)) - strip(), int32_t(std::ceil(b.w)), int32_t(std::ceil(b.h))});
    return out;
}

// The whole bar takes the pointer while the host runs its targets; away, nothing of it.
void WasmBarView::syncCatch() {
    if (!canvas_) return;
    if (strip()) {
        const ms_rect s{0, 0, rect().w, strip()};
        if (stripCanvas_ && model_.catchInput && stripShown_) host_.nodeSet(stripCanvas_, Node().catchRects(&s, 1));
        else if (stripCanvas_) host_.nodeSet(stripCanvas_, Node().catchPointer(false));
        // The dock only where it is: beside it is the desktop.
        const std::vector<ms_rect> d = dockRects();
        if (model_.catchInput && revealed_) host_.nodeSet(canvas_, Node().catchRects(d.data(), uint32_t(d.size())));
        else host_.nodeSet(canvas_, Node().catchPointer(false));
        return;
    }
    if (catchesInput()) {
        const ms_rect r = rect(), all{0, 0, r.w, r.h};
        host_.nodeSet(canvas_, Node().catchRects(&all, 1));
    } else {
        host_.nodeSet(canvas_, Node().catchPointer(false));
    }
}

bool WasmBarView::atEdge() const {
    const Edge e = edge();
    return e == Edge::Top ? py_ <= 1 : e == Edge::Bottom ? py_ >= model_.height - 2 : e == Edge::Left ? px_ <= 1 : px_ >= model_.width - 2;
}

uint32_t WasmBarView::touchEdge() const {
    if (!canvas_ || !placed_ || !model_.catchInput || revealed_ || model_.fullscreenActive || !hides()) return 0;
    const Edge e = edge();
    return e == Edge::Top ? MS_SIDE_TOP : e == Edge::Bottom ? MS_SIDE_BOTTOM : e == Edge::Left ? MS_SIDE_LEFT : MS_SIDE_RIGHT;
}

void WasmBarView::touchDrag(uint32_t phase, float inward) {
    constexpr float kFar = 24;
    if (phase == MS_GESTURE_BEGIN) drawn_ = 0;
    if (phase != MS_GESTURE_UPDATE) return;
    const float was = drawn_;
    drawn_ += inward;
    if (was >= kFar || drawn_ < kFar) return;
    pinned_ = true;
    updateReveal();
}

void WasmBarView::dragSync() {
    const bool on = model_.floats && model_.dragging;
    uint64_t ws = model_.homeActive ? model_.homeUid : 0;
    for (const ui::BarGroup &g : model_.groups)
        if (g.active) ws = g.uid;
    if (on == wasDragging_ && (!on || ws == dragWorkspace_)) return;
    wasDragging_ = on, dragWorkspace_ = ws;
    dragTired_ = dragEdge_ = false;
    if (dragTimer_) host_.timerCancel(dragTimer_), dragTimer_ = 0;
    if (on) dragTimer_ = host_.timerStart(4000, false);
}

void WasmBarView::updateReveal() {
    if (!canvas_ || !placed_) return;
    updateStrip();
    if (liveUntil_ && host_.timeMs() >= liveUntil_) liveUntil_ = 0, applyMaterial();
    const bool hide = hides();
    bool want = !hide;
    if (model_.fullscreenActive || !(model_.floats || covered())) pinned_ = false;
    dragSync();
    if (dragTired_ && dragEdge_ && !atEdge()) dragEdge_ = false;
    if (dragTired_ && !dragEdge_ && atEdge()) {  // asked for again: out for as long again
        dragTired_ = false;
        if (dragTimer_) host_.timerCancel(dragTimer_);
        dragTimer_ = host_.timerStart(4000, false);
    }
    if (hide && dragTired_ && !model_.overview) want = false;
    else if (hide && model_.floats && model_.summoned && !model_.fullscreenActive) want = wasSummoned_ = true;
    else if (hide && pinned_) want = true;
    else if (hide && !model_.fullscreenActive && px_ >= 0 && py_ >= 0 && px_ < model_.width && py_ < model_.height) {
        const ms_rect r = rect();
        const auto over = [&](const ms_rect &d, int by) {
            return px_ >= r.x + d.x - by && py_ >= r.y + d.y - by && px_ < r.x + d.x + d.w + by && py_ < r.y + d.y + d.h;
        };
        want = atEdge();
        if (revealed_ && !want) {
            // One that floats: beside its pill is the window under it, not the bar.
            want = !model_.floats && over({0, headroom(), r.w, r.h - headroom()}, 0);
            for (const ms_rect &d : dockRects()) want |= (model_.floats || headroom()) && over(d, model_.floats ? 8 : 0);
        }
    }
    if (want == revealed_) {
        if (hideTimer_) host_.timerCancel(hideTimer_), hideTimer_ = 0;
        return;
    }
    if (!want) {
        // A pointer that strays off is not punished.
        if (!hideTimer_) hideTimer_ = host_.timerStart(wasSummoned_ ? 900 : 400, false), wasSummoned_ = false;
        return;
    }
    reveal(true);
}

void WasmBarView::reveal(bool on) {
    if (hideTimer_) host_.timerCancel(hideTimer_), hideTimer_ = 0;
    if (on == revealed_) return;
    revealed_ = on;
    revealedAt_ = on ? host_.timeMs() : 0;
    liveUntil_ = on ? 0 : host_.timeMs() + 1500;
    applyMaterial();
    const ms_rect r = shownRect();
    host_.nodeSet(canvas_, Node().rect(r.x, r.y, r.w, r.h).curve(MS_CURVE_DEFAULT));
    if (dockGlass_) host_.nodeSet(dockGlass_, Node().rect(r.x, r.y, r.w, r.h).curve(MS_CURVE_DEFAULT)), dockGlassAt_ = r;
    syncCatch();
    if (!on) pointer(px_, py_);  // off it: its hover goes, the plugin is told
}

bool WasmBarView::timer(ms_handle t) {
    if (t && t == dragTimer_) {
        dragTimer_ = 0;
        if (!wasDragging_ || !hides() || model_.overview) return true;
        dragTired_ = true, dragEdge_ = atEdge();
        wasSummoned_ = false;
        reveal(false);
        return true;
    }
    if (!t || t != hideTimer_) return false;
    hideTimer_ = 0;
    reveal(false);
    return true;
}

// Of a bar in two parts, the one its button is on. A dock that doesn't come out for its popouts but the start panel
// (hides()): nothing to wait for.
bool WasmBarView::out(const std::string &key) const {
    if (!canvas_ || !placed_) return true;
    const uint64_t now = host_.timeMs();
    const Cell *c = strip() ? cellFor(key) : nullptr;
    if (c && c->y < float(strip())) return !stripCanvas_ || (stripShown_ && now >= stripAt_ + ui::kRevealMs);
    if ((model_.floats || strip()) && !revealed_ && !model_.startOpen) return true;
    return revealed_ && now >= revealedAt_ + ui::kRevealMs;
}

bool WasmBarView::settled(ms_handle node) {
    if (node && node == stripCanvas_) return stripAt_ = 0, true;
    if (!node || node != canvas_) return false;
    if (revealed_) revealedAt_ = 0;
    if (liveUntil_ && !revealed_) liveUntil_ = 0, applyMaterial();
    return true;
}

void WasmBarView::damage() {
    if (canvas_) host_.canvasDamage(canvas_);
    if (stripCanvas_) host_.canvasDamage(stripCanvas_);
}

std::string WasmBarView::clockText() const {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char b[16];
    std::strftime(b, sizeof b, "%H:%M", &tm);
    return b;
}

void WasmBarView::ensureObject() {
    if (!surface_ || surface_->obj || surface_->failed || !inst_->alive()) return;
    surface_->w = barW(), surface_->h = barH();
    swr_obj o = 0;
    const swr_bytes sb{reinterpret_cast<const uint8_t *>(stashBytes_.data()), stashBytes_.size()};
    const swr_cookie cookie = reinterpret_cast<swr_cookie>(surface_);
    Surface *s = surface_;
    const swr_status st = guarded(*inst_, "bar-style.bar", [&] {
        return swr_bar_new(inst_->p, S(decl_.id), cookie, stashBytes_.empty() ? nullptr : &sb, &o);
    });
    stashBytes_.clear();
    if (st != SWR_OK || !o) {
        s->failed = true;
        if (st == SWR_ERR || st == SWR_BAD_ARG) inst_->log(2, "bar style " + decl_.id + " could not be made");
        return;
    }
    s->obj = o;
    sent_.clear();
}

// bar-state from the model; sent when it differs from the last (or `force`).
void WasmBarView::send(bool force) {
    if (!surface_ || !surface_->obj || !inst_->alive()) return;
    const ms_rect r = rect();
    if (sealed_) {
        // Sealed: what the bar's look may depend on, and the system's telemetry (battery, network,
        // sound, Bluetooth, Tailscale, privacy, health: not secret). Nothing about the person's apps,
        // windows, pins, tray items, shortcuts, media, clock or what they have open.
        swr_bar_state z{};
        z.width = barW(), z.height = barH(), z.scale = float(model_.scale > 0 ? model_.scale : 1.0);
        z.edge = SWR_EDGE_BOTTOM;
        z.overview = model_.overview ? 1 : 0;
        z.fullscreen = model_.fullscreenActive ? 1 : 0;
        std::deque<std::string> strs;
        auto keep = [&](std::string v) -> swr_str {
            strs.push_back(std::move(v));
            return S(strs.back());
        };
        std::vector<swr_status_item> status;
        for (const ui::BarStatus &st : model_.status) {
            if (st.isTray || st.telemetry.empty()) continue;
            const std::string icon = !st.glyphs.empty() ? st.glyphs.front() : st.icon;
            status.push_back({keep(st.key), keep(icon), keep(st.telemetry), 0});
        }
        z.status = status.data(), z.n_status = status.size();
        std::string flat;
        put(flat, uint64_t(r.w)), put(flat, uint64_t(r.h)), put(flat, uint64_t(std::lround(z.scale * 1000))), put(flat, uint64_t(z.overview)),
            put(flat, uint64_t(z.fullscreen));
        for (const swr_status_item &st : status) put(flat, str(st.key)), put(flat, str(st.icon)), put(flat, str(st.label));
        if (layout()) {
            // What slots() would say: an update whenever it changes.
            flat += '#';
            if (inst_->seesDesktop())
                for (const ui::BarGroup &g : model_.groups) put(flat, uint64_t(g.fixed * 2 + g.active));
            flat += '#';
            put(flat, uint64_t(model_.arrange * 2 + model_.arrangeFixed));  // not told: a new picture is a new paint
            for (const Cell &c : cells_) {
                put(flat, uint64_t(c.handle)), put(flat, uint64_t(c.kind)), put(flat, uint64_t(c.group)),
                    put(flat, uint64_t(c.pinned | (c.running << 1) | (c.focused << 2) | (c.minimized << 3)));
                put(flat, uint64_t(c.tray | ((c.attention && inst_->seesDesktop()) << 1)));
                if (!inst_->confined) continue;
                // A confined bar is told more: a widget's snapshot and, with desktop.read, an app's id and title.
                put(flat, c.widget);
                if (inst_->seesDesktop()) put(flat, c.icon);
                if (inst_->seesDesktop() && c.kind == Cell::App && c.window) {
                    const World &world = inst_->world();
                    if (auto w = world.windows.find(c.window); w != world.windows.end()) put(flat, w->second.title);
                }
                for (const auto &[k, v] : c.data) put(flat, k), put(flat, v);
                if (!drawsContent()) continue;
                // What looks() says.
                put(flat, c.kind == Cell::App ? std::string() : c.icon);
                put(flat, c.label);
                if (c.trayPixels) put(flat, ui::trayPixelsKey(*c.trayPixels));  // not told: a new picture is a new paint
                put(flat, uint64_t((c.key == hovered_) | ((!pressed_.empty() && c.key == pressed_) << 1) | (c.open << 2) | (c.active << 3)));
                put(flat, uint64_t(SkColor4f{c.color.r, c.color.g, c.color.b, c.color.a}.toSkColor()));
            }
        }
        if (!force && flat == sent_) return;
        sent_ = std::move(flat);
        Surface *sf = surface_;
        guarded(*inst_, "bar.update", [&] { return swr_bar_update(inst_->p, sf->obj, &z); });
        invalidate();
        return;
    }
    const World &world = envOf(*inst_).world();
    // Storage the swr structs point into (deques: stable addresses).
    std::deque<std::string> strs;
    auto keep = [&](std::string s) -> swr_str {
        strs.push_back(std::move(s));
        return S(strs.back());
    };
    auto titleOf = [&](uint64_t id) {
        auto it = world.windows.find(id);
        return it != world.windows.end() ? it->second.title : std::string();
    };
    std::deque<std::vector<swr_bar_cell>> cellLists;
    std::vector<swr_bar_group> groups;
    for (const ui::BarGroup &g : model_.groups) {
        auto &cells = cellLists.emplace_back();
        for (const ui::BarCell &c : g.cells) cells.push_back({c.window, keep(c.appId), keep(titleOf(c.window)), c.focused ? 1 : 0});
        groups.push_back({uint64_t(g.workspace), g.active ? 1 : 0, cells.data(), cells.size()});
    }
    std::vector<swr_bar_cell> minimized;
    for (const ui::BarCell &c : model_.minimized) minimized.push_back({c.window, keep(c.appId), keep(titleOf(c.window)), 0});
    std::vector<swr_str> pins;
    for (const std::string &p : model_.pins) pins.push_back(keep(p.find(':') == std::string::npos ? "app:" + p : p));
    std::vector<swr_status_item> status;
    for (const ui::BarStatus &st : model_.status) {
        const std::string icon = st.isTray ? (st.trayIcon.empty() ? std::string("apps") : st.trayIcon) : st.icon.empty() ? std::string("circle") : st.icon;
        status.push_back({keep(st.key), keep(icon), swr_str{nullptr, 0}, model_.statusOpen == st.key ? 1 : 0});
    }
    swr_media media{};
    if (model_.media.shown) media = {model_.media.playing ? 1 : 0, keep(model_.media.title), keep(model_.media.artist)};
    clock_ = clockText();
    std::string open;
    if (model_.startOpen) open = "start";
    else if (!model_.statusOpen.empty()) open = "status:" + model_.statusOpen;
    else if (model_.quickOpen) open = "quick";

    swr_bar_state s{};
    s.width = float(r.w), s.height = float(r.h), s.scale = float(model_.scale > 0 ? model_.scale : 1.0);
    const Edge e = edge();
    s.edge = e == Edge::Top ? SWR_EDGE_TOP : e == Edge::Bottom ? SWR_EDGE_BOTTOM : e == Edge::Left ? SWR_EDGE_LEFT : SWR_EDGE_RIGHT;
    s.groups = groups.data(), s.n_groups = groups.size();
    s.minimized = minimized.data(), s.n_minimized = minimized.size();
    s.pins = pins.data(), s.n_pins = pins.size();
    s.status = status.data(), s.n_status = status.size();
    s.media = model_.media.shown ? &media : nullptr;
    s.clock = keep(clock_);
    s.overview = model_.overview ? 1 : 0;
    s.fullscreen = model_.fullscreenActive ? 1 : 0;
    s.open_popout = open.empty() ? swr_str{nullptr, 0} : keep(open);

    std::string flat;
    put(flat, uint64_t(r.w)), put(flat, uint64_t(r.h)), put(flat, uint64_t(std::lround(s.scale * 1000))), put(flat, uint64_t(s.edge));
    for (size_t i = 0; i < groups.size(); ++i) {
        put(flat, groups[i].workspace), put(flat, uint64_t(groups[i].active));
        for (const swr_bar_cell &c : cellLists[i]) put(flat, c.window), put(flat, str(c.app_id)), put(flat, str(c.title)), put(flat, uint64_t(c.focused));
        flat += '|';
    }
    flat += '#';
    for (const swr_bar_cell &c : minimized) put(flat, c.window), put(flat, str(c.app_id)), put(flat, str(c.title));
    flat += '#';
    for (const swr_str &p : pins) put(flat, str(p));
    flat += '#';
    for (const swr_status_item &st : status) put(flat, str(st.key)), put(flat, str(st.icon)), put(flat, uint64_t(st.active));
    flat += '#';
    if (s.media) put(flat, uint64_t(media.playing)), put(flat, str(media.title)), put(flat, str(media.artist));
    flat += '#';
    put(flat, clock_), put(flat, uint64_t(s.overview)), put(flat, uint64_t(s.fullscreen)), put(flat, open);
    if (!force && flat == sent_) return;
    sent_ = std::move(flat);
    Surface *sf = surface_;
    guarded(*inst_, "bar.update", [&] { return swr_bar_update(inst_->p, sf->obj, &s); });
    invalidate();
}

void WasmBarView::update(const ui::BarModel &model, const ui::Theme &theme) {
    const bool themeChanged = !themed_ || !(theme == theme_);
    if (sealed_ && (themeChanged || !(model == model_))) hostDirty_ = true;
    model_ = model;
    theme_ = theme;
    themed_ = true;
    gpu_.setUiFamily(theme.font);
    if (model.width <= 0) return;
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    const ms_rect r = rect();
    const bool moved = !placed_ || r.x != placedRect_.x || r.y != placedRect_.y || r.w != placedRect_.w || r.h != placedRect_.h;
    if (moved) {
        // New (or back after a reload) over a covering window: it starts away.
        if (!placed_ && hides()) revealed_ = false;
        const ms_rect at = shownRect();
        placeStrip(!placed_);
        dockGlassDirty_ = true, dockGlassAt_ = {};
        Node n = Node().screen().rect(at.x, at.y, at.w, at.h).z(model.z).shadow(model.catchInput && !strip()).instant();
        if (model.order >= 0) n.order(model.order);
        material_ = MS_MATERIAL_NONE;
        n.material(material_).rim(false);
        host_.nodeSet(canvas_, n);
        placed_ = true;
        placedRect_ = r;
        if (surface_) surface_->w = barW(), surface_->h = barH();
        dirty_ = true;
    }
    if (moved || themeChanged) framesDirty_ = true;
    if (moved || themeChanged) host_.canvasSize(canvas_, int32_t(std::lround(r.w * model.scale)), int32_t(std::lround(r.h * model.scale)), false);
    syncCatch();
    updateReveal();
    applyMaterial();
    setDockGlass();
    ensureObject();
    const bool relaid = sealed_ && hostDirty_;
    if (relaid) layoutSealed();
    send(moved);
    if (relaid) damage();
    if (themeChanged || moved) invalidate();
}

void WasmBarView::tick() {
    if (clockText() == clock_) return;
    if (sealed_) {
        clock_ = clockText();  // the host's clock: the plugin isn't told
        hostDirty_ = true;
        layoutSealed();
        if (drawsContent()) send(false);
        damage();
        return;
    }
    send(false);
}

void WasmBarView::applyMaterial() {
    if (!canvas_ || !placed_) return;
    uint32_t m = MS_MATERIAL_NONE;
    if (ui::hero::translucentBar(theme_)) {
        // Out of sight no glass at all. A dock's is what is really under it, always: windows on their way pass
        // there, not only those that rest there (and what holds still is blurred once).
        if (!revealed_ && !liveUntil_) m = MS_MATERIAL_NONE;
        else if (model_.held || covered() || model_.floats || strip()) m = MS_MATERIAL_LIVE;
        else m = ui::hero::backdropMaterial(model_.windows, rect());
    }
    if (m == material_) return;
    material_ = m;
    if (strip()) {  // its outline's, not the whole band's
        if (dockGlass_ && !dockOutline_.empty()) host_.nodeSet(dockGlass_, Node().material(m));
        return;
    }
    host_.nodeSet(canvas_, Node().material(m).rim(m != MS_MATERIAL_NONE));
    damage();  // the picture stands: only the glass behind it changed
}

void WasmBarView::setGlass(const World &) { applyMaterial(); }

void WasmBarView::pointerEvent(uint32_t kind, float x, float y, uint32_t button, float dy) {
    if (!surface_ || !surface_->obj || !inst_->alive()) return;
    swr_pointer_event e{};
    e.kind = kind;
    e.pos = {x, y};
    e.button = button;
    e.dy = dy;
    Surface *s = surface_;
    guarded(*inst_, "bar.pointer", [&] { return swr_obj_pointer(inst_->p, s->obj, &e, nullptr); });
}

void WasmBarView::pointer(double x, double y) {
    px_ = x, py_ = y;
    float lx = 0, ly = 0;
    if (x > -9000) pinned_ = pinned_ && toBar(x, y, lx, ly) && ly >= float(strip());  // (that far out: a finger lifted)
    updateReveal();
    const bool in = toBar(x, y, lx, ly);
    if (sealed_) {
        // The host's own targets; the plugin isn't told where the pointer is.
        if (pointerToPlugin_) {
            if (in) pointerEvent(inside_ ? SWR_POINTER_MOTION : SWR_POINTER_ENTER, lx, ly);
            else if (inside_) pointerEvent(SWR_POINTER_LEAVE, 0, 0);
        }
        inside_ = in;
        if (in) hostUi_.pointerMove(lx, ly), ui_.pointerMove(lx, ly);
        else hostUi_.pointerLeave(), ui_.pointerLeave();
        const Cell *c = in ? cellAt(lx, ly) : nullptr;
        const std::string h = c ? c->key : std::string();
        if (h != hovered_) {
            hovered_ = h;
            hostDirty_ = true;
            if (drawsContent()) dirty_ = true, send(false);
            damage();
        }
        return;
    }
    if (in) pointerEvent(inside_ ? SWR_POINTER_MOTION : SWR_POINTER_ENTER, lx, ly);
    else if (inside_) pointerEvent(SWR_POINTER_LEAVE, 0, 0);
    inside_ = in;
    if (in) ui_.pointerMove(lx, ly);
    else ui_.pointerLeave();
    if (ui_.takeDirty()) invalidate();
    // What's under it, as the plugin says.
    std::string h;
    if (in && surface_ && surface_->obj && inst_->alive()) {
        swr_buf b{};
        Surface *s = surface_;
        if (guarded(*inst_, "bar.hovered", [&] { return swr_bar_hovered(inst_->p, s->obj, &b); }) == SWR_OK) h = take(b);
        else swr_buf_free(&b);
    }
    hovered_ = h;
}

void WasmBarView::button(bool pressed) {
    if (sealed_) {  // the host runs its targets' clicks (hovered())
        pressed_ = pressed ? hovered_ : std::string();
        if (pressed) hostUi_.press(kit::Ui::kLeftButton), ui_.press(kit::Ui::kLeftButton);
        else hostUi_.release(kit::Ui::kLeftButton), ui_.release(kit::Ui::kLeftButton);
        if (hovered_ == "previous" || hovered_ == "next") hostDirty_ = true, damage();
        if (drawsContent()) dirty_ = true, send(false);
        return;
    }
    if (!inside_ || !surface_) return;
    // The kit's hits (the whole surface, and any control): the press and release go to the
    // plugin's pointer through surfaceEvent, a control's use to its control().
    const kit::Event e = pressed ? ui_.press(kit::Ui::kLeftButton) : ui_.release(kit::Ui::kLeftButton);
    if (!e.id.empty()) surfaceEvent(*surface_, e);
    if (ui_.takeDirty()) invalidate();
}

bool WasmBarView::axis(double dy, int32_t v120y, uint32_t source) {
    if (sealed_ && layout() && flowScroll_ && inside_ && scrollMax_ > 0) {
        // The scrolling slots, along the flow's axis, when the pointer is over their area.
        float lx = 0, ly = 0;
        toBar(px_, py_, lx, ly);
        const kit::Box &a = scrollArea_;
        if (lx >= a.x && ly >= a.y && lx < a.x + a.w && ly < a.y + a.h) {
            const float was = scroll_;
            scroll_ = std::clamp(scroll_ + float(kit::scrollDelta(dy, v120y, source)), 0.f, scrollMax_);
            if (scroll_ != was) {
                hostDirty_ = true;
                sendTiles();
                damage();
                send(true);  // the plugin may follow it (scroll-offset)
                pointer(px_, py_);
            }
            return true;
        }
    }
    if (sealed_ || !inside_) return false;  // sealed: a status icon's wheel is the host's
    const ms_rect r = rect();
    const double d = kit::scrollDelta(dy, v120y, source);
    pointerEvent(SWR_POINTER_SCROLL, float(px_ - r.x), float(py_ - r.y), 0, float(d));
    return true;
}

bool WasmBarView::paintNode(ms_handle node, const ms_canvas_target &t) {
    if (!node || (node != canvas_ && node != stripCanvas_ && node != dockGlass_)) return false;
    if (node == dockGlass_) {  // its glass is the core's: nothing in it
        ui::Gpu::Painting painting(gpu_, node, t);
        if (SkCanvas *c = painting.canvas()) c->clear(SK_ColorTRANSPARENT), painting.done();
        return true;
    }
    const float w = barW(), h = barH();
    // A new picture only when something the plugin draws changed.
    if ((dirty_ || !picture_) && surface_ && inst_->alive()) {
        dirty_ = false;
        iconsWaiting_ = false;
        drawnIcons_.clear();
        if (icons_) icons_->frame(6);
        SkPictureRecorder rec;
        SkCanvas *rc = rec.beginRecording(w, h);
        ui_.begin(rc, gpu_, theme_, host_.timeMs(), model_.windowRadius, w, h);
        dockOutlineNew_.clear();
        const bool ok = ext::paintSurface(*surface_, ui_, {0, 0, w, h});
        ui_.end();
        picture_ = rec.finishRecordingAsPicture();
        if (!ok) picture_.reset();
        if (strip()) {
            const auto same = [](const swr_point &a, const swr_point &b) { return a.x == b.x && a.y == b.y; };
            if (!std::equal(dockOutline_.begin(), dockOutline_.end(), dockOutlineNew_.begin(), dockOutlineNew_.end(), same)) {
                dockOutline_ = std::move(dockOutlineNew_);
                dockGlassDirty_ = true;
                setDockGlass();
                syncCatch();
            }
        }
        // The other part shows this picture too.
        if (stripCanvas_) host_.canvasDamage(node == stripCanvas_ ? canvas_ : stripCanvas_);
        if (ui_.moving()) dirty_ = true;
        // With the bar, so their timing says nothing. A confined bar has nobody to tell, and may animate:
        // its frames only when the theme or its size changed.
        if (sealed_ && paintsFrames() && (framesDirty_ || !inst_->confined)) framesDirty_ = false, recordFrames();
        if (iconsWaiting_) dirty_ = true;
    }
    ui::Gpu::Painting painting(gpu_, node, t);
    SkCanvas *c = painting.canvas();
    if (!c) return true;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / std::max(1.f, w);
    c->scale(s, s);
    if (node == canvas_) c->translate(0, -float(strip()));
    if (picture_) c->drawPicture(picture_);
    if (sealed_) {
        if (hostDirty_ || (!hostPicture_ && !drawsContent())) recordSealed(w, h);
        if (hostPicture_) c->drawPicture(hostPicture_);
    }
    c->restore();
    painting.done();
    if (dirty_) damage();  // a kit control still moving
    return true;
}

std::string WasmBarView::stash() const {
    std::string bytes;
    if (surface_ && surface_->obj && inst_->alive()) {
        swr_buf b{};
        Surface *s = surface_;
        if (guarded(*inst_, "bar.stash", [&] { return swr_bar_stash(inst_->p, s->obj, &b); }) == SWR_OK) bytes = take(b);
        else swr_buf_free(&b);
    }
    std::string s = "wasm " + std::to_string(canvas_) + " " + hex(bytes);
    // (A bar in two parts: its other canvases after it, so an empty stash has a word of its own.)
    if (stripCanvas_) s = "wasm " + std::to_string(canvas_) + " " + (bytes.empty() ? "-" : hex(bytes)) + " " + std::to_string(stripCanvas_) + " " + std::to_string(dockGlass_);
    return s;
}

void WasmBarView::adopt(std::string_view stash) {
    std::istringstream in{std::string(stash)};
    std::string tag, bytes;
    ms_handle c = 0;
    in >> tag >> c >> bytes;
    if (tag != "wasm") return;  // another style's: not ours to read
    if (c && !canvas_) canvas_ = c;
    stashBytes_ = bytes == "-" ? std::string() : unhex(bytes);
    ms_handle s = 0, g = 0;
    in >> s >> g;
    if (strip()) stripCanvas_ = s, dockGlass_ = g;
    else
        for (const ms_handle n : {s, g})
            if (n) host_.nodeDestroy(n);
    placed_ = false;
    material_ = 0;
    dirty_ = true;
}

bool WasmBarView::targetRect(const std::string &key, ms_rect &out) const {
    if (sealed_) {
        const Cell *c = cellFor(key);
        if (!c || (c->kind == Cell::Menu && !c->shown)) return false;
        out = onScreen(restBox(*c));
        return true;
    }
    if (!surface_ || !surface_->obj || !inst_->alive()) return false;
    swr_rect rr{};
    int32_t found = 0;
    Surface *s = surface_;
    if (guarded(*inst_, "bar.target-rect", [&] { return swr_bar_target_rect(inst_->p, s->obj, S(key), &rr, &found); }) != SWR_OK || !found)
        return false;
    const ms_rect r = rect();
    out = {r.x + int32_t(std::lround(rr.x)), r.y + int32_t(std::lround(rr.y)), int32_t(std::lround(rr.w)), int32_t(std::lround(rr.h))};
    return true;
}

ui::PopoutAnchor WasmBarView::anchor(const char *kind, float height) const {
    ui::PopoutAnchor a;
    const ms_rect r = rect();
    const std::string k = kind ? kind : "";
    // The button the popout is for, as the plugin places it (start, clock, status, media).
    ms_rect b{};
    const bool has = targetRect(k, b) || (k == "status" && [&] {
                         for (const ui::BarStatus &st : model_.status)
                             if (targetRect("status:" + st.key, b)) return true;
                         return false;
                     }());
    const bool island = spec_.frame == bar::PopoutFrame::Island;
    const float H = float(model_.height > 0 ? model_.height : 800), W = float(std::max(1, model_.width));
    // Out of the strip: under it, as a top bar's. (What has no button here: the system's cards, by the status icons.)
    if (strip()) {
        // Neither part is a bar edge a popout could hang from: free cards, under the strip at its right end, or over the dock by its button.
        a.side = true;
        if (has ? b.y < strip() : k != "start") {
            a.top = float(strip()) + kGap;
            if (has && k == "media") {  // wherever on the strip the plugin has it: under it
                constexpr float kMediaW = 368;  // the media popout's, its margins too
                float x0 = float(b.x), x1 = float(b.x + b.w);
                for (const Cell &c : cells_)  // its buttons go with it
                    if (c.kind == Cell::Status && c.status.rfind("media", 0) == 0 && c.shown) x0 = std::min(x0, float(c.x)), x1 = std::max(x1, float(c.x + c.w));
                a.leftEdge = true;
                a.left = std::clamp((x0 + x1) / 2 - kMediaW / 2, kGap, std::max(kGap, W - kMediaW - kGap));
            } else {
                a.right = W - kGap;
            }
            return a;
        }
        constexpr float kStartW = 400;  // the start panel's
        a.leftEdge = true;
        a.left = std::clamp((has ? float(b.x + b.w / 2) : W / 2) - kStartW / 2, kGap, std::max(kGap, W - kStartW - kGap));
        a.top = std::max(float(strip()) + kGap, float(r.y + headroom()) - kGap - height);
        return a;
    }
    switch (edge()) {
    case Edge::Top:
        a.top = float(r.h) + (island ? kGap : 0.f);
        return a;
    case Edge::Bottom:
        a.bar.edge = ui::hero::kEdgeBottom;
        a.bar.line = float(r.y);
        a.bar.along = has ? float(b.x + b.w / 2) : W / 2;
        a.bar.thickness = float(r.h);
        return a;
    case Edge::Left:
    case Edge::Right: {
        const bool left = edge() == Edge::Left;
        const float top = has ? (k == "start" ? float(b.y + b.h) - height : float(b.y)) : 8.f;
        if (island) {
            a.side = true;
            a.leftEdge = left;
            a.right = float(r.x) - kGap;
            a.left = float(r.x + r.w) + kGap;
            a.top = std::clamp(top, 8.f, std::max(8.f, H - height - 8));
            return a;
        }
        a.bar.edge = left ? ui::hero::kEdgeLeft : ui::hero::kEdgeRight;
        a.bar.line = left ? float(r.x + r.w) : float(r.x);
        a.bar.along = top;
        a.bar.thickness = float(r.w);
        return a;
    }
    }
    return a;
}

// ---- sealed -------------------------------------------------------------------------------------

float WasmBarView::targetRadius(const std::string &key) const {
    return sealed_ && cellFor(key) ? cellRadius() : -1.f;
}

float WasmBarView::cellRadius() const {
    return decl_.hints.radius >= 0 ? std::min(decl_.hints.radius, cellH_ / 2) : std::min(model_.windowRadius * 0.6f, cellH_ / 2);
}

const WasmBarView::Cell *WasmBarView::cellAt(float x, float y) const {
    for (auto it = cells_.rbegin(); it != cells_.rend(); ++it) {  // the last placed is on top
        const Cell &c = *it;
        if (!c.shown) continue;
        const kit::Box b = boxOf(c);
        if (x < b.x || y < b.y || x >= b.x + b.w || y >= b.y + b.h) continue;
        if (c.scrolls && flowScroll_) {
            const kit::Box &a = scrollArea_;
            if (x < a.x || y < a.y || x >= a.x + a.w || y >= a.y + a.h) continue;  // scrolled out of sight
        }
        return &c;
    }
    return nullptr;
}

kit::Box WasmBarView::boxOf(const Cell &c) const {
    kit::Box b{c.x, c.y, c.w, c.h};
    if (c.scrolls && flowScroll_) (flowVertical_ ? b.y : b.x) -= scroll_;
    return b;
}

const WasmBarView::Cell *WasmBarView::cellFor(const std::string &key) const {
    for (const Cell &c : cells_)
        if (c.key == key) return &c;
    return nullptr;
}

// A status icon or the bell from the style's icon pack (a picture's path), else the host's glyph.
// Never asked for a shortcut: those stay the host's.
std::string WasmBarView::packIcon(const std::string &glyph) const {
    const auto &pack = decl_.hints.statusIcons;
    auto it = pack.find(glyph);
    if (it == pack.end()) return glyph;
    const std::string file = plugins::iconFile(inst_->pkg.dir, theme_.dark ? it->second.dark : it->second.light);
    return file.empty() ? glyph : file;
}

// start | the apps | status icons, shortcuts, clock | notifications, in the bar's logical px.
void WasmBarView::layoutSealed() {
    const ms_rect r = rect();
    const float W = float(r.w), T = float(r.h - headroom());
    const auto &hint = decl_.hints;
    const float pad = hint.padding >= 0 ? hint.padding : 8.f;
    const float gap = hint.spacing >= 0 ? hint.spacing : 4.f;
    const float icon = hint.iconSize > 0 ? std::min(hint.iconSize, T - 12) : std::round(T * 0.55f);
    cellH_ = std::min(T - 8, icon + 14);
    cellY_ = std::round((T - cellH_) / 2) + float(strip() + headroom());
    const float small = std::round(cellH_ * 0.82f);  // a status icon's or shortcut's cell
    std::vector<Cell> out;

    Cell start;
    start.kind = Cell::Start, start.key = "start", start.x = pad, start.w = cellH_, start.open = model_.startOpen;
    out.push_back(start);

    // The right group, laid out from the right edge: notifications, the clock, shortcuts, status.
    std::vector<Cell> right;
    Cell bell;
    bell.kind = Cell::Notify, bell.key = "sc:notifications", bell.icon = packIcon("notifications"), bell.w = small, bell.open = model_.extOpen == "notifications";
    right.push_back(bell);
    clock_ = clockText();
    Cell clock;
    clock.kind = Cell::Clock, clock.key = "clock", clock.icon = clock_, clock.label = clock_, clock.open = model_.extOpen == "clock";
    {
        // Measured with the theme's font as it will be drawn (a fresh Ui: hostUi_ may be mid-paint).
        SkFont f(gpu_.ui(500), 13);
        clock.w = std::ceil(f.measureText(clock_.data(), clock_.size(), SkTextEncoding::kUTF8)) + 20;
    }
    right.push_back(clock);
    for (auto it = model_.shortcuts.rbegin(); it != model_.shortcuts.rend(); ++it) {
        if (it->id == "notifications") continue;  // the bell is always there
        Cell c;
        c.kind = Cell::Shortcut, c.key = "sc:" + it->id, c.icon = it->glyph, c.w = small;
        right.push_back(c);
    }
    for (auto it = model_.status.rbegin(); it != model_.status.rend(); ++it) {
        Cell c;
        c.kind = Cell::Status, c.key = "status:" + it->key, c.w = small, c.status = it->key;
        if (it->key.rfind("ext:", 0) == 0) {
            // A plugin's widget: which one is a confined bar's to know (the rest are told "widget").
            // The host's status cell for the bar's thickness (a side bar's T is its length).
            const float thick = std::min(W, T);
            const float side = std::round(std::min(thick - 8, (hint.iconSize > 0 ? std::min(hint.iconSize, thick - 12) : std::round(thick * 0.55f)) + 14) * 0.82f);
            c.fixW = c.fixH = side;
            if (inst_->confined) c.widget = it->key.substr(4), c.data = it->published;
            else c.status = "widget";
        }
        c.icon = it->isTray ? (it->trayThemePath.empty() ? it->trayIcon : it->trayThemePath) : !it->glyphs.empty() ? it->glyphs.front() : it->icon;
        if (it->isTray && c.icon.empty()) c.icon = "apps";  // only pixels
        if (c.icon.empty()) continue;  // nothing to show (a hidden status)
        if (!it->isTray) c.icon = packIcon(c.icon);  // the style's icon pack (system status only)
        c.tray = it->isTray, c.attention = it->attention;
        if (it->isTray) c.trayName = it->trayIcon, c.trayTheme = it->trayThemePath, c.trayPixels = it->trayPixmap;
        c.running = it->isTray;  // (a tray icon: a themed picture, not a glyph)
        c.color = it->color;
        c.label = it->textLabel;
        c.open = model_.statusOpen == it->key;
        right.push_back(c);
    }
    // What plays, while something does, for a style that draws the media popout or may read what plays: the button it opens from.
    if (model_.media.shown && (drawsPopout("media") || (drawsContent() && (inst_->perms & plugins::PermMediaRead)))) {
        if (decl_.hints.mediaButtons)
            for (const auto &[key, icon] : {std::pair{"previous", "skip_previous"}, std::pair{"play", model_.media.playing ? "pause" : "play_arrow"}, std::pair{"next", "skip_next"}}) {
                Cell b;
                b.kind = Cell::Status, b.key = key, b.status = std::string("media-") + key, b.w = small, b.icon = icon;
                b.color.a = 0;
                right.push_back(b);
            }
        Cell c;
        c.kind = Cell::Status, c.key = "media", c.status = "media", c.w = small;
        c.icon = packIcon(model_.media.playing ? "music_note" : "pause");
        c.color.a = 0;  // the plain ink
        c.open = model_.extOpen == "media";
        right.push_back(c);
    }
    // The app's menu titles: only the plugin places them, so where they are here says nothing.
    if (wantsMenus())
        for (const ui::BarModel::MenuTitle &t : model_.menus) {
            Cell c;
            c.kind = Cell::Menu, c.menu = int(t.kind), c.key = "menu:" + t.key, c.label = t.label, c.open = model_.menuOpen == t.key && !t.key.empty();
            c.shown = false;
            out.push_back(std::move(c));
        }
    float rx = W - pad;
    for (Cell &c : right) {
        rx -= c.w;
        c.x = rx;
        rx -= gap;
    }

    // The apps: every pin in its place (its windows, or the pin), then the others' windows.
    const float appsFrom = pad + cellH_ + gap * 3, appsTo = rx - gap * 2;
    float x = appsFrom;
    std::vector<const ui::BarCell *> windows;
    for (const ui::BarGroup &g : model_.groups)
        for (const ui::BarCell &c : g.cells) windows.push_back(&c);
    std::set<uint64_t> minimized;
    for (const ui::BarCell &c : model_.minimized) windows.push_back(&c), minimized.insert(c.window);
    // Floating containers: after the rest, as apps of no workspace (hidden ones as minimized).
    std::set<uint64_t> floats;
    for (const ui::BarCell &c : model_.containers) {
        windows.push_back(&c), floats.insert(c.window);
        if (c.hidden) minimized.insert(c.window);
    }
    std::map<uint64_t, uint32_t> groupOf;  // a running window's workspace group (bar-layout)
    for (size_t g = 0; g < model_.groups.size(); ++g)
        for (const ui::BarCell &c : model_.groups[g].cells) groupOf[c.window] = uint32_t(g);
    const uint32_t lastGroup = uint32_t(model_.groups.size());
    std::set<uint64_t> placed;
    auto add = [&](Cell c) {
        // No room on the host's own layout: the rest stay off the bar (the start panel has them).
        // A laid-out bar is told of them all: it places (or scrolls) what fits its own way.
        const bool room = x + cellH_ <= appsTo;
        if (!room && !layout()) return;
        c.kind = Cell::App, c.x = x, c.w = cellH_;
        auto g = groupOf.find(c.window);
        c.group = c.window && !c.minimized && g != groupOf.end() ? g->second : lastGroup;
        c.active = c.group < model_.groups.size() && model_.groups[c.group].active;
        c.shown = room;
        out.push_back(std::move(c));
        x += cellH_ + gap;
    };
    const std::vector<std::string> &pins = !model_.dockPins.empty() ? model_.dockPins : model_.pins;
    auto lower = [](std::string s) {
        for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    std::set<std::string> pinned;
    for (const std::string &p : pins) pinned.insert(lower(p));
    // A laid-out bar has the top bar's order: the pins with nothing open, then the workspaces along the
    // strip (an open pin is in its window's), then the floating containers and the minimized windows.
    if (layout())
        for (const std::string &pin : model_.pins) {
            Cell c;
            c.icon = pin, c.key = "pin:" + pin, c.pinned = true;
            add(std::move(c));
        }
    // Full UI mode's button, before the desktop's.
    if (model_.arrange) {
        Cell c;
        c.key = "arrange", c.arrange = true;
        add(std::move(c));
    }
    // Home, the desktop (workspace 0), after the idle pins as on the top bar: an app slot of no window, focused while it is up.
    if (layout()) {
        Cell c;
        c.key = "home", c.home = true, c.focused = model_.homeActive;
        add(std::move(c));
    }
    if (!layout()) for (const std::string &pin : pins) {
        bool any = false;
        for (const ui::BarCell *w : windows)
            if (w->appId == pin && placed.insert(w->window).second) {
                Cell c;
                c.window = w->window, c.icon = w->appId, c.focused = w->focused, c.running = true, c.pinned = true;
                c.minimized = minimized.count(w->window) > 0;
                c.key = (floats.count(w->window) ? "flt:" : c.minimized ? "min:" : "win:") + std::to_string(w->window);
                add(std::move(c));
                any = true;
            }
        if (!any) {
            Cell c;
            c.icon = pin, c.key = "pin:" + pin, c.pinned = true;
            add(std::move(c));
        }
    }
    if (layout()) {
        // (`windows` has the minimized before the containers.)
        const size_t running = windows.size() - model_.minimized.size() - model_.containers.size();
        std::rotate(windows.begin() + long(running), windows.begin() + long(running + model_.minimized.size()), windows.end());
    }
    for (const ui::BarCell *w : windows) {
        if (!placed.insert(w->window).second) continue;
        Cell c;
        c.window = w->window, c.icon = w->appId, c.focused = w->focused, c.running = true;
        c.pinned = pinned.count(lower(w->appId)) > 0;
        c.minimized = minimized.count(w->window) > 0;
        c.key = (floats.count(w->window) ? "flt:" : c.minimized ? "min:" : "win:") + std::to_string(w->window);
        add(std::move(c));
    }
    for (Cell &c : right) out.push_back(std::move(c));
    // Every cell fills the bar's band, where the host's own layout puts it; a handle per cell,
    // kept while the cell lasts (a window keeps its handle when minimized).
    std::map<std::string, uint32_t> handles;
    for (Cell &c : out) {
        c.y = cellY_, c.h = cellH_, c.defX = c.x;
        const std::string id = c.window ? "w" + std::to_string(c.window) : c.key;
        auto it = handles_.find(id);
        c.handle = it != handles_.end() ? it->second : nextHandle_++;
        handles[id] = c.handle;
    }
    handles_ = std::move(handles);
    cells_ = std::move(out);
    hostDirty_ = true;
    applyPlacements();
    sendTiles();
}

bool WasmBarView::iconOf(uint64_t window, kit::Box &out, float &px, kit::Box *cell) const {
    if (!window) return false;
    for (const Cell &c : cells_) {
        if (c.window != window) continue;
        const kit::Box b = boxOf(c);
        if (!c.shown || b.w <= 0 || b.h <= 0) return false;
        const ms_rect r = origin(b.y + b.h / 2);
        float cx = b.x + b.w / 2, cy = b.y + b.h / 2;
        px = c.iconSize > 0 ? c.iconSize : std::round(std::min(b.w, b.h) * 0.66f);
        // A bar that draws its icons itself: where it has it now (beside a title).
        // Along the bar only for a cell longer than its icon: else its place is the cell's middle, wherever the
        // plugin still has the icon on the way there.
        if (auto d = drawnIcons_.find(c.handle); drawsContent() && d != drawnIcons_.end()) {
            const bool across = edge() == Edge::Left || edge() == Edge::Right;
            const bool titled = std::max(b.w, b.h) > std::min(b.w, b.h) * 1.2f;
            if (titled || across) cx = d->second.centerX();
            if (titled || !across) cy = d->second.centerY();
            px = std::min(d->second.width(), d->second.height());
        }
        if (c.scrolls && flowScroll_)  // scrolled out of sight: the end it is past
            cx = std::clamp(cx, scrollArea_.x, scrollArea_.x + scrollArea_.w), cy = std::clamp(cy, scrollArea_.y, scrollArea_.y + scrollArea_.h);
        const float side = std::min(b.w, b.h);
        out = {float(r.x) + cx - side / 2, float(r.y) + cy - side / 2, side, side};
        if (cell) *cell = {float(r.x) + b.x, float(r.y) + b.y, b.w, b.h};
        return true;
    }
    return false;
}

// Each window's place here, where it is now: what a tile drag is held over, and where a minimized one goes.
void WasmBarView::sendTiles() {
    if (!tiles_) return;
    const ms_rect r = rect();
    const auto &hint = decl_.hints;
    const float icon = hint.iconSize > 0 ? std::min(hint.iconSize, float(r.h - headroom()) - 12) : std::round(float(r.h - headroom()) * 0.55f);
    std::map<uint64_t, std::pair<ms_rect, bool>> now;
    for (const Cell &c : cells_) {
        if (!c.window || !c.shown) continue;
        const kit::Box b = restBox(c);
        now[c.window] = {onScreen(b),
                         c.minimized || c.key.rfind("flt:", 0) == 0};
    }
    for (const auto &[win, at] : now) {
        const ms_rect &box = at.first;
        auto it = tilesSent_.find(win);
        if (it != tilesSent_.end() && it->second.second == at.second && it->second.first.x == box.x && it->second.first.y == box.y &&
            it->second.first.w == box.w && it->second.first.h == box.h)
            continue;
        ui::DockTile t;
        t.window = win, t.rect = box, t.tray = at.second, t.radius = int(cellRadius()), t.iconPx = int(std::min({icon, float(box.w), float(box.h)}));
        tiles_(t);
    }
    tilesSent_ = std::move(now);
}

// The plugin's placements over the host's layout: a cell it placed goes there, one it didn't isn't
// shown. Before its first place, the host's own layout stands.
void WasmBarView::applyPlacements() {
    if (!layout() || !placedOnce_) return;
    float end = 0;
    for (Cell &c : cells_) {
        auto it = placements_.find(c.handle);
        if (it == placements_.end()) {
            c.shown = false;
            continue;
        }
        const Placement &p = it->second;
        c.x = p.x, c.y = p.y, c.w = p.w, c.h = p.h;
        if (c.fixW > 0 && p.w > 0 && p.h > 0) {
            // A widget's size is the host's: centred in the rect given (the bar can't signal through it).
            c.x = p.x + (p.w - c.fixW) / 2, c.y = p.y + (p.h - c.fixH) / 2, c.w = c.fixW, c.h = c.fixH;
            c.iconSize = std::round(c.fixW * 0.6f);
        }
        c.iconSize = p.icon, c.opacity = p.opacity, c.scrolls = p.scrolls;
        c.shown = p.w > 0 && p.h > 0 && p.opacity > 0;
        if (c.scrolls) end = std::max(end, flowVertical_ ? p.y + p.h : p.x + p.w);
    }
    const kit::Box &a = scrollArea_;
    scrollMax_ = flowScroll_ ? std::max(0.f, end - (flowVertical_ ? a.y + a.h : a.x + a.w)) : 0.f;
    scroll_ = std::clamp(scroll_, 0.f, scrollMax_);
    if (!hovered_.empty() && !cellFor(hovered_)) hovered_.clear();
}

namespace {
template <typename T>
bool readAt(const uint8_t *in, size_t len, size_t &at, T &v) {
    if (at + sizeof(T) > len) return false;
    std::memcpy(&v, in + at, sizeof(T));
    at += sizeof(T);
    return true;
}
}  // namespace

namespace {
// While a frame or a flight is painted, the bar's own request for its next frame is kept aside: the same
// surface paints them all, and a paint takes the request as answered (the bar then stood still, half way
// through a motion, until something else woke it).
struct KeepRequest {
    Surface &s;
    bool was;
    explicit KeepRequest(Surface &of) : s(of), was(std::exchange(of.wantsFrame, false)) {}
    ~KeepRequest() { s.wantsFrame = s.wantsFrame || was; }
};
}  // namespace

// The frames the style lists, each a paint of the bar's surface with bar-layout.painting saying which.
void WasmBarView::recordFrames() {
    // surface.extent stays the bar's: a frame's size is its canvas's (canvas.extent) only.
    const float barW = surface_->w, barH = surface_->h;
    auto record = [&](uint32_t kind, float w, float h) {
        painting_ = kind;
        KeepRequest keep(*surface_);
        SkPictureRecorder rec;
        SkCanvas *rc = rec.beginRecording(w, h);
        ui_.begin(rc, gpu_, theme_, host_.timeMs(), model_.windowRadius, w, h);
        const bool ok = ext::paintSurface(*surface_, ui_, {0, 0, w, h});
        ui_.end();
        painting_ = 0;
        surface_->w = barW, surface_->h = barH;
        sk_sp<SkPicture> pic = rec.finishRecordingAsPicture();
        return ok ? pic : nullptr;
    };
    auto raster = [](const sk_sp<SkPicture> &pic) -> sk_sp<SkImage> {
        if (!pic) return nullptr;
        const int px = int(ui::kFrameCanon * 2);
        sk_sp<SkSurface> s = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(px, px));
        if (!s) return nullptr;
        s->getCanvas()->clear(SK_ColorTRANSPARENT);
        s->getCanvas()->scale(2, 2);
        s->getCanvas()->drawPicture(pic);
        return s->makeImageSnapshot();
    };
    launcherFrame_ = decl_.hints.frameLauncher ? record(1, ui::kLauncherFrameW, ui::kLauncherFrameH) : nullptr;
    popoutFrame_ = decl_.hints.framePopout ? raster(record(2, ui::kFrameCanon, ui::kFrameCanon)) : nullptr;
    cardFrame_ = decl_.hints.frameCard ? raster(record(3, ui::kFrameCanon, ui::kFrameCanon)) : nullptr;
}

// ---- windows on their way into the bar and back (WIT window-motion) ----

namespace {
constexpr int kFlightMargin = 48;    // round the way it takes: room for what the plugin draws beside it
constexpr double kFlightSlowMs = 12;  // the plugin's own time for a frame; three over it in a row and the host flies them
double threadMs() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return double(ts.tv_sec) * 1e3 + double(ts.tv_nsec) / 1e6;
}
}  // namespace

uint32_t WasmBarView::flightMs(bool minimizing) const {
    if (flightsOff_ || !drawsContent() || !(inst_->perms & plugins::PermWindowsAnimate)) return 0;
    return minimizing ? decl_.hints.minimizeMs : decl_.hints.restoreMs;
}

uint32_t WasmBarView::popoutMs(bool closing) const {
    if (flightsOff_ || !drawsContent() || !canvas_) return 0;
    return closing ? decl_.hints.popoutCloseMs : decl_.hints.popoutOpenMs;
}

ms_rect WasmBarView::launchTile(const ms_rect &r) const {
    for (const Cell &c : cells_) {
        const ms_rect at = onScreen(restBox(c));
        kit::Box icon{};
        float px = 0;
        if (c.window && at.x == r.x && at.y == r.y && iconOf(c.window, icon, px))
            return {int32_t(std::lround(icon.x)), int32_t(std::lround(icon.y)), int32_t(std::lround(icon.w)), int32_t(std::lround(icon.h))};
    }
    return r;
}

// Over the window and its tile, on the screen; as large as it has been, so it never shrinks under a picture.
void WasmBarView::placeFlight(ms_handle node, Flying &fl) {
    const ms_rect a = fl.f.box;
    ms_rect b{int(std::floor(fl.tile.x)), int(std::floor(fl.tile.y)), int(std::ceil(fl.tile.w)) + 1, int(std::ceil(fl.tile.h)) + 1};
    // And where its slot rests, when its icon is still on the way there.
    kit::Box now{}, cell{};
    float px = 0;
    if (iconOf(fl.f.iconOf, now, px, &cell)) {
        const int cx0 = std::min(b.x, int(cell.x)), cy0 = std::min(b.y, int(cell.y));
        b.w = std::max(b.x + b.w, int(cell.x + cell.w) + 1) - cx0, b.h = std::max(b.y + b.h, int(cell.y + cell.h) + 1) - cy0;
        b.x = cx0, b.y = cy0;
    }
    int x0 = std::min(a.x, b.x) - kFlightMargin, y0 = std::min(a.y, b.y) - kFlightMargin;
    int x1 = std::max(a.x + a.w, b.x + b.w) + kFlightMargin, y1 = std::max(a.y + a.h, b.y + b.h) + kFlightMargin;
    if (fl.area.w > 0) {
        x0 = std::min(x0, fl.area.x), y0 = std::min(y0, fl.area.y);
        x1 = std::max(x1, fl.area.x + fl.area.w), y1 = std::max(y1, fl.area.y + fl.area.h);
    }
    x0 = std::max(x0, 0), y0 = std::max(y0, 0), x1 = std::min(x1, int(inst_->world().output.rect.w)), y1 = std::min(y1, int(inst_->world().output.rect.h));
    const ms_rect r{x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0)};
    if (r.x == fl.area.x && r.y == fl.area.y && r.w == fl.area.w && r.h == fl.area.h) return;
    fl.area = r;
    host_.nodeSet(node, Node().screen().rect(r.x, r.y, r.w, r.h).z(fl.f.z).order(fl.f.order).opacity(1.f).shadow(false).rim(false).catchPointer(false).instant());
    host_.canvasSize(node, int32_t(std::lround(r.w * model_.scale)), int32_t(std::lround(r.h * model_.scale)), false);
    if (fl.still) fl.still->size(float(r.w), float(r.h), model_.scale);
    if (!fl.body) return;
    host_.nodeSet(fl.body, Node().screen().rect(r.x, r.y, r.w, r.h).z(fl.f.z).order((fl.f.order ? fl.f.order : fl.f.z) - 0.004f).catchPointer(false).instant());
    host_.canvasSize(fl.body, int32_t(std::lround(r.w * model_.scale)), int32_t(std::lround(r.h * model_.scale)), false);
}

void WasmBarView::flightDamage(ms_handle node, Flying &fl) {
    fl.due = true;
    host_.canvasDamage(node);
    if (fl.body) host_.canvasDamage(fl.body);
    if (fl.still) fl.still->damage();
}

ms_handle WasmBarView::flightOpen(const WindowFlight &f) {
    if (!lengthOf(f) || !surface_ || !surface_->obj || model_.width <= 0 || (!f.popout && !host_.canNodeTexture())) return 0;
    Flying fl;
    fl.f = f;
    fl.tile = {float(f.tile.x), float(f.tile.y), float(f.tile.w), float(f.tile.h)};
    if (float px = 0; iconOf(f.iconOf, fl.tile, px)) fl.f.iconPx = px;  // its icon as the bar shows it now
    if (!f.popout && f.snapshot) {
        ms_texture tx{};
        if (!host_.nodeTexture(f.snapshot, tx)) return 0;
        fl.snap = f.snapshot, fl.borrowed = true;
    } else if (!f.popout) {
        fl.snap = host_.nodeCreate(MS_NODE_SNAPSHOT);
        if (!fl.snap) return 0;
        ms_texture tx{};
        // (No picture of a window hidden from captures: the host's own flight shows it.)
        host_.nodeSnapshot(fl.snap, f.surface);
    if (!host_.nodeTexture(fl.snap, tx)) {
            host_.nodeDestroy(fl.snap);
            return 0;
        }
        host_.nodeSet(fl.snap, Node().screen().rect(0, 0, 0, 0).opacity(0.f).shadow(false).rim(false).catchPointer(false).instant());
    }
    const ms_handle node = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node) {
        if (fl.snap && !fl.borrowed) host_.nodeDestroy(fl.snap);
        return 0;
    }
    if ((fl.body = host_.nodeCreate(MS_NODE_CANVAS))) host_.nodeSet(fl.body, Node().material(MS_MATERIAL_NONE).shadow(false).rim(false).opacity(1.f).instant());
    placeFlight(node, fl);
    if (f.order > f.z + 0.1f) {
        fl.still = std::make_unique<ui::GlassStill>(host_, gpu_);
        if (!fl.still->open(node, float(fl.area.w), float(fl.area.h), model_.scale)) fl.still.reset();
    }
    flightDamage(node, fl);
    flights_[node] = std::move(fl);
    return node;
}

bool WasmBarView::flightStep(ms_handle flight, float t) {
    auto it = flights_.find(flight);
    if (it == flights_.end() || it->second.failed || flightsOff_ || !inst_->alive() || !lengthOf(it->second.f)) return false;
    Flying &fl = it->second;
    // Its icon may be on the way itself (the bar makes room, a minimized one goes to its place): followed
    // softly, and met by the end whatever it did.
    kit::Box to{float(fl.f.tile.x), float(fl.f.tile.y), float(fl.f.tile.w), float(fl.f.tile.h)};
    float px = fl.f.iconPx;
    iconOf(fl.f.iconOf, to, px);
    const float k = t >= 1.f ? 1.f : std::max(1.f - std::exp(-(t - fl.t) * float(lengthOf(fl.f)) * 0.022f), (t - fl.t) / std::max(1e-3f, 1.f - fl.t));
    auto near = [&](float &v, float want) { v += (want - v) * std::clamp(k, 0.f, 1.f); };
    near(fl.tile.x, to.x), near(fl.tile.y, to.y), near(fl.tile.w, to.w), near(fl.tile.h, to.h), near(fl.f.iconPx, px);
    placeFlight(flight, fl);
    const bool lands = t >= 1.f && fl.t < 1.f && !fl.f.popout && !fl.f.asPopout;
    fl.t = t;
    if (lands)
        host_.debug("window motion: window " + std::to_string(fl.f.window) + (fl.f.minimizing ? " into" : " out of") + " the bar at " +
                    std::to_string(std::lround(fl.tile.x + fl.tile.w / 2)) + "," + std::to_string(std::lround(fl.tile.y + fl.tile.h / 2)));
    // Coming back, its program draws anew (another size, what changed meanwhile): the picture follows.
    if (!fl.f.popout && !fl.borrowed && fl.f.surface && !fl.f.minimizing && ++fl.steps % 8 == 0) {
        host_.nodeSnapshot(fl.snap, fl.f.surface);
        fl.fresh = true;
        if (fl.still) fl.still->renew();
    }
    flightDamage(flight, fl);
    return true;
}

void WasmBarView::flightAim(ms_handle flight, const ms_rect &box, const ms_rect &tile) {
    auto it = flights_.find(flight);
    if (it == flights_.end()) return;
    it->second.f.box = box, it->second.f.tile = tile;
    placeFlight(flight, it->second);
    flightDamage(flight, it->second);
}

void WasmBarView::flightGlass(ms_handle flight, uint32_t material) {
    if (auto it = flights_.find(flight); it != flights_.end()) it->second.f.glass = material;
}

namespace {
// A closed outline of points as few arcs and lines, each point within `tol` px of them. (The core measures
// the exact distance to the pieces: its glass, lens, rim and shadow have no facets then.)
std::vector<ui::emerge::Piece> fitOutline(const std::vector<swr_point> &p, float tol) {
    using ui::emerge::Piece;
    using ui::emerge::V2;
    const size_t n = p.size();
    auto at = [&](size_t i) { return V2{p[i % n].x, p[i % n].y}; };
    auto fit = [&](size_t i, size_t j, Piece &out) {
        const V2 a = at(i), b = at(j), m = at(i + (j - i) / 2);
        const float dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
        if (len < 1e-3f) return false;
        bool flat = true;
        for (size_t k = i + 1; k < j && flat; ++k) {
            const V2 q = at(k);
            const float along = ((q.x - a.x) * dx + (q.y - a.y) * dy) / len;
            flat = std::fabs((q.x - a.x) * dy - (q.y - a.y) * dx) <= tol * len && along >= -tol && along <= len + tol;
        }
        if (flat) return out = Piece::seg(a, b), true;
        // The circle through its ends and middle.
        const double ax = m.x - a.x, ay = m.y - a.y, bx = dx, by = dy, d = 2 * (ax * by - ay * bx);
        if (std::fabs(d) < 1e-6) return false;
        const double a2 = ax * ax + ay * ay, b2 = bx * bx + by * by;
        const double ux = (by * a2 - ay * b2) / d, uy = (ax * b2 - bx * a2) / d, r = std::hypot(ux, uy);
        if (r > 2e4) return false;
        const V2 c{float(a.x + ux), float(a.y + uy)};
        for (size_t k = i + 1; k < j; ++k) {
            const V2 q = at(k), h{(at(k - 1).x + q.x) / 2, (at(k - 1).y + q.y) / 2};
            if (std::fabs(std::hypot(q.x - c.x, q.y - c.y) - r) > tol || std::fabs(std::hypot(h.x - c.x, h.y - c.y) - r) > 2 * tol + 0.3f) return false;
        }
        constexpr float kTurn = 6.2831853f;
        const bool clockwise = d > 0;  // on the screen: the angle grows
        const float t0 = std::atan2(a.y - c.y, a.x - c.x);
        float t1 = std::atan2(b.y - c.y, b.x - c.x);
        if (clockwise && t1 < t0) t1 += kTurn;
        if (!clockwise && t1 > t0) t1 -= kTurn;
        if (std::fabs(t1 - t0) > 3.2f) return false;
        out = Piece::arcOf(c, float(r), t0, t1);
        return true;
    };
    std::vector<Piece> out;
    for (size_t i = 0; i < n;) {
        Piece best = Piece::seg(at(i), at(i + 1));
        size_t j = i + 1;
        for (Piece q; j < n && fit(i, j + 1, q); ++j) best = q;
        out.push_back(best);
        i = j;
    }
    return out;
}

// About the largest upright box inside a closed outline (canvas px).
ms_frect boxWithin(const std::vector<swr_point> &o, float y0, float y1) {
    constexpr int kRows = 24;
    float left[kRows], right[kRows];
    const float dy = (y1 - y0) / kRows;
    for (int i = 0; i < kRows; ++i) {
        const float y = y0 + (float(i) + 0.5f) * dy;
        left[i] = 1e9f, right[i] = -1e9f;
        for (size_t k = 0; k < o.size(); ++k) {
            const swr_point &a = o[k], &b = o[(k + 1) % o.size()];
            if ((a.y <= y) == (b.y <= y)) continue;
            const float x = a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y);
            left[i] = std::min(left[i], x), right[i] = std::max(right[i], x);
        }
    }
    ms_frect best{};
    for (int i = 0; i < kRows; ++i) {
        float l = left[i], r = right[i];
        for (int j = i; j < kRows; ++j) {
            l = std::max(l, left[j]), r = std::min(r, right[j]);
            if (r <= l) break;
            if (const float h = float(j - i + 1) * dy; (r - l) * h > best.w * best.h) best = {l, y0 + float(i) * dy, r - l, h};
        }
    }
    return best;
}
}  // namespace

// The body the plugin gave the flight's shape: the core's own glass, lens, rim and shadow inside it, with the
// window's picture (its canvas) between the glass and the edge's light, and under all else the plugin drew. (The plugin gives an outline and never sees what is behind it.)
void WasmBarView::flightBody(Flying &fl) {
    if (fl.body && fl.f.look) host_.nodeGlass(fl.body, fl.look ? &*fl.look : &fl.f.look->glass);
    if (fl.body) glassInside(fl.body, fl.outline, fl.f.radius, fl.f.glass, fl.bodyAlpha);
}

void WasmBarView::glassInside(ms_handle node, std::vector<swr_point> &o, float radius, uint32_t material, float alpha) {
    ms_outline_piece pieces[MS_OUTLINE_PIECES_MAX];
    uint32_t n = 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    if (o.size() >= 3) {
        double area = 0;
        for (size_t i = 0; i < o.size(); ++i) {
            const swr_point &a = o[i], &b = o[(i + 1) % o.size()];
            area += double(a.x) * b.y - double(b.x) * a.y;
            x0 = std::min(x0, a.x), y0 = std::min(y0, a.y), x1 = std::max(x1, a.x), y1 = std::max(y1, a.y);
        }
        if (area < 0) std::reverse(o.begin(), o.end());  // clockwise on the screen
        if (std::fabs(area) > 8)
            for (float tol = 0.12f; !n && tol < 6.f; tol *= 1.7f) n = ui::emerge::pieces(fitOutline(o, tol), {0, 0}, 1.f, pieces, MS_OUTLINE_PIECES_MAX);
    }
    if (!n) {
        host_.nodeSet(node, Node().material(MS_MATERIAL_NONE).rim(false).shadow(false).instant());
        host_.nodeEdgeOutline(node, nullptr, 0, nullptr, ms_frect{}, 0.f, 0);
        host_.itemRevealF(node, nullptr, nullptr);
        return;
    }
    // Its box, for what the core does by boxes (a shadow left out under the caster, and under what lies at its
    // height): one inside the outline, never the one round it.
    ms_freveal rv{};
    rv.box = boxWithin(o, y0, y1);
    rv.radius = std::min({radius, rv.box.w / 2, rv.box.h / 2});
    rv.curve = MS_CURVE_INSTANT;
    x0 = std::floor(x0), y0 = std::floor(y0), x1 = std::ceil(x1), y1 = std::ceil(y1);
    host_.nodeSet(node, Node().material(material).rim(true).shadow(true).opacity(alpha).instant());
    ms_foutline cut{};  // the picture is cut to the outline, not to that box
    for (float &k : cut.corners) k = rv.radius;
    host_.itemRevealF(node, &rv, &cut);
    // (Its content right up to the edge, half covered on it: a plain card's.)
    host_.nodeEdgeOutline(node, pieces, n, nullptr, {x0, y0, x1 - x0, y1 - y0}, -0.5f, MS_EDGE_COVER);
}

void WasmBarView::flightDrop(ms_handle node, Flying &fl) {
    fl.picture.reset();
    fl.still.reset();
    if (fl.snap && !fl.borrowed) host_.nodeDestroy(fl.snap);
    if (fl.body) gpu_.forget(fl.body), host_.nodeDestroy(fl.body);
    gpu_.forget(node);
    host_.nodeDestroy(node);
}

void WasmBarView::flightClose(ms_handle flight) {
    auto it = flights_.find(flight);
    if (it == flights_.end()) return;
    flightDrop(flight, it->second);
    flights_.erase(it);
}

// The window's picture with its corners rounded (unless its outline cuts them), mipmapped (it ends the size of an icon). Asked of the core at
// every paint: one hidden from captures meanwhile has none any more.
void WasmBarView::flightPicture(SkCanvas *c, Flying &fl) {
    if (fl.f.popout) {
        const sk_sp<SkPicture> pic = fl.f.popout();
        if (!pic || (pic.get() == fl.shows && fl.picture) || !c->recordingContext()) return;
        fl.shows = pic.get();  // (the popout keeps it until it has another)
        const float s = float(model_.scale > 0 ? model_.scale : 1.0), w = float(fl.f.box.w), h = float(fl.f.box.h);
        const SkImageInfo info = SkImageInfo::Make(int(std::lround(w * s)), int(std::lround(h * s)), kRGBA_8888_SkColorType, kPremul_SkAlphaType);
        const sk_sp<SkSurface> to = SkSurfaces::RenderTarget(c->recordingContext(), skgpu::Budgeted::kYes, info, 0, kTopLeft_GrSurfaceOrigin, nullptr, true);
        if (!to) return;
        to->getCanvas()->clear(SK_ColorTRANSPARENT);
        to->getCanvas()->scale(float(info.width()) / w, float(info.height()) / h);
        if (!fl.square) to->getCanvas()->clipRRect(SkRRect::MakeRectXY(SkRect::MakeWH(w, h), fl.f.radius, fl.f.radius), true);
        to->getCanvas()->drawPicture(pic);
        fl.picture = to->makeImageSnapshot();
        return;
    }
    ms_texture tx{};
    if (!host_.nodeTexture(fl.snap, tx) || tx.width <= 0 || tx.height <= 0) {
        fl.picture.reset();
        return;
    }
    if (!fl.fresh && fl.picture) return;
    fl.fresh = false;
    const sk_sp<SkImage> raw = gpu_.borrow(tx.texture, tx.format, tx.width, tx.height);
    if (!raw || !c->recordingContext()) return;
    const SkImageInfo info = SkImageInfo::Make(tx.width, tx.height, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    const sk_sp<SkSurface> s = SkSurfaces::RenderTarget(c->recordingContext(), skgpu::Budgeted::kYes, info, 0, kTopLeft_GrSurfaceOrigin, nullptr, true);
    if (!s) return;
    s->getCanvas()->clear(SK_ColorTRANSPARENT);
    const float r = fl.f.radius * float(tx.width) / float(std::max(1, fl.f.box.w));
    if (!fl.square) s->getCanvas()->clipRRect(SkRRect::MakeRectXY(SkRect::MakeWH(float(tx.width), float(tx.height)), r, r), true);
    s->getCanvas()->drawImage(raw, 0, 0);
    fl.picture = s->makeImageSnapshot();
}

// The plugin's paint of this step. (`gpu`: a canvas on the GPU, for the window's picture.)
void WasmBarView::flightRecord(SkCanvas *gpu, Flying &fl) {
    fl.due = false;
    fl.over.reset(), fl.inside.reset(), fl.bent.clear(), fl.look.reset();
    if (fl.square != glassFlights_) fl.square = glassFlights_, fl.fresh = true, fl.shows = nullptr;
    flightPicture(gpu, fl);
    if (!fl.picture || fl.failed || !surface_ || !inst_->alive()) return fl.outline.clear(), flightBody(fl);
    const float w = float(fl.area.w), h = float(fl.area.h);
    if (icons_) icons_->frame(2);
    const float barW = surface_->w, barH = surface_->h;
    // Recorded, then drawn: what is timed is the plugin's own work.
    SkPictureRecorder rec, recIn;
    SkCanvas *rc = rec.beginRecording(w, h);
    fl.in = recIn.beginRecording(w, h);
    painting_ = 4, flying_ = &fl;
    fl.outline.clear();
    KeepRequest keep(*surface_);
    const double from = threadMs();
    ui_.begin(rc, gpu_, theme_, host_.timeMs(), model_.windowRadius, w, h);
    const bool ok = ext::paintSurface(*surface_, ui_, {0, 0, w, h});
    ui_.end();
    const double took = threadMs() - from;
    painting_ = 0, flying_ = nullptr;
    surface_->w = barW, surface_->h = barH;
    fl.in = nullptr;
    fl.over = rec.finishRecordingAsPicture(), fl.inside = recIn.finishRecordingAsPicture();
    if (!ok) fl.failed = true, fl.outline.clear(), fl.over.reset(), fl.inside.reset();
    glassFlights_ = !fl.outline.empty();
    flightBody(fl);
    slowFlights_ = took > kFlightSlowMs ? slowFlights_ + 1 : 0;
    if (slowFlights_ >= 3 && !flightsOff_) {
        flightsOff_ = true;
        char b[128];
        std::snprintf(b, sizeof b, "its window animation takes %.0f ms a frame: the built-in one is used", took);
        inst_->log(2, b);
    }
}

bool WasmBarView::flightPaint(ms_handle node, const ms_canvas_target &t) {
    auto it = flights_.find(node);
    if (it == flights_.end())
        it = std::find_if(flights_.begin(), flights_.end(), [&](const auto &f) { return f.second.body == node || (f.second.still && f.second.still->node() == node); });
    if (it == flights_.end()) return false;
    Flying &fl = it->second;
    if (fl.still && fl.still->node() == node) {
        const auto picture = [&](SkCanvas *c) {
            if (fl.due) flightRecord(c, fl);
            return fl.picture;
        };
        fl.still->paint(t, picture, float(fl.f.box.w), float(fl.f.box.h), [&](SkCanvas *c) {
            if (fl.due) flightRecord(c, fl);
            for (const Flying::Bent &b : fl.bent) fl.still->mesh(c, b.v, b.i, b.alpha);
        });
        return true;
    }
    gpu_.keepInPlace(node);  // it samples the core's texture
    ui::Gpu::Painting painting(gpu_, node, t);
    SkCanvas *c = painting.canvas();
    if (!c) return true;
    c->clear(SK_ColorTRANSPARENT);
    if (fl.due) flightRecord(c, fl);
    if (const sk_sp<SkPicture> &pic = node == fl.body ? fl.inside : fl.over) {
        c->save();
        c->scale(float(t.width) / float(fl.area.w), float(t.height) / float(fl.area.h));
        c->drawPicture(pic);
        c->restore();
    }
    painting.done();
    return true;
}

namespace {
// draw-glass's outline, kept inside w x h: the shadow it casts is no way to darken the rest of the screen.
bool readOutline(const uint8_t *in, size_t len, size_t at, float w, float h, float dy, std::vector<swr_point> &o, float &alpha) {
    uint32_t n = 0;
    if (!readAt(in, len, at, alpha) || !readAt(in, len, at, n) || n < 3 || n > 512 || len - at != size_t(n) * 8 || !std::isfinite(alpha)) return false;
    for (uint32_t i = 0; i < n; ++i) {
        swr_point p{};
        if (!readAt(in, len, at, p.x) || !readAt(in, len, at, p.y) || !std::isfinite(p.x) || !std::isfinite(p.y)) return false;
        p.x = std::clamp(p.x, 0.f, w), p.y = std::clamp(p.y - dy, 0.f, h);
        if (o.empty() || std::hypot(p.x - o.back().x, p.y - o.back().y) > 0.05f) o.push_back(p);
    }
    while (o.size() > 1 && std::hypot(o.front().x - o.back().x, o.front().y - o.back().y) <= 0.05f) o.pop_back();
    return true;
}
}  // namespace

// popout-look, flight-look: kept within what can still be read on and costs little.
int32_t WasmBarView::lookOp(const uint8_t *in, size_t len) {
    size_t at = 0;
    uint32_t which = 0, has = 0;
    float v[9];
    if (!readAt(in, len, at, which) || !readAt(in, len, at, has)) return -1;
    static constexpr float kLeast[9] = {0, 0, 1, 0, 0, 0.1f, 0.7f, 0, 0.3f}, kMost[9] = {40, 40, 8, 1, 4, 1, 1.3f, 2.5f, 1};
    for (int i = 0; i < 9; ++i) {
        if (!readAt(in, len, at, v[i]) || !std::isfinite(v[i])) return -1;
        v[i] = std::clamp(v[i], kLeast[i], kMost[i]);
    }
    const ms_glass_look look{v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]};
    if (which == 0) {
        popoutLook_.reset();
        if (has) popoutLook_ = PopoutLook{look, v[8]};
        return 0;
    }
    if (which != 1 || !has || painting_ != 4 || !flying_ || !flying_->f.look) return -1;  // (a card that isn't the bar's keeps its own)
    flying_->look = look;
    return 0;
}

int32_t WasmBarView::flightOp(uint32_t op, const uint8_t *in, size_t len, swr_out *out) {
    if (op == SWR_BAR_LAYOUT_FLIGHT_GLASS && painting_ == 0 && strip()) {
        // While it paints the bar itself: the dock's glass, on the paint's own canvas.
        size_t at = 0;
        uint64_t canvas = 0;
        if (!readAt(in, len, at, canvas)) return -1;
        Canvas *cv = inst_->paintCanvas(canvas);
        if (!cv || !cv->ui || cv->surface != surface_) return -1;
        std::vector<swr_point> o;
        float alpha = 1;
        const ms_rect r = rect();
        if (!readOutline(in, len, at, float(r.w), float(r.h), float(strip()), o, alpha)) return -1;
        dockOutlineNew_ = std::move(o);
        return 0;
    }
    if (!flying_ || painting_ != 4) return -1;
    Flying &fl = *flying_;
    if (op == SWR_BAR_LAYOUT_FLIGHT) {
        std::string b;
        auto put = [&](const auto &v) { b.append(reinterpret_cast<const char *>(&v), sizeof v); };
        auto rectOf = [&](const ms_rect &r) { put(float(r.x - fl.area.x)), put(float(r.y - fl.area.y)), put(float(r.w)), put(float(r.h)); };
        put(fl.f.window);
        put(uint32_t((fl.f.minimizing ? 1 : 0) | (fl.f.translucent ? 2 : 0)));
        put(fl.t);
        rectOf(fl.f.box), put(fl.f.radius);
        put(fl.tile.x - float(fl.area.x)), put(fl.tile.y - float(fl.area.y)), put(fl.tile.w), put(fl.tile.h), put(fl.f.tileRadius), put(fl.f.iconPx);
        put(uint32_t(SkColor4f{fl.f.body[0], fl.f.body[1], fl.f.body[2], fl.f.body[3]}.toSkColor()));
        put(uint32_t(fl.f.appId.size()));
        b += fl.f.appId;
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    size_t at = 0;
    uint64_t canvas = 0;
    if (!readAt(in, len, at, canvas)) return -1;
    // The paint's own canvas only: never a raster, whose pixels a plugin may read.
    Canvas *cv = inst_->paintCanvas(canvas);
    if (!cv || !cv->ui || !cv->c || cv->surface != surface_) return -1;
    if (op == SWR_BAR_LAYOUT_FLIGHT_GLASS) {
        float alpha = 1;
        std::vector<swr_point> o;
        if (!readOutline(in, len, at, float(fl.area.w), float(fl.area.h), 0.f, o, alpha)) return -1;
        fl.outline = std::move(o);
        fl.glassAlpha = std::clamp(alpha, 0.f, 1.f), fl.bodyAlpha = fl.glassAlpha * fl.f.opacity;
        return 0;
    }
    if (op == SWR_BAR_LAYOUT_FLIGHT_WINDOW) {
        float alpha = 1;
        uint32_t nv = 0, ni = 0;
        if (!readAt(in, len, at, alpha) || !readAt(in, len, at, nv) || !readAt(in, len, at, ni) || nv > 65535 || ni > 393210) return -1;
        if (len - at != size_t(nv) * sizeof(swr_vertex) + size_t(ni) * 2 || !fl.picture) return -1;
        std::vector<swr_vertex> vs(nv);
        std::vector<uint16_t> is(ni);
        std::memcpy(vs.data(), in + at, nv * sizeof(swr_vertex));
        std::memcpy(is.data(), in + at + nv * sizeof(swr_vertex), size_t(ni) * 2);
        alpha = std::isfinite(alpha) ? std::clamp(alpha, 0.f, 1.f) : 1.f;
        if (fl.still && fl.bent.size() < 8) {
            Flying::Bent b;
            const SkMatrix m = cv->c->getTotalMatrix();
            b.v.reserve(nv);
            for (const swr_vertex &v : vs) {
                if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.u) || !std::isfinite(v.v) || std::fabs(v.x) > 1e5f || std::fabs(v.y) > 1e5f) return -1;
                const SkPoint p = m.mapPoint({v.x, v.y});
                b.v.push_back({p.x(), p.y(), v.u, v.v});
            }
            b.i = is, b.alpha = alpha * fl.f.opacity;
            fl.bent.push_back(std::move(b));
        }
        if (!fl.outline.empty() && fl.in && fl.body) {
            // In the glass, which fades it with itself.
            fl.in->save();
            fl.in->setMatrix(cv->c->getTotalMatrix());
            const bool ok = plugins::draw::drawMesh(fl.in, vs.data(), nv, is.data(), ni, fl.picture, std::min(1.f, alpha / std::max(fl.glassAlpha, 1e-3f)), SWR_BLEND_NORMAL, SWR_SAMPLING_SMOOTH, {});
            fl.in->restore();
            return ok ? 0 : -1;
        }
        return plugins::draw::drawMesh(cv->c, vs.data(), nv, is.data(), ni, fl.picture, alpha * fl.f.opacity, SWR_BLEND_NORMAL, SWR_SAMPLING_SMOOTH, {}) ? 0 : -1;
    }
    float r[4] = {}, alpha = 1;
    for (float &v : r)
        if (!readAt(in, len, at, v) || !std::isfinite(v) || std::fabs(v) > 1e5f) return -1;
    if (!readAt(in, len, at, alpha) || !std::isfinite(alpha) || r[2] <= 0 || r[3] <= 0) return -1;
    const float px = std::min({r[2], r[3], 256.f});
    ui::AppIcons::Fx fx;
    fx.opacity = std::clamp(alpha, 0.f, 1.f);
    if (icons_) icons_->draw(*cv->ui, fl.f.appId, SkRect::MakeXYWH(r[0] + (r[2] - px) / 2, r[1] + (r[3] - px) / 2, px, px), fx);
    return 0;
}

bool WasmBarView::drawFrame(SkCanvas *c, ui::FrameKind kind, const SkRect &box) const {
    if (kind == ui::FrameKind::Launcher) {
        if (!launcherFrame_) return false;
        c->save();
        c->translate(box.x(), box.y());
        c->scale(box.width() / ui::kLauncherFrameW, box.height() / ui::kLauncherFrameH);
        c->drawPicture(launcherFrame_);
        c->restore();
        return true;
    }
    const sk_sp<SkImage> &img = kind == ui::FrameKind::Popout ? popoutFrame_ : cardFrame_;
    if (!img) return false;
    // Nine slices: the corners as painted (shrunk only for a box smaller than two of them).
    const int in = int(ui::kFrameInset * 2), px = img->width();
    const float k = std::min({1.f, box.width() / (2 * ui::kFrameInset), box.height() / (2 * ui::kFrameInset)});
    if (k < 1.f) {
        c->drawImageRect(img, box, SkSamplingOptions(SkFilterMode::kLinear));
        return true;
    }
    c->save();
    c->translate(box.x(), box.y());
    c->scale(0.5f, 0.5f);
    c->drawImageNine(img.get(), SkIRect::MakeLTRB(in, in, px - in, px - in), SkRect::MakeWH(box.width() * 2, box.height() * 2), SkFilterMode::kLinear);
    c->restore();
    return true;
}

int32_t WasmBarView::layoutOp(uint32_t op, const uint8_t *in, size_t len, swr_out *out) {
    if (op == SWR_BAR_LAYOUT_PAINTING) {  // any sealed bar
        const uint32_t k = painting_;
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(&k), 4});
        return 0;
    }
    if (op == SWR_BAR_LAYOUT_LOOK) return lookOp(in, len);
    if ((op >= SWR_BAR_LAYOUT_FLIGHT && op <= SWR_BAR_LAYOUT_FLIGHT_ICON) || op == SWR_BAR_LAYOUT_FLIGHT_GLASS) return flightOp(op, in, len, out);
    if (!layout()) return -1;  // only a bar that asked for it ("layout": true)
    switch (op) {
    case SWR_BAR_LAYOUT_DRAWS: {
        const uint32_t v = drawsContent() ? 1 : 0;
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(&v), 4});
        return 0;
    }
    case SWR_BAR_LAYOUT_DRAW: return drawSlot(in, len);
    case SWR_BAR_LAYOUT_WORKSPACES: {
        // (Which numbers there are is the person's desktop: desktop.read's.)
        std::string b;
        auto put32 = [&](uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); };
        if (inst_->seesDesktop())
            for (size_t g = 0; g < model_.groups.size(); ++g) put32(uint32_t(g)), put32(model_.groups[g].fixed), put32(model_.groups[g].active ? 1 : 0);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    case SWR_BAR_LAYOUT_TRAY: {
        // (Which are tray icons isn't secret, their keys say it. That one wants the person is the desktop's to know.)
        std::vector<const Cell *> tray;
        for (const Cell &c : cells_)
            if (c.tray) tray.push_back(&c);
        std::stable_sort(tray.begin(), tray.end(), [](const Cell *a, const Cell *b) { return a->defX < b->defX; });
        std::string b;
        auto put32 = [&](uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); };
        for (const Cell *c : tray) put32(c->handle), put32(c->attention && inst_->seesDesktop() ? 1 : 0);
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    case SWR_BAR_LAYOUT_MENUS: {
        std::string b;
        auto put32 = [&](uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); };
        if (wantsMenus())
            for (const Cell &c : cells_) {
                if (c.kind != Cell::Menu) continue;
                put32(c.handle), put32(uint32_t(c.menu));
                put32(uint32_t((c.key == hovered_) | ((!pressed_.empty() && c.key == pressed_) << 1) | (c.open << 2)));
                put32(uint32_t(c.label.size()));
                b += c.label;
            }
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    case SWR_BAR_LAYOUT_LOOKS: {
        if (!drawsContent()) return -1;
        std::string b;
        auto put32 = [&](uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); };
        for (const Cell &c : cells_) {
            if (c.kind == Cell::Menu) continue;  // MENUS'
            const bool own = c.kind == Cell::Status && !c.running && c.color.a > 0 && !(c.color == theme_.role("colorOnSurface"));
            put32(c.handle);
            put32(uint32_t((c.key == hovered_) | ((!pressed_.empty() && c.key == pressed_) << 1) | (c.open << 2) | (c.active << 3) | (own << 4)));
            put32(SkColor4f{c.color.r, c.color.g, c.color.b, c.color.a}.toSkColor());
            // A glyph's name; never a picture's path (an app's, a tray icon's, the icon pack's).
            std::string icon = c.kind == Cell::Start ? "apps" : c.kind == Cell::App || c.kind == Cell::Clock || c.running ? std::string() : c.icon;
            if (icon.find('/') != std::string::npos) icon.clear();
            put32(uint32_t(icon.size()));
            b += icon;
            put32(uint32_t(c.label.size()));
            b += c.label;
        }
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    case SWR_BAR_LAYOUT_SLOTS: {
        // In the host's own order (left to right on its layout): start, apps, status, shortcuts,
        // the clock, notifications. Nothing that names an app, a window or a shortcut, unless the bar has
        // desktop.read (then it is confined: it cannot send anything out).
        std::vector<const Cell *> order;
        for (const Cell &c : cells_)
            if (c.kind != Cell::Menu) order.push_back(&c);
        // By kind, then where the host's own layout had them (its order within a kind).
        auto rank = [](const Cell *c) {
            switch (c->kind) {
            case Cell::Start: return 0;
            case Cell::App: return 1;
            case Cell::Status: return 2;
            case Cell::Shortcut: return 3;
            case Cell::Clock: return 4;
            case Cell::Notify: return 5;
            case Cell::Menu: break;
            }
            return 6;
        };
        std::stable_sort(order.begin(), order.end(), [&](const Cell *a, const Cell *b) { return rank(a) != rank(b) ? rank(a) < rank(b) : a->defX < b->defX; });
        std::string b;
        auto put32 = [&](uint32_t v) { b.append(reinterpret_cast<const char *>(&v), 4); };
        for (const Cell *c : order) {
            const uint8_t kind = c->kind == Cell::Start      ? SWR_BAR_SLOT_START
                                 : c->kind == Cell::App      ? SWR_BAR_SLOT_APP
                                 : c->kind == Cell::Status   ? SWR_BAR_SLOT_STATUS
                                 : c->kind == Cell::Shortcut ? SWR_BAR_SLOT_SHORTCUT
                                 : c->kind == Cell::Clock    ? SWR_BAR_SLOT_CLOCK
                                                             : SWR_BAR_SLOT_NOTIFICATIONS;
            const bool app = c->kind == Cell::App;
            const uint8_t flags = uint8_t((app && c->pinned) | ((app && c->running) << 1) | ((app && c->focused) << 2) | ((app && c->minimized) << 3));
            put32(c->handle);
            b += char(kind);
            b += char(flags);
            b.append(2, '\0');
            put32(c->group);
            put32(uint32_t(c->status.size()));
            b += c->status;
            // With desktop.read only (Instance::seesDesktop): what the cell shows, its app id and title.
            std::string appId, title;
            if (inst_->seesDesktop() && app) {
                appId = c->icon;
                if (c->window) {
                    const World &world = inst_->world();
                    auto w = world.windows.find(c->window);
                    if (w != world.windows.end()) title = w->second.title.substr(0, 512);
                }
            }
            put32(uint32_t(appId.size()));
            b += appId;
            put32(uint32_t(title.size()));
            b += title;
            put32(uint32_t(c->widget.size()));
            b += c->widget;
            put32(uint32_t(c->data.size()));
            for (const auto &[k, v] : c->data) {
                put32(uint32_t(k.size()));
                b += k;
                put32(uint32_t(v.size()));
                b += v;
            }
        }
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(b.data()), b.size()});
        return 0;
    }
    case SWR_BAR_LAYOUT_PLACE: {
        size_t at = 0;
        uint8_t axis = 0, scroll = 0;
        uint16_t pad = 0;
        float a[4] = {};
        uint32_t n = 0;
        if (!readAt(in, len, at, axis) || !readAt(in, len, at, scroll) || !readAt(in, len, at, pad)) return -1;
        for (float &v : a)
            if (!readAt(in, len, at, v)) return -1;
        if (!readAt(in, len, at, n)) return -1;
        const float W = barW(), H = barH(), S = float(strip());
        auto finite = [](float v) { return std::isfinite(v) ? v : 0.f; };
        std::map<uint32_t, Placement> got;
        for (uint32_t i = 0; i < n && i < 4096; ++i) {
            uint32_t handle = 0, scrolls = 0;
            float v[6] = {};
            if (!readAt(in, len, at, handle)) return -1;
            for (float &f : v)
                if (!readAt(in, len, at, f)) return -1;
            if (!readAt(in, len, at, scrolls)) return -1;
            Placement p;
            // Kept on the bar (a scrolling one may run past its end along the axis).
            const bool sc = scrolls != 0 && scroll != 0;
            const float lim = 4096;
            p.w = std::clamp(finite(v[2]), 0.f, W), p.h = std::clamp(finite(v[3]), 0.f, H);
            p.x = std::clamp(finite(v[0]), sc && !axis ? -lim : 0.f, sc && !axis ? lim : W - p.w);
            p.y = std::clamp(finite(v[1]), sc && axis ? -lim : 0.f, sc && axis ? lim : H - p.h);
            if (S > 0) {  // on one of its two parts, never across
                if (p.y + p.h / 2 < S) p.h = std::min(p.h, S), p.y = std::min(p.y, S - p.h);
                else p.h = std::min(p.h, H - S), p.y = std::max(p.y, S);
            }
            p.icon = std::clamp(finite(v[4]), 0.f, 64.f);
            p.opacity = std::clamp(finite(v[5]), 0.f, 1.f);
            p.scrolls = sc;
            got[handle] = p;
        }
        placements_ = std::move(got);
        flowVertical_ = axis != 0;
        flowScroll_ = scroll != 0;
        scrollArea_ = {std::clamp(finite(a[0]), 0.f, W), std::clamp(finite(a[1]), 0.f, H), 0, 0};
        scrollArea_.w = std::clamp(finite(a[2]), 0.f, W - scrollArea_.x);
        scrollArea_.h = std::clamp(finite(a[3]), 0.f, H - scrollArea_.y);
        placedOnce_ = true;
        applyPlacements();
        hostDirty_ = true;
        if (headroom()) syncCatch();
        sendTiles();
        damage();
        return 0;
    }
    case SWR_BAR_LAYOUT_SCROLL: {
        const float v = scroll_;
        swr_out_bytes(out, {reinterpret_cast<const uint8_t *>(&v), sizeof v});
        return 0;
    }
    }
    return -1;
}

// bar-layout.draw-slot: a slot's picture where the plugin's paint wants it. On the paint's canvas only
// (never a raster the plugin could read back).
int32_t WasmBarView::drawSlot(const uint8_t *in, size_t len) {
    size_t at = 0;
    uint64_t canvas = 0;
    uint32_t handle = 0, hasTint = 0, tint = 0;
    float r[4] = {};
    if (!readAt(in, len, at, canvas) || !readAt(in, len, at, handle)) return -1;
    for (float &v : r)
        if (!readAt(in, len, at, v) || !std::isfinite(v) || std::fabs(v) > 1e5f) return -1;
    if (!readAt(in, len, at, hasTint) || !readAt(in, len, at, tint)) return -1;
    Canvas *cv = inst_->paintCanvas(canvas);
    if (!drawsContent() || !cv || !cv->ui || cv->surface != surface_ || painting_ != 0 || r[2] <= 0 || r[3] <= 0) return -1;
    const auto c = std::find_if(cells_.begin(), cells_.end(), [&](const Cell &x) { return x.handle == handle; });
    if (c == cells_.end()) return -1;
    const float cx = r[0] + r[2] / 2, cy = r[1] + r[3] / 2, px = std::min({r[2], r[3], 256.f});
    const SkColor4f t = SkColor4f::FromColor(tint);
    const ui::Rgba ink = hasTint            ? ui::Rgba{t.fR, t.fG, t.fB, t.fA}
                         : c->color.a > 0   ? c->color
                                            : kit::Palette::from(theme_).colorOnSurface;
    switch (c->kind) {
    case Cell::App: {
        drawnIcons_[handle] = cv->c->getTotalMatrix().mapRect(SkRect::MakeXYWH(cx - px / 2, cy - px / 2, px, px));
        if (c->home) {
            homeTile(*cv->ui, cx, cy, px);
            break;
        }
        if (c->arrange) {
            const SkRect mapped = cv->c->getTotalMatrix().mapRect(SkRect::MakeXYWH(cx - px / 2, cy - px / 2, px, px));
            if (!model_.arrangeFixed) cv->ui->hit("arrange", {mapped.x(), mapped.y(), mapped.width(), mapped.height()});
            arrangeTile(*cv->ui, cx, cy, px);
            break;
        }
        ui::AppIcons::Fx fx;
        fx.shadow = theme_.dark ? 0.45f : 0.25f;
        if (icons_ && !icons_->draw(*cv->ui, c->icon, SkRect::MakeXYWH(cx - px / 2, cy - px / 2, px, px), fx)) iconsWaiting_ = true;
        break;
    }
    case Cell::Clock: {
        const kit::Font f{px, 500};
        kit::text(*cv->ui, c->icon, cx, kit::midBaseline(*cv->ui, f, r[1], r[3]), f, ink, kit::Align::Center);
        break;
    }
    case Cell::Menu: break;  // a text: the plugin's to draw
    case Cell::Start: kit::glyph(*cv->ui, "apps", cx, cy, px, ink); break;
    case Cell::Status:
        if (c->running) {
            drawTray(*cv->ui, *c, cx, cy, px, px, hasTint ? ink : kit::Palette::from(theme_).colorOnSurface);  // (its rect is the plugin's to say: no plate past it)
            break;
        }
        if (c->status == "media-previous" || c->status == "media-next") {
            const bool isPrev = c->status == "media-previous";
            const SkRect mapped = cv->c->getTotalMatrix().mapRect(SkRect::MakeXYWH(cx - px / 2, cy - px / 2, px, px));
            cv->ui->hit(c->key, {mapped.x(), mapped.y(), mapped.width(), mapped.height()});
            const bool restart = isPrev && model_.media.positionAt(int64_t(host_.timeMs())) > 3000;
            kit::drawStateGlyph(*cv->ui, c->key, {cx - px / 2, cy - px / 2, px, px},
                                {isPrev ? kit::StateGlyph::Previous : kit::StateGlyph::Next, 0, restart ? "restart" : "", false, 0},
                                kit::Palette::from(theme_).surfaceContainerLow, 1.f, &ink);
            break;
        }
        [[fallthrough]];
    case Cell::Shortcut:
    case Cell::Notify: kit::glyph(*cv->ui, c->icon, cx, cy, px, ink); break;
    }
    return 0;
}

// The desktop's tile, as the top bar draws it: a rounded square of the theme with the home glyph.
void WasmBarView::homeTile(kit::Ui &ui, float cx, float cy, float px) const {
    const kit::Palette P = kit::Palette::from(theme_);
    kit::fill(ui, {cx - px / 2, cy - px / 2, px, px}, px * 0.28f, P.secondaryContainer);
    kit::glyph(ui, "home", cx, cy, std::round(px * 0.62f), P.colorOnSecondaryContainer);
}

void WasmBarView::arrangeTile(kit::Ui &ui, float cx, float cy, float px) const {
    const kit::Palette P = kit::Palette::from(theme_);
    kit::fill(ui, {cx - px / 2, cy - px / 2, px, px}, px * 0.28f, P.surfaceContainerHighest);
    const float g = std::round(px * 0.78f);
    kit::drawStateGlyph(ui, "arrange", {cx - g / 2, cy - g / 2, g, g},
                        {kit::StateGlyph::TileFloat, model_.arrange == ui::BarModel::Floating ? 100.f : 0.f,
                         kit::tileFloatOn(theme_.windowButtons, model_.width, model_.height), false, 0},
                        P.surfaceContainerHighest, model_.arrangeFixed ? 0.38f : 1.f);
}

// The host's part, in the person's theme: never recorded where the plugin could read it.
void WasmBarView::recordSealed(float w, float h) {
    hostDirty_ = false;
    if (drawsContent() && placedOnce_) {  // the plugin's paint has it all
        hostPicture_.reset();
        return;
    }
    SkPictureRecorder rec;
    SkCanvas *rc = rec.beginRecording(w, h);
    hostUi_.begin(rc, gpu_, theme_, host_.timeMs(), model_.windowRadius, w, h);
    const kit::Palette P = kit::Palette::from(theme_);
    const float R = cellRadius();
    const auto &hint = decl_.hints;
    const float icon = hint.iconSize > 0 ? std::min(hint.iconSize, h - 12) : std::round(h * 0.55f);
    if (icons_) icons_->frame(6);
    bool waiting = false;
    for (const Cell &c : cells_) {
        if (!c.shown) continue;
        const kit::Box b = boxOf(c);
        const float cx = b.x + b.w / 2, cy = b.y + b.h / 2;
        // A laid-out bar's cell: clipped to the scroll area when it scrolls, faded as placed.
        int saves = 0;
        if (c.scrolls && flowScroll_) {
            rc->save(), ++saves;
            rc->clipRect(SkRect::MakeXYWH(scrollArea_.x, scrollArea_.y, scrollArea_.w, scrollArea_.h), true);
        }
        if (c.opacity < 1) rc->saveLayerAlpha(nullptr, U8CPU(std::lround(c.opacity * 255))), ++saves;
        const float cellIcon = c.iconSize > 0 ? c.iconSize : layout() ? std::round(std::min(b.w, b.h) * 0.66f) : icon;
        const float glyphPx = c.iconSize > 0 ? c.iconSize : layout() ? std::round(std::min(b.w, b.h) * 0.5f) : 20.f;
        if (c.open) kit::fill(hostUi_, b, R, P.secondaryContainer);
        else if (c.key == hovered_) kit::fill(hostUi_, b, R, kit::fade(P.colorOnSurface, 0.08f));
        const ui::Rgba ink = c.open ? P.colorOnSecondaryContainer : P.colorOnSurface;
        switch (c.kind) {
        case Cell::Start:
            if (!c.open) kit::fill(hostUi_, b, R, P.secondaryContainer);
            kit::glyph(hostUi_, c.open ? "close" : "apps", cx, cy, layout() ? glyphPx + 2 : 22.f, P.colorOnSecondaryContainer);
            break;
        case Cell::App: {
            if (c.home) {
                if (c.focused) kit::fill(hostUi_, b, R, kit::fade(P.primary, 0.16f));
                homeTile(hostUi_, cx, cy - 2, cellIcon);
                break;
            }
            if (c.arrange) {
                if (!model_.arrangeFixed) hostUi_.hit("arrange", b);
                arrangeTile(hostUi_, cx, cy - 2, cellIcon);
                break;
            }
            const float s = c.minimized ? cellIcon * 0.82f : cellIcon;
            ui::AppIcons::Fx fx;
            fx.opacity = c.minimized ? 0.55f : 1.f;
            fx.shadow = theme_.dark ? 0.45f : 0.25f;
            if (icons_ && !icons_->draw(hostUi_, c.icon, SkRect::MakeXYWH(cx - s / 2, cy - s / 2 - 2, s, s), fx)) waiting = true;
            if (c.running && hint.indicator != "none") {
                const ui::Rgba mark = c.focused ? P.primary : P.colorOnSurfaceVariant;
                const float y = b.y + b.h - 4;
                if (hint.indicator == "line") {
                    const float lw = c.focused ? b.w * 0.5f : b.w * 0.25f;
                    kit::fill(hostUi_, {cx - lw / 2, y - 1, lw, 3}, 1.5f, mark);
                } else {
                    kit::fill(hostUi_, {cx - (c.focused ? 6.f : 2.5f), y - 1.5f, c.focused ? 12.f : 5.f, 4}, 2, mark);
                }
            }
            break;
        }
        case Cell::Status:
            if (c.running) drawTray(hostUi_, c, cx, cy, glyphPx, std::round(glyphPx * 1.2f), ink);
            else if (c.status == "media-previous" || c.status == "media-next") {
                const bool isPrev = c.status == "media-previous";
                const float g = std::round(glyphPx * 1.1f);
                const bool restart = isPrev && model_.media.positionAt(int64_t(host_.timeMs())) > 3000;
                hostUi_.hit(c.key, b);
                kit::drawStateGlyph(hostUi_, c.key, {cx - g / 2, cy - g / 2, g, g},
                                    {isPrev ? kit::StateGlyph::Previous : kit::StateGlyph::Next, 0, restart ? "restart" : "", false, 0},
                                    P.surfaceContainerLow, 1.f, c.color.a > 0 ? &c.color : &ink);
            } else kit::glyph(hostUi_, c.icon, cx, cy, glyphPx, c.color.a > 0 ? c.color : ink);
            break;
        case Cell::Shortcut:
        case Cell::Notify:
            kit::glyph(hostUi_, c.icon, cx, cy, glyphPx, ink);
            break;
        case Cell::Menu: break;
        case Cell::Clock: {
            const kit::Font f{13, 500};
            kit::text(hostUi_, c.icon, cx, kit::midBaseline(hostUi_, f, b.y, b.h), f, ink, kit::Align::Center);
            break;
        }
        }
        while (saves-- > 0) rc->restore();
    }
    hostUi_.end();
    hostPicture_ = rec.finishRecordingAsPicture();
    if (waiting || hostUi_.moving()) {  // an icon still loading: the next frame asks again
        hostDirty_ = true;
        damage();
    }
}

}  // namespace stillwater::ext
