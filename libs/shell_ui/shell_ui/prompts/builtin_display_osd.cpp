#include "shell_ui/prompts/builtin_display_osd.hpp"

#include "ui/draw_util.hpp"
#include "shell_ui/base/hero.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/motion.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBlurTypes.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kH = 40;       // the pill's height
constexpr float kGap = 6;      // by key: above the screen's bottom edge
constexpr float kCentredGap = 76;  // centred: clear of the modifiers' pill (28 + 36 high) below it
constexpr float kCentredW = 280;
constexpr float kInset = 2;    // each side of a card, so the two groups stay apart
constexpr float kWell = 3;     // the fill inside the pill
constexpr float kPad = 12;     // the icon's and the number's distance from the ends
constexpr float kIcon = 20;
constexpr uint32_t kHideMs = 1500;
const Font kNumber = type::titleLarge.bold(700);
const Font kPercent = type::labelMedium.bold(700);
const Font kWord = type::labelLarge.bold(700);
}  // namespace

BuiltinDisplayOsd::BuiltinDisplayOsd(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {
    cards_[Brightness].keys = 2, cards_[Brightness].firstKey = 0;
    cards_[Volume].keys = 3, cards_[Volume].firstKey = 2;
}

BuiltinDisplayOsd::~BuiltinDisplayOsd() {
    for (Card &c : cards_) {
        if (c.hideTimer) host_.timerCancel(c.hideTimer);
        if (c.node) {
            gpu_.forget(c.node);
            host_.nodeDestroy(c.node);
        }
    }
}

// ---- geometry -------------------------------------------------------------------------------

float BuiltinDisplayOsd::groupLeft() const {
    if (cfg_.leftOffsetPx >= 0) return float(cfg_.leftOffsetPx);
    return std::max(0.f, std::round((float(cfg_.screenWidth) - 5.f * float(cfg_.keySizePx)) / 2));
}
float BuiltinDisplayOsd::cardX(const Card &c) const {
    if (!cfg_.alignToKeys) return std::round((float(cfg_.screenWidth) - cardW(c)) / 2);
    return groupLeft() + float(c.firstKey * cfg_.keySizePx) + kInset;
}
float BuiltinDisplayOsd::cardW(const Card &c) const {
    if (!cfg_.alignToKeys) return std::max(kH, std::min(kCentredW, float(cfg_.screenWidth) - 2 * kPad));
    return std::max(kH, float(c.keys * cfg_.keySizePx) - 2 * kInset);
}
float BuiltinDisplayOsd::restY() const { return float(cfg_.screenHeight) - cfg_.bottomInset - kH - (cfg_.alignToKeys ? kGap : kCentredGap); }
// Down: all of it below the bottom edge, its shadow too.
float BuiltinDisplayOsd::hiddenY() const { return float(cfg_.screenHeight) + 48.f; }

ms_rect BuiltinDisplayOsd::box(CardId id) const {
    const Card &c = cards_[id];
    return {int32_t(std::floor(cardX(c))), int32_t(std::floor(restY())), int32_t(std::ceil(cardW(c))), int32_t(kH)};
}

// ---- the nodes ------------------------------------------------------------------------------

void BuiltinDisplayOsd::update(const BuiltinDisplayOsdConfig &cfg) {
    const bool geom = cfg.screenWidth != cfg_.screenWidth || cfg.screenHeight != cfg_.screenHeight || cfg.scale != cfg_.scale ||
                      cfg.z != cfg_.z || cfg.keySizePx != cfg_.keySizePx || cfg.leftOffsetPx != cfg_.leftOffsetPx ||
                      cfg.bottomInset != cfg_.bottomInset || cfg.alignToKeys != cfg_.alignToKeys;
    const bool realigned = cfg.alignToKeys != cfg_.alignToKeys;
    const bool themed = !(cfg.theme == cfg_.theme);
    const bool previewChanged = cfg.preview != cfg_.preview;
    cfg_ = cfg;
    cfg_.keySizePx = std::clamp(cfg_.keySizePx, 24, 160);
    if (cfg_.screenWidth <= 0 || cfg_.screenHeight <= 0) return;
    gpu_.setUiFamily(cfg_.theme.font);
    if (realigned)
        for (Card &c : cards_) hide(c, false);  // two cards up by key would lie on each other centred
    for (Card &c : cards_) {
        if (!c.node) continue;
        if (geom) {
            c.placed = false;
            ensure(c);
        } else if (themed) {
            host_.canvasDamage(c.node);
        }
    }
    if (previewChanged) {
        for (Card &c : cards_) {
            if (cfg_.preview) present(c);
            else if (c.shown && !c.hideTimer) c.hideTimer = host_.timerStart(kHideMs, false);
        }
    }
}

// The node exists, is sized for the card and sits where it should (no animation).
void BuiltinDisplayOsd::ensure(Card &c) {
    if (!c.node) {
        c.node = host_.nodeCreate(MS_NODE_CANVAS);
        c.placed = false;
    }
    if (!c.node || c.placed) return;
    c.w = cardW(c);
    c.texW = int32_t(std::lround(c.w * float(cfg_.scale)));
    c.texH = int32_t(std::lround(kH * float(cfg_.scale)));
    host_.canvasSize(c.node, c.texW, c.texH, false);
    place(c, false);
    c.placed = true;
    host_.canvasDamage(c.node);
}

void BuiltinDisplayOsd::place(Card &c, bool animate) {
    if (!c.node) return;
    Node n;
    n.screen()
        .rect(int32_t(std::lround(cardX(c))), int32_t(std::lround(c.shown ? restY() : hiddenY())), int32_t(std::lround(c.w)), int32_t(kH))
        .z(cfg_.z)
        .radius(kH / 2)
        .material(c.shown ? static_cast<decltype(MS_MATERIAL_NONE)>(c.material) : MS_MATERIAL_NONE)  // parked below the edge: no glass to keep up
        .rim(true)
        .shadow(true)
        .catchPointer(false);
    if (!animate) n.instant();
    host_.nodeSet(c.node, n);
}

void BuiltinDisplayOsd::setGlass(CardId id, uint32_t material) {
    Card &c = cards_[id];
    if (material == c.material) return;
    c.material = material;
    if (c.node && c.shown) host_.nodeSet(c.node, Node().material(material));
}

void BuiltinDisplayOsd::present(Card &c) {
    if (cfg_.screenWidth <= 0) return;
    ensure(c);
    if (!c.node) return;
    if (c.hideTimer) host_.timerCancel(c.hideTimer);
    c.hideTimer = cfg_.preview ? 0 : host_.timerStart(kHideMs, false);
    // Centred, both kinds have the one place: the other card gives it up, without a slide.
    bool swapped = false;
    if (!cfg_.alignToKeys)
        for (Card &o : cards_)
            if (&o != &c && o.shown) hide(o, false), swapped = true;
    if (!c.shown) {
        c.shown = true;
        place(c, !swapped);
    }
    host_.canvasDamage(c.node);
}

void BuiltinDisplayOsd::hide(Card &c, bool animate) {
    if (c.hideTimer) host_.timerCancel(c.hideTimer);
    c.hideTimer = 0;
    if (!c.shown) return;
    c.shown = false;
    place(c, animate);
}

void BuiltinDisplayOsd::show(const std::string &kind, const std::string &, int value, bool muted, bool boosted, bool presentIt) {
    const bool volume = kind == "volume";
    if (!volume && kind != "brightness" && kind != "kbd_backlight") return;
    Card &c = cards_[volume ? Volume : Brightness];
    c.value = std::clamp(value, 0, 100);
    c.muted = volume && muted;
    c.boosted = kind == "brightness" && boosted;
    c.keyboard = kind == "kbd_backlight";
    if (presentIt) present(c);
    else if (c.node) host_.canvasDamage(c.node);
}

bool BuiltinDisplayOsd::timer(ms_handle t) {
    if (!t) return false;
    for (Card &c : cards_) {
        if (t != c.hideTimer) continue;
        const uint64_t nowMs = host_.timeMs();
        if (&c == &cards_[Volume] && (c.volAnim.moving(nowMs) || c.muteAnim.moving(nowMs))) {
            c.hideTimer = host_.timerStart(500, false);
            return true;
        }
        c.hideTimer = 0;
        if (!cfg_.preview) hide(c);
        return true;
    }
    return false;
}

bool BuiltinDisplayOsd::owns(ms_handle node) const {
    return node && (node == cards_[Brightness].node || node == cards_[Volume].node);
}

// ---- drawing --------------------------------------------------------------------------------

std::string BuiltinDisplayOsd::iconFor(const Card &c, CardId id) const {
    if (id == Volume) return (c.muted || c.value == 0) ? "volume_off" : c.value < 50 ? "volume_down" : "volume_up";
    if (c.keyboard) return "keyboard";
    return c.value < 50 ? "brightness_low" : "brightness_high";
}

void BuiltinDisplayOsd::draw(Card &c) {
    Ui &ui = c.ui;
    const Palette &P = ui.pal();
    SkCanvas *cv = ui.canvas();
    const CardId id = &c == &cards_[Volume] ? Volume : Brightness;
    const float w = c.w, r = kH / 2;
    const SkRRect pill = SkRRect::MakeRectXY(SkRect::MakeWH(w, kH), r, r);

    // The body: the glass card (the core's material shows through it).
    Rgba body = P.windowCard;
    body.a *= hero::cardAlpha(cfg_.theme);
    fill(ui, {0, 0, w, kH}, r, body);

    float curVol = 0.f;
    float curMute = 0.f;

    if (id == Volume) {
        const uint64_t nowMs = ui.now() ? ui.now() : 1;
        const float targetVal = std::clamp(float(c.value) / 100.f, 0.f, 1.f);
        if (!c.init) {
            c.init = true;
            if (c.muted) {
                c.volAnim = Anim(0.f);
                c.muteAnim = Anim(1.f);
            } else {
                c.volAnim = Anim(targetVal);
                c.muteAnim = Anim(0.f);
            }
        }

        const Motion &quick = ui.theme().curve("quick");
        static const Motion muteMotion{{0.2f, 0, 0, 1, 1, 1}, {0.2f, 0, 0, 1, 1, 1}, 260, 260};

        const float sampleVol = c.volAnim.at(nowMs);
        const float sampleMute = c.muteAnim.at(nowMs);

        float targetVol = 0.f;
        float targetMute = 0.f;

        if (c.muted) {
            // Mute pressed: First animate volume down to 0, then animate mute to 1.
            if (sampleVol > 0.001f) {
                targetVol = 0.f;
                targetMute = 0.f;
            } else {
                targetVol = 0.f;
                targetMute = 1.f;
            }
        } else {
            // Unmute pressed: First animate mute down to 0, then animate volume up to targetVal.
            if (sampleMute > 0.001f) {
                targetMute = 0.f;
                targetVol = 0.f;
            } else {
                targetMute = 0.f;
                targetVol = targetVal;
            }
        }

        c.volAnim.set(targetVol, quick, false, nowMs);
        c.muteAnim.set(targetMute, muteMotion, false, nowMs);

        curVol = c.volAnim.at(nowMs);
        curMute = c.muteAnim.at(nowMs);

        if (c.volAnim.moving(nowMs) || c.muteAnim.moving(nowMs)) {
            ui.wake();
        }
    }

    // The fill: the value, eased; a sliver below the pill's own width fades in instead of shrinking.
    const float level = id == Volume ? curVol : ui.ease("level", float(c.value) / 100.f, "quick");
    const float m = id == Volume ? curMute : ui.ease("muted", c.muted ? 1.f : 0.f, "fade");
    const Rgba fillC = mix(P.primary, fade(P.colorOnSurfaceVariant, 0.45f), m);
    const Rgba onFill = mix(P.colorOnPrimary, P.colorOnSurface, m);
    const Rgba base = P.colorOnSurface;
    const float wellH = kH - 2 * kWell, wellR = wellH / 2, wellW = w - 2 * kWell;
    const float fw = std::clamp(level, 0.f, 1.f) * wellW;
    const Box fillBox{kWell, kWell, std::max(fw, wellH), wellH};
    const float fillAlpha = fw >= wellH ? 1.f : clamp01(fw / wellH);
    if (fillAlpha > 0.001f) fill(ui, fillBox, wellR, fade(fillC, fillAlpha));

    // Boosted: adaptive brightness has the panel above this level; a glow at the tip says so.
    const float g = ui.ease("boost", c.boosted ? 1.f : 0.f, "fade");
    if (g > 0.01f && fillAlpha > 0.001f) {
        cv->save();
        cv->clipRRect(pill, true);
        SkPaint glow;
        glow.setAntiAlias(true);
        glow.setColor4f(sk(fade(mix(P.primary, Rgba{1, 1, 1, 1}, 0.5f), 0.6f * g)));
        glow.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 4.f));
        cv->drawCircle(fillBox.right() - wellR, kH / 2, wellR * 0.6f, glow);
        cv->restore();
    }

    // The icon and the number (the eased level, so it counts along with the fill).
    const std::string icon = iconFor(c, id);
    const std::string number = std::to_string(int(std::lround(std::clamp(level, 0.f, 1.f) * 100.f)));

    auto content = [&](Rgba col) {
        const Box iconBox{kPad, (kH - kIcon) / 2, kIcon, kIcon};
        if (id == Brightness && !c.keyboard) {
            drawMorph(ui, Morph::BrightnessLevel, iconBox, level, col);
        } else if (id == Volume) {
            if (curMute > 0.0001f) {
                drawMorph(ui, Morph::VolumeMute, iconBox, curMute, col);
            } else {
                drawMorph(ui, Morph::VolumeLevel, iconBox, curVol, col);
            }
        } else {
            glyph(ui, icon, kPad + kIcon / 2, kH / 2, kIcon, col, 1.f, 500);
        }
        const float right = w - kPad;
        if (id == Volume) {
            if (m > 0.001f) {
                text(ui, "Muted", right, midBaseline(ui, kWord, 0, kH), kWord, fade(col, m), Align::Right);
            }
            if (m < 0.999f) {
                const float baseline = midBaseline(ui, kNumber, 0, kH);
                const float pw = textWidth(ui, "%", kPercent);
                text(ui, "%", right, baseline, kPercent, fade(col, 0.8f * (1.f - m)), Align::Right);
                text(ui, number, right - pw - 1, baseline, kNumber, fade(col, 1.f - m), Align::Right);
            }
        } else {
            const float baseline = midBaseline(ui, kNumber, 0, kH);
            const float pw = textWidth(ui, "%", kPercent);
            text(ui, "%", right, baseline, kPercent, fade(col, 0.8f), Align::Right);
            text(ui, number, right - pw - 1, baseline, kNumber, col, Align::Right);
        }
    };
    content(base);
    if (fillAlpha > 0.001f) {
        // Over the fill, the same content in the on-accent colour.
        cv->save();
        cv->clipRRect(SkRRect::MakeRectXY(fillBox.sk(), wellR, wellR), true);
        content(mix(base, onFill, fillAlpha));
        cv->restore();
    }
}

