// A plugin's bar style (ext_bar.hpp).
#include "ext/ext_bar.hpp"

#include "ui/bar_theme.hpp"
#include "ui/hero.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPictureRecorder.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <deque>
#include <sstream>

namespace stillwater::ext {

namespace {
constexpr float kGap = 8.f;  // an island card's gap off the bar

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
    return s;
}

ui::BarView *BarStyle::create(const bar::BarStyleContext &ctx) {
    if (!inst_.alive() || !inst_.error.empty()) return nullptr;
    return new WasmBarView(ctx, inst_, decl_, spec());
}

// ---- the bar -----------------------------------------------------------------------------------

WasmBarView::WasmBarView(const bar::BarStyleContext &ctx, Instance &inst, const plugins::BarStyleDecl &d, const bar::BarStyleSpec &spec)
    : host_(ctx.host), gpu_(ctx.gpu), inst_(&inst), decl_(d), spec_(spec) {
    auto s = std::make_unique<Surface>();
    s->kind = Surface::Bar;
    s->owner = &inst;
    s->widget = d.id;
    s->serial = nextSurfaceSerial();
    s->wake = [this] { invalidate(); };
    surface_ = s.get();
    inst.surfaces.push_back(std::move(s));
}

WasmBarView::~WasmBarView() {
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
    send(moved);
    if (themeChanged || moved) invalidate();
}

void WasmBarView::tick() {
    if (clockText() != clock_) send(false);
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
    if (!inside_ || !surface_) return;
    // The kit's hits (the whole surface, and any control): the press and release go to the
    // plugin's pointer through surfaceEvent, a control's use to its control().
    const kit::Event e = pressed ? ui_.press(kit::Ui::kLeftButton) : ui_.release(kit::Ui::kLeftButton);
    if (!e.id.empty()) surfaceEvent(*surface_, e);
    if (ui_.takeDirty()) invalidate();
}

bool WasmBarView::axis(double dy, int32_t v120y, uint32_t source) {
    if (!inside_) return false;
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
    }
    ui::Gpu::Painting painting(gpu_, canvas_, t);
    SkCanvas *c = painting.canvas();
    if (!c) return;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / std::max(1.f, w);
    c->scale(s, s);
    if (picture_) c->drawPicture(picture_);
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

}  // namespace stillwater::ext
