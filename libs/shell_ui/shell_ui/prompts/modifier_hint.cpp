#include "shell_ui/prompts/modifier_hint.hpp"

#include "shell_ui/base/hero.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kH = 36;       // the pill's height
constexpr float kPad = 18;     // the words' distance from the ends
constexpr float kMinW = 72;
constexpr float kGap = 28;     // above the screen's bottom edge
constexpr uint32_t kCapsMs = 1200;
const Font kWords = type::labelLarge.bold(700);
}  // namespace

ModifierHint::ModifierHint(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

ModifierHint::~ModifierHint() {
    if (hideTimer_) host_.timerCancel(hideTimer_);
    if (node_) {
        gpu_.forget(node_);
        host_.nodeDestroy(node_);
    }
}

std::string ModifierHint::words(uint32_t mods) {
    std::string s;
    auto add = [&](uint32_t bit, const char *name) {
        if (!(mods & bit)) return;
        if (!s.empty()) s += " + ";
        s += name;
    };
    add(MS_MOD_CTRL, "Ctrl");
    add(MS_MOD_ALT, "Alt");
    add(MS_MOD_ALTGR, "AltGr");
    add(MS_MOD_LOGO, "Super");
    add(MS_MOD_SHIFT, "Shift");
    return s;
}

float ModifierHint::restY() const { return float(cfg_.screenHeight) - cfg_.bottomInset - kH - kGap; }
float ModifierHint::hiddenY() const { return float(cfg_.screenHeight) + 48.f; }

ms_rect ModifierHint::box() const {
    const float x = std::round((float(cfg_.screenWidth) - w_) / 2);
    return {int32_t(x), int32_t(std::floor(restY())), int32_t(std::ceil(w_)), int32_t(kH)};
}

void ModifierHint::update(const ModifierHintConfig &cfg) {
    const bool geom = cfg.screenWidth != cfg_.screenWidth || cfg.screenHeight != cfg_.screenHeight || cfg.scale != cfg_.scale ||
                      cfg.z != cfg_.z || cfg.bottomInset != cfg_.bottomInset;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (cfg_.screenWidth <= 0 || cfg_.screenHeight <= 0 || !node_) return;
    if (geom) place(false);
    if (geom || themed) host_.canvasDamage(node_);
}

void ModifierHint::setGlass(uint32_t material) {
    if (material == material_) return;
    material_ = material;
    if (node_ && shown_) host_.nodeSet(node_, Node().material(material));
}

void ModifierHint::place(bool animate) {
    if (!node_) return;
    const ms_rect b = box();
    Node n;
    n.screen()
        .rect(b.x, int32_t(std::lround(shown_ ? restY() : hiddenY())), b.w, int32_t(kH))
        .z(cfg_.z)
        .radius(kH / 2)
        .material(shown_ ? static_cast<decltype(MS_MATERIAL_NONE)>(material_) : MS_MATERIAL_NONE)
        .rim(true)
        .shadow(true)
        .catchPointer(false);
    if (!animate) n.instant();
    host_.nodeSet(node_, n);
}

void ModifierHint::show(const std::string &text, uint32_t hideAfterMs) {
    if (cfg_.screenWidth <= 0 || text.empty()) return;
    if (!node_) node_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!node_) return;
    if (hideTimer_) host_.timerCancel(hideTimer_);
    hideTimer_ = hideAfterMs ? host_.timerStart(hideAfterMs, false) : 0;
    text_ = text;
    gpu_.setUiFamily(cfg_.theme.font);
    SkFont font(gpu_.ui(kWords.weight), kWords.size);
    const float w = std::max(kMinW, std::ceil(gpu_.shapeText(text_, font).advance + 2 * kPad));
    const bool resized = w != w_;
    w_ = w;
    if (resized) {
        texW_ = int32_t(std::lround(w_ * float(cfg_.scale)));
        texH_ = int32_t(std::lround(kH * float(cfg_.scale)));
        host_.canvasSize(node_, texW_, texH_, false);
    }
    if (!shown_) {
        // Up from below the edge, at its new width.
        place(false);
        shown_ = true;
        place(true);
    } else if (resized) {
        place(true);
    }
    host_.canvasDamage(node_);
}

void ModifierHint::hide() {
    if (hideTimer_) host_.timerCancel(hideTimer_);
    hideTimer_ = 0;
    if (!shown_) return;
    shown_ = false;
    place(true);
}

void ModifierHint::latched(uint32_t mods) {
    mods_ = mods;
    if (mods) show(words(mods), 0);
    else hide();
}

void ModifierHint::capsLock(bool on) {
    if (mods_) return;
    show(on ? "Caps Lock on" : "Caps Lock off", kCapsMs);
}

bool ModifierHint::timer(ms_handle t) {
    if (!t || t != hideTimer_) return false;
    hideTimer_ = 0;
    if (!mods_) hide();
    return true;
}

void ModifierHint::paint(ms_handle node, const ms_canvas_target &t) {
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
    kit::text(ui_, text_, w_ / 2, midBaseline(ui_, kWords, 0, kH), kWords, P.colorOnSurface, Align::Center);
    ui_.end();
    cv->restore();
    painting.done();
}

std::string ModifierHint::describe() const {
    std::ostringstream o;
    const ms_rect b = box();
    o << (shown_ ? "up" : "down") << " \"" << text_ << "\" mods " << mods_ << " at " << b.x << "," << b.y << " " << b.w << "x" << b.h;
    return o.str();
}

}  // namespace stillwater::ui
