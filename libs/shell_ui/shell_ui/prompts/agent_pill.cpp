#include "shell_ui/prompts/agent_pill.hpp"

#include "shell_ui/base/hero.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/state_glyph.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kH = 44, kGap = 8, kMinW = 300, kMaxW = 560;
constexpr float kIcon = 20, kLeft = 16, kText = kLeft + kIcon + 10;
constexpr float kStopW = 68, kStopH = 32, kEnd = 6, kCross = 32;
const Font kWords = type::labelLarge, kStop = type::labelLarge.bold(600);

bool in(const ms_rect &b, double x, double y) { return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h; }
}  // namespace

AgentPill::AgentPill(const Host &host, Gpu &gpu, std::function<void(Pressed)> press) : host_(host), gpu_(gpu), press_(std::move(press)) {}

AgentPill::~AgentPill() {
    if (!node_) return;
    gpu_.forget(node_);
    host_.nodeDestroy(node_);
}

ms_rect AgentPill::box() const {
    return {int32_t(std::lround((float(cfg_.screenWidth) - w_) / 2)), int32_t(std::lround(cfg_.top + kGap)), int32_t(w_), int32_t(kH)};
}

ms_rect AgentPill::stopBox() const {
    const ms_rect b = box();
    return {b.x + b.w - int32_t(kEnd + buttonW() + (cross_ ? kCross + 2 : 0)), b.y + int32_t((kH - kStopH) / 2), int32_t(buttonW()), int32_t(kStopH)};
}

ms_rect AgentPill::crossBox() const {
    const ms_rect b = box();
    return {b.x + b.w - int32_t(kEnd + kCross), b.y + int32_t((kH - kCross) / 2), int32_t(kCross), int32_t(kCross)};
}

float AgentPill::buttonW() const { return button_.size() <= 4 ? kStopW : 84; }

void AgentPill::update(const AgentPillConfig &cfg) {
    if (cfg == cfg_) return;
    const bool resized = cfg.scale != cfg_.scale;
    cfg_ = cfg;
    if (!node_ || cfg_.screenWidth <= 0) return;
    if (resized) host_.canvasSize(node_, int32_t(std::lround(w_ * cfg_.scale)), int32_t(std::lround(kH * cfg_.scale)), false);
    place(false);
    host_.canvasDamage(node_);
}

void AgentPill::setGlass(uint32_t material) {
    if (material == material_) return;
    material_ = material;
    if (node_ && shown_) host_.nodeSet(node_, Node().material(material));
}

void AgentPill::place(bool animate) {
    if (!node_) return;
    const ms_rect b = box();
    Node n;
    n.screen()
        .rect(b.x, shown_ ? b.y : -int32_t(kH) - 48, b.w, b.h)
        .z(cfg_.z)
        .radius(kH / 2)
        .material(shown_ ? static_cast<decltype(MS_MATERIAL_NONE)>(material_) : MS_MATERIAL_NONE)
        .rim(true)
        .shadow(true)
        .hideFromCaptures()
        .catchPointer(shown_);
    if (!animate) n.instant();
    host_.nodeSet(node_, n);
}

void AgentPill::show(const std::string &step, bool paused, const std::string &button, bool cross) {
    if (cfg_.screenWidth <= 0 || (shown_ && step == step_ && paused == paused_ && button == button_ && cross == cross_)) return;
    if (!node_) node_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node_) return;
    if (!shown_ || (paused_ && !paused)) ++plays_;
    step_ = step, paused_ = paused, button_ = button, cross_ = cross;
    gpu_.setUiFamily(cfg_.theme.font);
    const float words = gpu_.shapeText(step_, skFont(gpu_, kWords, false)).advance;
    // It grows with a longer step and stays: a pill that breathes with each word is worse than a wide one.
    const float most = std::min(kMaxW, float(cfg_.screenWidth) - 32);
    const float want = std::clamp(std::ceil((kText + words + 14 + buttonW() + (cross_ ? kCross + 2 : 0) + kEnd) / 40) * 40, std::min(kMinW, most), most);
    const float w = shown_ ? std::max(w_, want) : want;
    if (w != w_) {
        w_ = w;
        host_.canvasSize(node_, int32_t(std::lround(w_ * cfg_.scale)), int32_t(std::lround(kH * cfg_.scale)), false);
        if (shown_) place(false);
    }
    if (!shown_) {
        place(false);
        shown_ = true;
        place(true);
    }
    host_.canvasDamage(node_);
}

