#include "shell_ui/bar/shortcuts_popout.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "shell_ui/bar/status_glyphs.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kPad = space3, kGap = space2, kTileW = 96, kTileH = 76, kHeadH = 40, kPinHit = 28;
constexpr int kColumns = 3;
constexpr float kW = 2 * kPad + kColumns * kTileW + (kColumns - 1) * kGap;
constexpr uint32_t kCloseMs = 400, kHoldMs = 500, kEscape = 0xff1b;
}  // namespace

ShortcutsPopout::ShortcutsPopout(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host),
      keys_(host, ui_, {"tiles", "pins"}, "tiles",
            {.button = [this](uint32_t b, bool down) { onEvent(down ? ui_.press(b) : ui_.release(b)); }, .reveal = {},
             .damage = [this] { if (canvas_) host_.canvasDamage(canvas_); }}) {}

ShortcutsPopout::~ShortcutsPopout() {
    stopHold();
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

void ShortcutsPopout::stopHold() {
    if (holdTimer_) host_.timerCancel(holdTimer_);
    holdTimer_ = 0;
}

void ShortcutsPopout::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    heroSheet_.reset();
}

float ShortcutsPopout::height() const {
    const float rows = std::max(1.f, std::ceil(float(cfg_.tiles.size()) / kColumns));
    return kHeadH + rows * (kTileH + kGap) - kGap + kPad;
}

// Over the more button (under it, or beside it), centred on it as far as the screen lets it.
void ShortcutsPopout::place() {
    h_ = height();
    const float W = float(cfg_.screenWidth), H = float(cfg_.screenHeight), gap = frame::kCardGap;
    const bool has = frame::hasOrigin(launch_);
    const float cx = has ? float(launch_.origin.x) + float(launch_.origin.w) / 2 : W - gap - kW / 2;
    const ms_rect r = frame::cardPlace(cfg_, kW, h_, launch_, cx - kW / 2, has ? float(launch_.origin.y + launch_.origin.h) + 6 : cfg_.top + gap,
                                       has ? float(launch_.origin.y + launch_.origin.h) - h_ : H - gap - h_);
    x_ = float(r.x), y_ = float(r.y);
    host_.nodeSet(canvas_, frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
}

void ShortcutsPopout::open(const hero::Launch &l, bool byKey) {
    if (open_) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    open_ = true;
    launch_ = l;
    ui_.reset();
    keys_.opened(byKey);
    place();
    heroSheet_.open(canvas_, frame::cardSpec(cfg_, box()), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void ShortcutsPopout::close() {
    if (!open_) return;
    open_ = false;
    keys_.closed();
    stopHold();
    ui_.pointerLeave();
    if (!canvas_) return;
    host_.nodeSet(canvas_, Node().catchPointer(false).instant());
    if (heroSheet_.live()) heroSheet_.close();
    else host_.nodeSet(canvas_, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
    closing_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(kCloseMs, false);
}

void ShortcutsPopout::update(const ShortcutsConfig &cfg) {
    if (cfg == cfg_) return;
    const bool moved = cfg.movedFrom(cfg_) || cfg.tiles.size() != cfg_.tiles.size();
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (moved) {
        place();
        if (heroSheet_.live()) heroSheet_.replace(canvas_, frame::cardSpec(cfg_, box()));
    }
    host_.canvasDamage(canvas_);
}

ms_rect ShortcutsPopout::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(kW), int32_t(h_)};
}

void ShortcutsPopout::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

bool ShortcutsPopout::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + kW && y >= y_ && y < y_ + h_; }

void ShortcutsPopout::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - x_, y - y_);
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
}

void ShortcutsPopout::onEvent(const Event &e) {
    std::string id;
    if (e.under("pin:", &id)) {
        if (e.kind == Event::Click && e.button != Ui::kRightButton && handler_) handler_("pin", id);
        return;
    }
    if (!e.under("q:", &id)) return;
    const bool second = e.kind == Event::Hold || (e.kind == Event::Click && e.button == Ui::kRightButton);
    if (!second && e.kind != Event::Click) return;
    const auto t = std::find_if(cfg_.tiles.begin(), cfg_.tiles.end(), [&](const ShortcutsConfig::Tile &x) { return x.id == id; });
    if (t == cfg_.tiles.end() || (e.kind == Event::Hold && !t->hold)) return;
    close();
    if (handler_) handler_(second && t->hold ? "hold" : "run", id);
}

