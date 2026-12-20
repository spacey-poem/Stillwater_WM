// A plugin's bar style (ext_bar.hpp).
#include "ext/ext_bar.hpp"

#include "ui/bar_theme.hpp"
#include "ui/hero.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkImage.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <deque>
#include <set>
#include <sstream>

namespace stillwater::ext {

namespace {
constexpr float kGap = 8.f;  // an island card's gap off the bar
constexpr int kSealedMin = 43, kSealedMax = 64;  // a sealed bar's thickness (the built-in bottom bar: 42 at most)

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
        s.thickness = std::clamp(s.thickness, kSealedMin, kSealedMax);
        s.sealed = true;
        s.minThickness = kSealedMin, s.maxThickness = kSealedMax;
    }
    s.package = inst_.id();
    s.packageName = inst_.pkg.manifest.name.empty() ? inst_.id() : inst_.pkg.manifest.name;
    return s;
}

ui::BarView *BarStyle::create(const bar::BarStyleContext &ctx) {
    if (!inst_.alive() || !inst_.error.empty()) return nullptr;
    return new WasmBarView(ctx, inst_, decl_, spec());
}

// ---- the bar -----------------------------------------------------------------------------------

WasmBarView::WasmBarView(const bar::BarStyleContext &ctx, Instance &inst, const plugins::BarStyleDecl &d, const bar::BarStyleSpec &spec)
    : host_(ctx.host), gpu_(ctx.gpu), inst_(&inst), decl_(d), spec_(spec) {
    if (ctx.thickness > 0) spec_.thickness = std::clamp(ctx.thickness, spec.minThickness, spec.maxThickness);  // the person's height
    sealed_ = d.sealed || !inst.pkg.system;
    if (sealed_) {
        icons_ = std::make_unique<ui::AppIcons>(ctx.host, ctx.iconPath);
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
    if (canvas_) {
        gpu_.forget(canvas_);
        host_.nodeDestroy(canvas_);
    }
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
    const int32_t T = std::max(1, spec_.thickness);
    switch (edge()) {
    case Edge::Top: return {0, 0, W, T};
    case Edge::Bottom: return {0, H - T, W, T};
    case Edge::Left: return {0, 0, T, H};
    case Edge::Right: return {W - T, 0, T, H};
    }
    return {0, 0, W, T};
}

void WasmBarView::damage() {
    if (canvas_) host_.canvasDamage(canvas_);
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
    const ms_rect r = rect();
    surface_->w = float(r.w), surface_->h = float(r.h);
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
        z.width = float(r.w), z.height = float(r.h), z.scale = float(model_.scale > 0 ? model_.scale : 1.0);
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
            for (const Cell &c : cells_) {
                put(flat, uint64_t(c.handle)), put(flat, uint64_t(c.kind)), put(flat, uint64_t(c.group)),
                    put(flat, uint64_t(c.pinned | (c.running << 1) | (c.focused << 2) | (c.minimized << 3)));
                if (!inst_->offline) continue;
                // An offline bar is told more: an app's id and title, a widget's snapshot.
                put(flat, c.icon), put(flat, c.widget);
                if (c.kind == Cell::App && c.window) {
                    const World &world = inst_->world();
                    if (auto w = world.windows.find(c.window); w != world.windows.end()) put(flat, w->second.title);
                }
                for (const auto &[k, v] : c.data) put(flat, k), put(flat, v);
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
        Node n = Node().screen().rect(r.x, r.y, r.w, r.h).z(model.z).shadow(model.catchInput).instant();
        if (model.order >= 0) n.order(model.order);
        material_ = MS_MATERIAL_NONE;
        n.material(material_).rim(false);
        host_.nodeSet(canvas_, n);
        placed_ = true;
        placedRect_ = r;
        if (surface_) surface_->w = float(r.w), surface_->h = float(r.h);
        dirty_ = true;
    }
    if (moved || themeChanged) host_.canvasSize(canvas_, int32_t(std::lround(r.w * model.scale)), int32_t(std::lround(r.h * model.scale)), false);
    // The whole bar takes the pointer while the host runs its targets.
    if (model.catchInput) {
        const ms_rect all{0, 0, r.w, r.h};
        host_.nodeSet(canvas_, Node().catchRects(&all, 1));
    } else {
        host_.nodeSet(canvas_, Node().catchPointer(false));
    }
    applyMaterial();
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
        damage();
        return;
    }
    send(false);
}

