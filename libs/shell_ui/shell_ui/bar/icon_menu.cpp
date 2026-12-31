#include "shell_ui/bar/icon_menu.hpp"

#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kW = 388, kHeadH = 60, kQuestionH = 300;  // Force stop's question needs its room in a short menu too
constexpr uint32_t kCloseMs = 400, kEscape = 0xff1b;
}  // namespace

IconMenu::IconMenu(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath) : host_(host), gpu_(gpu), heroSheet_(host), icons_(host, gpu, std::move(iconPath)) {}

IconMenu::~IconMenu() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

void IconMenu::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    heroSheet_.reset();
}

float IconMenu::height() {
    // Text is measured, so inside a frame of its own (nothing is drawn).
    measure_.begin(nullptr, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, 1);
    float pane = menu_.wantedHeight(measure_, menu_.info(cfg_.menu), kW);
    if (menu_.confirming()) pane = std::max(pane, kQuestionH);
    const float room = float(cfg_.screenHeight) - 2 * frame::kCardGap - (cfg_.fused() && cfg_.bar.edge != hero::kEdgeBottom ? 0.f : 56.f);
    return std::min(std::ceil(kHeadH + pane), std::max(160.f, room));
}

// Over its icon (under it, or beside it), centred on it as far as the screen lets it.
void IconMenu::place() {
    h_ = height();
    const float W = float(cfg_.screenWidth), H = float(cfg_.screenHeight), gap = frame::kCardGap;
    const bool has = frame::hasOrigin(launch_);
    const float cx = has ? float(launch_.origin.x) + float(launch_.origin.w) / 2 : W / 2;
    const ms_rect r = frame::cardPlace(cfg_, kW, h_, launch_, cx - kW / 2, has ? float(launch_.origin.y + launch_.origin.h) + 6 : cfg_.top + gap,
                                       has ? float(launch_.origin.y + launch_.origin.h) - h_ : H - gap - h_);
    x_ = float(r.x), y_ = float(r.y);
    host_.nodeSet(canvas_, frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
}

void IconMenu::replace() {
    place();
    if (heroSheet_.live()) heroSheet_.replace(canvas_, frame::cardSpec(cfg_, box()));
}

void IconMenu::open(const std::string &key, const std::string &kind, const std::string &id, const hero::Launch &l) {
    if (canvas_) destroyNode();  // another icon's, or one still closing
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    open_ = false;
    menu_.setTarget("", "");  // (the same one again starts anew: no question left open, scrolled to its top)
    menu_.setTarget(kind, id);
    if (menu_.info(cfg_.menu).gone) return;
    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    open_ = true;
    key_ = key;
    launch_ = l;
    ui_.reset();
    place();
    heroSheet_.open(canvas_, frame::cardSpec(cfg_, box()), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void IconMenu::close() {
    if (!open_) return;
    open_ = false;
    key_.clear();
    ui_.pointerLeave();
    if (!canvas_) return;
    host_.nodeSet(canvas_, Node().catchPointer(false).instant());
    if (heroSheet_.live()) heroSheet_.close();
    else host_.nodeSet(canvas_, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
    closing_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(kCloseMs, false);
}

void IconMenu::update(const IconMenuConfig &cfg) {
    if (cfg == cfg_) return;
    const bool moved = cfg.movedFrom(cfg_);
    // On its way out it keeps showing what it was about.
    if (closing_) {
        cfg_.frame() = cfg.frame();
        return;
    }
    cfg_ = cfg;
    if (!open_ || !canvas_) return;
    if (menu_.info(cfg_.menu).gone) return close();
    if (moved || height() != h_) replace();
    host_.canvasDamage(canvas_);
}

ms_rect IconMenu::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(kW), int32_t(h_)};
}

void IconMenu::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

bool IconMenu::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + kW && y >= y_ && y < y_ + h_; }

void IconMenu::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - x_, y - y_);
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
}

bool IconMenu::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const bool mine = contains(px_, py_);
    if (pressed) {
        if (!mine) {
            close();
            return false;
        }
        ui_.press(button);
    } else {
        const Event e = ui_.release(button);
        if (e.kind == Event::Click) {
            const bool asked = menu_.confirming();
            std::vector<ShellAction> todo;
            if (menu_.click(e, menu_.info(cfg_.menu), cfg_.menu, [&](const ShellAction &a) { todo.push_back(a); }) == DockMenu::Click::Done) {
                close();
                // Handed on last: it may bring a new model in here.
                for (const ShellAction &a : todo)
                    if (handler_) handler_(a);
                return mine;
            }
            if (asked != menu_.confirming() || height() != h_) replace();
            host_.canvasDamage(canvas_);
        }
    }
    if (ui_.takeDirty() && canvas_) host_.canvasDamage(canvas_);
    return mine;
}

bool IconMenu::axis(double dy, int32_t v120y, uint32_t source) {
    if (!contains(px_, py_)) return false;
    menu_.scroll(float(scrollDelta(dy, v120y, source)));
    host_.canvasDamage(canvas_);
    return true;
}

bool IconMenu::key(uint32_t sym) {
    if (!open_ || sym != kEscape) return false;
    if (menu_.escape()) replace();
    else close();
    return true;
}

bool IconMenu::timer(ms_handle t) {
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    if (!open_) destroyNode();
    return true;
}

bool IconMenu::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) heroSheet_.landed();
    return true;
}

void IconMenu::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / kW;
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    icons_.frame(2);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, h_);
    const Palette &P = ui_.pal();
    rect(ui_, {0, 0, kW, h_}, cfg_.radius, fade(P.surfaceContainerHigh, hero::cardAlpha(cfg_.theme)), 1, P.outlineVariant);
    const DockMenu::Info d = menu_.info(cfg_.menu);
    if (!d.gone) {
        menu_.drawHeader(ui_, d, {0, 4, kW, kHeadH - 4}, d.home ? nullptr : icons_.image(d.iconKey, 128), cfg_.menu.glass, cfg_.desktopGlyph);
        menu_.drawPane(ui_, d, cfg_.menu, {0, kHeadH, kW, h_ - kHeadH});
    }
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