bool ShortcutsPopout::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    stopHold();
    if (pressed) keys_.pointer();
    const bool mine = contains(px_, py_);
    if (pressed) {
        if (!mine) {
            close();
            return false;
        }
        onEvent(ui_.press(button));
        if (ui_.holdPending()) holdTimer_ = host_.timerStart(kHoldMs, false);
    } else {
        onEvent(ui_.release(button));
    }
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
    return mine;
}

bool ShortcutsPopout::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    if (sym != kEscape) return keys_.key(sym, mods);
    close();
    return true;
}

bool ShortcutsPopout::timer(ms_handle t) {
    if (keys_.timer(t)) return true;
    if (t && t == holdTimer_) {
        holdTimer_ = 0;
        if (open_) onEvent(ui_.hold());
        if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
        return true;
    }
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    if (!open_) destroyNode();
    return true;
}

bool ShortcutsPopout::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) heroSheet_.landed();
    return true;
}

void ShortcutsPopout::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / kW;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    keys_.before();
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, h_);
    const Palette &P = ui_.pal();
    rect(ui_, {0, 0, kW, h_}, cfg_.radius, fade(P.surfaceContainerHigh, hero::cardAlpha(cfg_.theme)), 1, P.outlineVariant);
    label(ui_, "Shortcuts", {kPad + space1, 0, kW - 2 * kPad, kHeadH}, type::titleSmall, P.colorOnSurface);
    const auto place = [](size_t i) { return Box{kPad + float(i % kColumns) * (kTileW + kGap), kHeadH + float(i / kColumns) * (kTileH + kGap), kTileW, kTileH}; };
    std::optional<Ui::Group> group(std::in_place, ui_, "tiles", Role::List, "Shortcuts");
    for (size_t i = 0; i < cfg_.tiles.size(); ++i) {
        const ShortcutsConfig::Tile &q = cfg_.tiles[i];
        const Box b = place(i);
        fill(ui_, b, radiusLg, P.surfaceContainerLow);
        if (const StateGlyph g = shortcutGlyph(q.id)) drawStateGlyph(ui_, "q:" + q.id, {b.cx() - 14, b.y + 16, 28, 28}, g, P.surfaceContainerLow);
        else glyph(ui_, q.icon, b.cx(), b.y + 30, 26, P.colorOnSurface);
        label(ui_, q.label, {b.x + 4, b.bottom() - 26, b.w - 8, 18}, type::labelMedium, P.colorOnSurface, Align::Center);
        Layer l;
        l.flags = q.hold ? kClick | kRightClick | kHold : kClick | kRightClick;
        stateLayer(ui_, "q:" + q.id, b, radiusLg, P.colorOnSurface, l);
        if (ui_.access()) ui_.describe("q:" + q.id, b, {.role = Role::Button, .name = q.label, .description = q.hold ? "the Menu key: more" : ""});
    }
    group.emplace(ui_, "pins", Role::List, "On the bar");
    for (size_t i = 0; i < cfg_.tiles.size(); ++i) {
        const ShortcutsConfig::Tile &q = cfg_.tiles[i];
        const Box b = place(i);
        // The pin: outlined off the bar, filled in the accent on it.
        const float on = ui_.ease("pinned:" + q.id, q.pinned ? 1.f : 0.f, "fade");
        IconButtonSpec p;
        p.icon = "keep", p.size = kPinHit, p.iconSize = 16, p.fill = on;
        p.iconColor = mix(fade(P.colorOnSurfaceVariant, 0.75f), P.primary, on);
        p.tip = q.pinned ? "Take off the bar" : "Put on the bar";
        iconButton(ui_, "pin:" + q.id, b.right() - kPinHit, b.y, p);
        if (ui_.access())
            ui_.describe("pin:" + q.id, {b.right() - kPinHit, b.y, kPinHit, kPinHit},
                         {.role = Role::Toggle, .name = q.label + " on the bar", .states = kAccCheckable | accIf(q.pinned, kAccChecked)});
    }
    group.reset();
    ui_.end();
    c->restore();
    painting.done();
    keys_.after();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