void AgentPill::hide() {
    if (!shown_) return;
    shown_ = false, hover_ = down_ = 0;
    place(true);
}

void AgentPill::pointer(double x, double y) {
    const int over = !shown_ ? 0 : in(stopBox(), x, y) ? 1 : cross_ && in(crossBox(), x, y) ? 2 : 0;
    if (over == hover_) return;
    hover_ = over;
    if (node_) host_.canvasDamage(node_);
}

bool AgentPill::button(double x, double y, bool pressed) {
    if (!shown_) return false;
    if (pressed) {
        if (!in(box(), x, y)) return false;
        down_ = in(stopBox(), x, y) ? 1 : cross_ && in(crossBox(), x, y) ? 2 : 0;
        host_.canvasDamage(node_);
        return true;
    }
    if (!down_) return false;
    const int was = std::exchange(down_, 0);
    host_.canvasDamage(node_);
    if (in(was == 1 ? stopBox() : crossBox(), x, y) && press_) press_(was == 1 ? Button : Cross);  // (it may be hidden now)
    return true;
}

void AgentPill::paint(ms_handle node, const ms_canvas_target &t) {
    if (node != node_ || w_ <= 0) return;
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    const float s = float(t.width) / w_;
    cv->save();
    cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    cv->scale(s, s);
    ui_.begin(cv, gpu_, cfg_.theme, host_.timeMs(), kH / 2, w_, float(t.height) / s);
    const Palette &P = ui_.pal();
    Rgba body = P.windowCard;
    body.a *= hero::cardAlpha(cfg_.theme);
    fill(ui_, {0, 0, w_, kH}, kH / 2, body);
    if (!paused_ && cfg_.icon == "smart_toy")
        drawStateGlyph(ui_, "agent-pill", {kLeft, (kH - kIcon) / 2, kIcon, kIcon}, {StateGlyph::Agent, 0, "", false, plays_}, body, 1);
    else
        glyph(ui_, paused_ ? "pause" : cfg_.icon.c_str(), kLeft + kIcon / 2, kH / 2, kIcon, paused_ ? P.colorOnSurfaceVariant : P.primary, 1);
    const Box stop{w_ - kEnd - buttonW() - (cross_ ? kCross + 2 : 0), (kH - kStopH) / 2, buttonW(), kStopH};
    label(ui_, step_, {kText, 0, stop.x - 14 - kText, kH}, kWords, paused_ ? P.colorOnSurfaceVariant : P.colorOnSurface);
    Rgba ground = P.primary;
    if (hover_ == 1 || down_ == 1) ground.a *= down_ ? 0.76f : 0.88f;
    fill(ui_, stop, kStopH / 2, ground);
    label(ui_, button_, stop, kStop, P.colorOnPrimary, Align::Center);
    if (cross_) {
        const Box b{w_ - kEnd - kCross, (kH - kCross) / 2, kCross, kCross};
        if (hover_ == 2) fill(ui_, b, kCross / 2, fade(P.colorOnSurface, .08f));
        glyph(ui_, "close", b.cx(), b.cy(), 20, P.colorOnSurfaceVariant);
    }
    ui_.end();
    cv->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(node_);
}

std::string AgentPill::describe() const {
    std::ostringstream o;
    const ms_rect b = box(), s = stopBox();
    o << (shown_ ? paused_ ? "paused" : "up" : "down") << " \"" << step_ << "\" at " << b.x << ',' << b.y << ' ' << b.w << 'x' << b.h << " stop " << s.x + s.w / 2 << ',' << s.y + s.h / 2 << " " << button_;
    return o.str();
}

}  // namespace stillwater::ui