void WasmBarView::applyMaterial() {
    if (!canvas_ || !placed_) return;
    uint32_t m = MS_MATERIAL_NONE;
    if (ui::hero::translucentBar(theme_)) {
        if (model_.held || model_.fullscreenActive || model_.maximizedActive) m = MS_MATERIAL_LIVE;
        else m = ui::hero::backdropMaterial(model_.windows, rect());
    }
    if (m == material_) return;
    material_ = m;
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
    const ms_rect r = rect();
    const float lx = float(x - r.x), ly = float(y - r.y);
    const bool in = placed_ && lx >= 0 && ly >= 0 && lx < r.w && ly < r.h;
    if (sealed_) {
        // The host's own targets; the plugin isn't told where the pointer is.
        if (pointerToPlugin_) {
            if (in) pointerEvent(inside_ ? SWR_POINTER_MOTION : SWR_POINTER_ENTER, lx, ly);
            else if (inside_) pointerEvent(SWR_POINTER_LEAVE, 0, 0);
        }
        inside_ = in;
        const Cell *c = in ? cellAt(lx, ly) : nullptr;
        const std::string h = c ? c->key : std::string();
        if (h != hovered_) {
            hovered_ = h;
            hostDirty_ = true;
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
    if (sealed_) return;  // the host runs its targets' clicks (hovered())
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
        const ms_rect r = rect();
        const float lx = float(px_ - r.x), ly = float(py_ - r.y);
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

void WasmBarView::paint(const ms_canvas_target &t) {
    if (!canvas_) return;
    const ms_rect r = rect();
    const float w = float(r.w), h = float(r.h);
    // A new picture only when something the plugin draws changed.
    if ((dirty_ || !picture_) && surface_ && inst_->alive()) {
        dirty_ = false;
        SkPictureRecorder rec;
        SkCanvas *rc = rec.beginRecording(w, h);
        ui_.begin(rc, gpu_, theme_, host_.timeMs(), model_.windowRadius, w, h);
        const bool ok = ext::paintSurface(*surface_, ui_, {0, 0, w, h});
        ui_.end();
        picture_ = rec.finishRecordingAsPicture();
        if (!ok) picture_.reset();
        if (ui_.moving()) dirty_ = true;
        if (sealed_ && paintsFrames()) recordFrames();  // with the bar, so their timing says nothing
    }
    ui::Gpu::Painting painting(gpu_, canvas_, t);
    SkCanvas *c = painting.canvas();
    if (!c) return;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / std::max(1.f, w);
    c->scale(s, s);
    if (picture_) c->drawPicture(picture_);
    if (sealed_) {
        if (hostDirty_ || !hostPicture_) recordSealed(w, h);
        if (hostPicture_) c->drawPicture(hostPicture_);
    }
    c->restore();
    painting.done();
    if (dirty_) damage();  // a kit control still moving
}

std::string WasmBarView::stash() const {
    std::string bytes;
    if (surface_ && surface_->obj && inst_->alive()) {
        swr_buf b{};
        Surface *s = surface_;
        if (guarded(*inst_, "bar.stash", [&] { return swr_bar_stash(inst_->p, s->obj, &b); }) == SWR_OK) bytes = take(b);
        else swr_buf_free(&b);
    }
    return "wasm " + std::to_string(canvas_) + " " + hex(bytes);
}

void WasmBarView::adopt(std::string_view stash) {
    std::istringstream in{std::string(stash)};
    std::string tag, bytes;
    ms_handle c = 0;
    in >> tag >> c >> bytes;
    if (tag != "wasm") return;  // another style's: not ours to read
    if (c && !canvas_) canvas_ = c;
    stashBytes_ = unhex(bytes);
    placed_ = false;
    material_ = 0;
    dirty_ = true;
}

bool WasmBarView::targetRect(const std::string &key, ms_rect &out) const {
    if (sealed_) {
        const Cell *c = cellFor(key);
        if (!c) return false;
        const ms_rect r = rect();
        const kit::Box b = boxOf(*c);
        out = {r.x + int32_t(std::lround(b.x)), r.y + int32_t(std::lround(b.y)), int32_t(std::lround(b.w)), int32_t(std::lround(b.h))};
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
    const float W = float(r.w), T = float(r.h);
    const auto &hint = decl_.hints;
    const float pad = hint.padding >= 0 ? hint.padding : 8.f;
    const float gap = hint.spacing >= 0 ? hint.spacing : 4.f;
    const float icon = hint.iconSize > 0 ? std::min(hint.iconSize, T - 12) : std::round(T * 0.55f);
    cellH_ = std::min(T - 8, icon + 14);
    cellY_ = std::round((T - cellH_) / 2);
    const float small = std::round(cellH_ * 0.82f);  // a status icon's or shortcut's cell
    std::vector<Cell> out;

    Cell start;
    start.kind = Cell::Start, start.key = "start", start.x = pad, start.w = cellH_, start.open = model_.startOpen;
    out.push_back(start);

    // The right group, laid out from the right edge: notifications, the clock, shortcuts, status.
    std::vector<Cell> right;
    Cell bell;
    bell.kind = Cell::Notify, bell.key = "sc:notifications", bell.icon = packIcon("notifications"), bell.w = small;
    right.push_back(bell);
    clock_ = clockText();
    Cell clock;
    clock.kind = Cell::Clock, clock.key = "clock", clock.icon = clock_;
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
            // A plugin's widget: which one is the offline bar's to know (the rest are told "widget").
            // The host's status cell for the bar's thickness (a side bar's T is its length).
            const float thick = std::min(W, T);
            const float side = std::round(std::min(thick - 8, (hint.iconSize > 0 ? std::min(hint.iconSize, thick - 12) : std::round(thick * 0.55f)) + 14) * 0.82f);
            c.fixW = c.fixH = side;
            if (inst_->offline) c.widget = it->key.substr(4), c.data = it->published;
            else c.status = "widget";
        }
        c.icon = it->isTray ? (it->trayThemePath.empty() ? it->trayIcon : it->trayThemePath) : !it->glyphs.empty() ? it->glyphs.front() : it->icon;
        if (c.icon.empty()) continue;  // nothing to show (a hidden status)
        if (!it->isTray) c.icon = packIcon(c.icon);  // the style's icon pack (system status only)
        c.running = it->isTray;  // (a tray icon: a themed picture, not a glyph)
        c.color = it->color;
        c.open = model_.statusOpen == it->key;
        right.push_back(c);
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
        c.shown = room;
        out.push_back(std::move(c));
        x += cellH_ + gap;
    };
    const std::vector<std::string> &pins = !model_.dockPins.empty() ? model_.dockPins : model_.pins;
    for (const std::string &pin : pins) {
        bool any = false;
        for (const ui::BarCell *w : windows)
            if (w->appId == pin && placed.insert(w->window).second) {
                Cell c;
                c.window = w->window, c.icon = w->appId, c.focused = w->focused, c.running = true, c.pinned = true;
                c.minimized = minimized.count(w->window) > 0;
                c.key = (c.minimized ? "min:" : "win:") + std::to_string(w->window);
                add(std::move(c));
                any = true;
            }
        if (!any) {
            Cell c;
            c.icon = pin, c.key = "pin:" + pin, c.pinned = true;
            add(std::move(c));
        }
    }
    for (const ui::BarCell *w : windows) {
        if (!placed.insert(w->window).second) continue;
        Cell c;
        c.window = w->window, c.icon = w->appId, c.focused = w->focused, c.running = true;
        c.minimized = minimized.count(w->window) > 0;
        c.key = (c.minimized ? "min:" : "win:") + std::to_string(w->window);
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

// Each window's minimize target: its icon here, where it is now.
void WasmBarView::sendTiles() {
    if (!tiles_) return;
    const ms_rect r = rect();
    const auto &hint = decl_.hints;
    const float icon = hint.iconSize > 0 ? std::min(hint.iconSize, float(r.h) - 12) : std::round(float(r.h) * 0.55f);
    std::map<uint64_t, ms_rect> now;
    for (const Cell &c : cells_) {
        if (!c.window || !c.shown) continue;
        const kit::Box b = boxOf(c);
        now[c.window] = {r.x + int32_t(std::lround(b.x)), r.y + int32_t(std::lround(b.y)), int32_t(std::lround(b.w)), int32_t(std::lround(b.h))};
    }
    for (const auto &[win, box] : now) {
        auto it = tilesSent_.find(win);
        if (it != tilesSent_.end() && it->second.x == box.x && it->second.y == box.y && it->second.w == box.w && it->second.h == box.h) continue;
        ui::DockTile t;
        t.window = win, t.rect = box, t.tray = false, t.radius = int(cellRadius()), t.iconPx = int(icon);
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

// The frames the style lists, each a paint of the bar's surface with bar-layout.painting saying which.
void WasmBarView::recordFrames() {
    // surface.extent stays the bar's: a frame's size is its canvas's (canvas.extent) only.
    const float barW = surface_->w, barH = surface_->h;
    auto record = [&](uint32_t kind, float w, float h) {
        painting_ = kind;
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
    if (!layout()) return -1;  // only a bar that asked for it ("layout": true)
    switch (op) {
    case SWR_BAR_LAYOUT_SLOTS: {
        // In the host's own order (left to right on its layout): start, apps, status, shortcuts,
        // the clock, notifications. Nothing that names an app, a window or a shortcut, unless the bar is
        // offline (it cannot send anything out).
        std::vector<const Cell *> order;
        for (const Cell &c : cells_) order.push_back(&c);
        // By kind, then where the host's own layout had them (its order within a kind).
        auto rank = [](const Cell *c) {
            switch (c->kind) {
            case Cell::Start: return 0;
            case Cell::App: return 1;
            case Cell::Status: return 2;
            case Cell::Shortcut: return 3;
            case Cell::Clock: return 4;
            case Cell::Notify: return 5;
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
            // The offline tier only (Instance::offline): what the cell shows, its app id and title.
            std::string appId, title;
            if (inst_->offline && app) {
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
        const ms_rect r = rect();
        const float W = float(r.w), H = float(r.h);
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

// The host's part, in the person's theme: never recorded where the plugin could read it.
void WasmBarView::recordSealed(float w, float h) {
    hostDirty_ = false;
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
            if (c.running) kit::icon(hostUi_, c.icon, cx, cy, glyphPx);
            else kit::glyph(hostUi_, c.icon, cx, cy, glyphPx, c.color.a > 0 ? c.color : ink);
            break;
        case Cell::Shortcut:
        case Cell::Notify:
            kit::glyph(hostUi_, c.icon, cx, cy, glyphPx, ink);
            break;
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