void BuiltinDisplayOsd::paint(ms_handle node, const ms_canvas_target &t) {
    Card *card = nullptr;
    for (Card &c : cards_)
        if (c.node && c.node == node) card = &c;
    if (!card || card->w <= 0) return;
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    const float s = float(t.width) / card->w;
    cv->save();
    cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);  // small: always whole
    cv->scale(s, s);
    card->ui.begin(cv, gpu_, cfg_.theme, host_.timeMs(), kH / 2, card->w, float(t.height) / s);
    draw(*card);
    card->ui.end();
    cv->restore();
    painting.done();
    if (card->ui.moving()) host_.canvasDamage(node);
}

std::string BuiltinDisplayOsd::describe() const {
    std::ostringstream o;
    const char *names[] = {"brightness", "volume"};
    for (int i = 0; i < CardCount; ++i) {
        const Card &c = cards_[i];
        const ms_rect b = box(CardId(i));
        o << names[i] << (c.shown ? " up" : " down") << " value " << c.value << (c.muted ? " muted" : "") << (c.boosted ? " boosted" : "")
          << (c.keyboard ? " keyboard" : "") << " at " << b.x << "," << b.y << " " << b.w << "x" << b.h << '\n';
    }
    if (!cfg_.alignToKeys) o << "centred";
    else o << "keys " << cfg_.keySizePx << " px from " << cfg_.leftOffsetPx << (cfg_.preview ? " (preview)" : "");
    return o.str();
}

}  // namespace stillwater::ui
