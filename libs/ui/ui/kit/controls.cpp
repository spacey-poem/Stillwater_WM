#include <algorithm>
#include "ui/kit/controls.hpp"
#include "ui/kit/window_chrome.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/scaled_layer.hpp"

#include "ui/draw_util.hpp"
#include "stillwater/plugin.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/effects/SkGradient.h"

#include <cmath>
#include <cstring>
#include <optional>

namespace stillwater::ui::kit {

namespace {
float maxf(float a, float b) { return a > b ? a : b; }

float maxDistToCorners(Box b, float cx, float cy) {
    const float dx = std::max(cx - b.x, b.right() - cx);
    const float dy = std::max(cy - b.y, b.bottom() - cy);
    return std::hypot(dx, dy);
}

// A circle that thins out past its edge: it still covers all it reaches. `within`: before its edge, a light.
void softly(SkPaint &p, float cx, float cy, float &r, Rgba color, float soft, bool within = false) {
    p.setColor4f(sk(color));
    if (soft <= 0 || r <= 0) return;
    const SkColor4f to[2] = {sk(color), sk(fade(color, 0))};
    const float at[2] = {within ? 1 - soft : 1 / (1 + soft), 1};
    if (!within) r *= 1 + soft;
    const SkGradient g{{SkSpan(to), SkSpan(at), SkTileMode::kClamp}, {}};
    p.setShader(SkShaders::RadialGradient({cx, cy}, r, g));
    p.setColor(SK_ColorBLACK);  // the shader has the strength
    p.setDither(true);
}

void drawClippedCircle(Ui &ui, Box b, float radius, float cx, float cy, float circleR, Rgba color, float soft = 0, bool within = false) {
    if (color.a <= 0.002f || circleR <= 0.001f || b.w <= 0 || b.h <= 0) return;
    SkCanvas *c = ui.canvas();
    const float r = std::max(0.f, std::min(radius, std::min(b.w, b.h) / 2.f));
    SkPaint p;
    p.setAntiAlias(true);
    softly(p, cx, cy, circleR, color, soft, within);
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(b.sk(), r, r), true);
    c->drawCircle(cx, cy, circleR, p);
    c->restore();
}

void drawClippedWithHole(Ui &ui, Box b, float radius, float outerCx, float outerCy, float outerR,
                         float holeCx, float holeCy, float holeR, Rgba color, float soft = 0) {
    if (color.a <= 0.002f || b.w <= 0 || b.h <= 0) return;
    SkCanvas *c = ui.canvas();
    const float r = std::max(0.f, std::min(radius, std::min(b.w, b.h) / 2.f));
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor4f(sk(color));
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(b.sk(), r, r), true);
    if (holeR > 0.01f) {
        const SkRect hr = SkRect::MakeXYWH(holeCx - holeR, holeCy - holeR, 2.f * holeR, 2.f * holeR);
        c->clipRRect(SkRRect::MakeOval(hr), SkClipOp::kDifference, true);
    }
    if (outerR > 0.0f) {
        softly(p, outerCx, outerCy, outerR, color, soft);
        c->drawCircle(outerCx, outerCy, outerR, p);
    } else {
        c->drawRRect(SkRRect::MakeRectXY(b.sk(), r, r), p);
    }
    c->restore();
}

// A curve's progress `ms` into it (0..1, overshoot kept), and whether it's done.
float curveAt(const Motion &m, bool firm, float ms, bool *done = nullptr) {
    const float d = float(firm ? m.firmDuration : m.duration);
    const float x = d > 0 ? ms / d : 1.f;
    if (done) *done = x >= 1;
    return x >= 1 ? 1.f : bezierSpline(firm ? m.firmCurve : m.curve, std::max(0.f, x));
}

// opacity on a whole item (a Rectangle with children): a layer when it isn't 1.
struct Opacity {
    Opacity(Ui &ui, Box b, float o) : ui_(ui), on_(o < 0.999f) {
        if (on_) {
            const SkRect r = b.inset(-2).sk();
            ui_.canvas()->saveLayerAlphaf(&r, std::max(0.f, o));
        }
    }
    ~Opacity() {
        if (on_) ui_.canvas()->restore();
    }
    Ui &ui_;
    bool on_;
};
}  // namespace

// ── StateLayer ──────────────────────────────────────────────────────────────────

void stateLayer(Ui &ui, const std::string &id, Box b, float radius, Rgba color, const Layer &o) {
    const Style::States &st = ui.style().states;
    const float hover = o.hover >= 0 ? o.hover : st.hover;
    const bool hov = o.enabled && ui.hit(id, b, radius, o.flags | (o.hoverVisible ? 0u : uint32_t(kNoHover)));
    const bool prs = o.enabled && ui.pressed(id);
    const float level = !o.enabled                                ? 0.f
                        : o.dragged                               ? st.drag
                        : prs                                     ? (o.press >= 0 ? o.press : st.press)
                        : o.selected                              ? st.selected
                        : o.keyboardFocus                         ? st.focus
                        : (hov && o.hoverVisible && !o.zoomHover) ? hover
                                                                  : 0.f;
    const float l = ui.ease(id + "#level", level, "quick");
    if (l > 0.001f) fill(ui, b, radius, fade(color, l));
    hoverRipple(ui, id + "#zoom", b, radius, color, o.zoomHover && o.hoverVisible && o.enabled && hov, hover);
}

// How much longer a ripple takes to cover `dist` px than the curve's own duration: the curve's
// time is tuned for a button or a short row (kRippleReach px); past that the edge would race
// (a 950 px row: ~50 px a frame at 60 Hz, a staircase), so the time grows with the distance,
// as its square root (a long row still answers at once), at most kRippleMaxScale times.
static float rippleScale(float dist) {
    constexpr float kRippleReach = 160.f, kRippleMaxScale = 2.5f;
    return std::clamp(std::sqrt(dist / kRippleReach), 1.f, kRippleMaxScale);
}

void hoverRipple(Ui &ui, const std::string &id, Box b, float radius, Rgba color, bool on, float opacity) {
    using H = Style::Hover;
    const H &fx = ui.style().hover;
    if (opacity < 0) opacity = ui.style().states.hover;
    // The effects that are one amount: what is lit all over, and the outline.
    const bool spot = fx.effect == H::Ripple && fx.spot > 0;
    if (fx.effect != H::Ripple || spot || fx.line > 0) {
        const float a = clamp01(ui.ease(id + "#hf", on ? 1.f : 0.f, on ? fx.curve.c_str() : fx.leaveCurve.c_str(), true, on ? fx.time : fx.leaveTime));
        if (a > 0.002f) {
            if (fx.effect == H::Fade) {
                fill(ui, b, radius, fade(color, a * opacity));
            } else if (fx.effect == H::Grow) {
                const Box g = b.scaled(0.75f + 0.25f * a);
                fill(ui, g, std::min(radius, std::min(g.w, g.h) / 2), fade(color, a * opacity));
            } else if (spot) {
                Ui::Memo &m = ui.memo(id + "#hr");
                if (on) {
                    m.f[0] = std::clamp(ui.pointer().fX, b.x, b.right()), m.f[1] = std::clamp(ui.pointer().fY, b.y, b.bottom());
                    if (fx.from == H::Centre) m.f[0] = b.cx(), m.f[1] = b.cy();
                    else ui.followPointer();
                }
                if (fx.base > 0) fill(ui, b, radius, fade(color, a * opacity * fx.base));
                drawClippedCircle(ui, b, radius, m.f[0], m.f[1], fx.spot, fade(color, a * opacity * (1 - fx.base)), fx.soft, true);
            }
            if (fx.line > 0) stroke(ui, b, radius, 1, fade(color, a * fx.line));
        }
        if (fx.effect != H::Ripple || spot) return;
    }

    Ui::Memo &m = ui.memo(id + "#hr");
    if (on) {
        const float px = fx.from == H::Centre ? b.cx() : std::clamp(ui.pointer().fX, b.x, b.right());
        const float py = fx.from == H::Centre ? b.cy() : std::clamp(ui.pointer().fY, b.y, b.bottom());
        if (!m.init || m.i[0] == 0) {
            m.init = true;
            m.i[0] = 1;
            m.i[1] = 0;
            m.f[0] = px;
            m.f[1] = py;
            ui.snap(id + "#hrIn", 0.f);
            ui.snap(id + "#hrOut", 0.f);
        }
        const float inT = ui.ease(id + "#hrIn", 1.f, fx.curve.c_str(), true, fx.time * rippleScale(maxDistToCorners(b, m.f[0], m.f[1])));
        if (inT < 0.999f && fx.follow) {
            m.f[0] = px;
            m.f[1] = py;
        }
        const float outerR = maxDistToCorners(b, m.f[0], m.f[1]) * maxf(inT, 0.f);
        drawClippedCircle(ui, b, radius, m.f[0], m.f[1], outerR, fade(color, clamp01(inT) * opacity), fx.soft);
        return;
    }

    if (m.init && m.i[0] == 1) {
        m.i[0] = 0;
        m.i[1] = 1;
        m.f[2] = fx.from == H::Centre ? b.cx() : std::clamp(ui.pointer().fX, b.x, b.right());
        m.f[3] = fx.from == H::Centre ? b.cy() : std::clamp(ui.pointer().fY, b.y, b.bottom());
        ui.snap(id + "#hrOut", 0.f);
    }
    if (m.init && m.i[1] == 1) {
        const float inT = ui.ease(id + "#hrIn", fx.over, fx.leaveCurve.c_str(), true, fx.leaveTime * rippleScale(maxDistToCorners(b, m.f[0], m.f[1])));
        const float outT = ui.ease(id + "#hrOut", 1.f, fx.leaveCurve.c_str(), true, fx.leaveTime * rippleScale(maxDistToCorners(b, m.f[2], m.f[3])));
        const float alpha = clamp01(1.f - outT) * opacity;
        if (outT < 0.999f && fx.leave == H::Back) {
            // It draws together again where the pointer went out.
            const float left = clamp01(1 - outT), r = maxDistToCorners(b, m.f[2], m.f[3]) * left * std::min(1.f, maxf(inT, 0.f));
            drawClippedCircle(ui, b, radius, m.f[2], m.f[3], r, fade(color, opacity * std::sqrt(left)), fx.soft);
        } else if (alpha > 0.002f && outT < 0.999f) {
            const float outerR = maxDistToCorners(b, m.f[0], m.f[1]) * maxf(inT, 0.f);
            const float holeR = fx.leave == H::Hole ? maxDistToCorners(b, m.f[2], m.f[3]) * maxf(outT, 0.f) : 0.f;
            drawClippedWithHole(ui, b, radius, m.f[0], m.f[1], outerR, m.f[2], m.f[3], holeR, fade(color, alpha), fx.soft);
        } else {
            m.i[1] = 0;
        }
    }
}

Lift::Lift(Ui &ui, const std::string &id, Box b, bool enabled) : ui_(ui) {
    const Style &s = ui.style();
    if ((s.hover.scale == 1 && s.press.scale == 1) || ui.lifted) return;  // (a tool's ground lifts with its button)
    const bool prs = enabled && ui.pressed(id), hov = enabled && ui.over(id);
    const float to = prs ? s.press.scale : hov ? s.hover.scale : 1.f;
    const float k = std::clamp(prs || !hov ? ui.ease(id + "#lift", to, s.press.curve.c_str(), false, s.press.time)
                                           : ui.ease(id + "#lift", to, s.hover.curve.c_str(), false, s.hover.time), 0.8f, 1.2f);
    if (std::fabs(k - 1) < 0.0005f) return;
    on_ = ui.lifted = true;
    smooth_ = ui.smoothText();
    ui.setSmoothText(true);
    SkCanvas *c = ui.canvas();
    c->save();
    c->translate(b.cx(), b.cy());
    c->scale(k, k);
    c->translate(-b.cx(), -b.cy());
}
Lift::~Lift() {
    if (!on_) return;
    ui_.canvas()->restore();
    ui_.lifted = false;
    ui_.setSmoothText(smooth_);
}

// ── What the components say to assistive technology ─────────────────────────────

Access accessOf(const LineEdit &e, const std::string &name, bool focused, bool dots) {
    Access a;
    a.role = dots ? Role::Password : Role::Entry;
    a.name = name;
    a.states = accIf(focused, kAccFocused);
    size_t caret = std::min(e.cursor, e.text.size());
    if (dots) {
        // Its length, as the dots on the screen tell it: never the text.
        for (size_t i = 0; i < e.text.size(); ++i) {
            if ((static_cast<unsigned char>(e.text[i]) & 0xC0) == 0x80) continue;
            if (i < caret) a.caret += 3;
            a.text += "•";
        }
    } else {
        a.text = e.text, a.caret = caret;
    }
    if (e.all) a.selTo = a.text.size();
    return a;
}

namespace {
void describeButton(Ui &ui, const std::string &id, Box b, bool enabled, const std::string &name, bool checkable = false, bool checked = false) {
    if (!ui.access()) return;
    Access a;
    a.role = checkable ? Role::Toggle : Role::Button;
    a.name = name;
    a.states = accIf(!enabled, kAccDisabled) | accIf(checkable, kAccCheckable) | accIf(checkable && checked, kAccChecked);
    ui.describe(id, b, std::move(a));
}

void describeSlider(Ui &ui, const std::string &id, Box b, bool enabled, const AccessRange &r, std::string says = {}, std::string name = {}) {
    if (!ui.access()) return;
    Access a;
    a.role = Role::Slider;
    a.name = std::move(name);
    a.description = std::move(says);  // "2 h", where the number alone doesn't tell
    a.states = accIf(!enabled, kAccDisabled);
    a.range = r;
    ui.describe(id, b, std::move(a));
}
}  // namespace

// ── IconButton ──────────────────────────────────────────────────────────────────

void iconButton(Ui &ui, const std::string &id, float x, float y, const IconButtonSpec &s) {
    const Palette &P = ui.pal();
    const float w = s.w > 0 ? s.w : s.size, h = s.h > 0 ? s.h : s.size;
    const Box b{x, y, w, h};
    const Style &st = ui.style();
    const float radius = s.radius >= 0 ? s.radius : st.corners.iconButton.of(ui.windowRadius(), h);
    // Turned off (filled, tonal) or on (standard, outlined) it is the variant's other look.
    const auto lookOf = [&](Variant v, bool checked) -> const Style::Look & {
        const bool on = s.checkable && checked, off = s.checkable && !checked;
        return (v == Variant::Filled || v == Variant::Tonal ? off : on) ? st.iconOther[int(v)] : st.icon[int(v)];
    };
    const Style::Look &look = lookOf(s.variant, s.checked);
    const Style::Colours now = Style::colours(look, P);
    const Lift lift(ui, id, b, s.enabled);

    const Rgba container = s.enabled ? now.ground : now.ground.a > 0 ? fade(P.colorOnSurface, disabledContainer) : transparent();
    const float fillTarget = container.a > 0 ? 1.f : 0.f;
    const float fillAmount = s.centerFill ? ui.ease(id + "#fill", fillTarget, "standard", true) : fillTarget;

    // What the icon sits on: with centerFill, the look it had until the fill is past halfway.
    Ui::Memo &m = ui.memo(id + "#m");
    if (!m.init) {
        m.init = true;
        m.i[0] = int(s.variant), m.i[1] = s.checked;
        m.f[0] = container.r, m.f[1] = container.g, m.f[2] = container.b, m.f[3] = container.a;
        m.s[0] = s.icon;
    }
    if (container.a > 0) m.f[0] = container.r, m.f[1] = container.g, m.f[2] = container.b, m.f[3] = container.a;
    if (!s.centerFill || std::fabs(fillAmount - fillTarget) < 0.5f) m.i[0] = int(s.variant), m.i[1] = s.checked;
    const Variant shown = Variant(m.i[0]);
    const Style::Colours seen = Style::colours(lookOf(shown, m.i[1] != 0), P);
    const Rgba iconColor = s.iconColor ? *s.iconColor : seen.glyph;

    if (!s.centerFill) {
        fill(ui, b, radius, container);
    } else {
        centerFill(ui, id + "#cf", b, fillTarget > 0.5f, Rgba{m.f[0], m.f[1], m.f[2], m.f[3]}, radius);
    }
    if (now.line.a > 0) stroke(ui, b, radius, look.width, now.line);
    if (now.edge.a > 0 && s.enabled) lightEdge(ui, b, radius, now.edge);

    Layer layer;
    layer.zoomHover = s.zoomHover;
    layer.enabled = s.enabled;
    layer.flags = s.flags;
    layer.hover = look.hover, layer.press = look.press;
    stateLayer(ui, id, b, radius, s.iconColor ? *s.iconColor : seen.wash, layer);

    // The glyph, swapping in place when it changes (swapIcon).
    const float iconSize = s.iconSize > 0 ? s.iconSize : (s.size >= 40 ? 24.f : std::round(s.size * 0.56f));
    const float rot = ui.ease(id + "#rot", s.rotation, "standard");
    const Rgba ink = s.enabled ? iconColor : fade(P.colorOnSurface, disabledContent);
    if (s.icon != m.s[0]) {
        if (s.swapIcon && !m.s[0].empty()) m.s[1] = m.s[0], m.t = ui.now() ? ui.now() : 1;
        else m.t = 0;
        m.s[0] = s.icon;
    }
    std::string face = m.s[0];
    float opacity = 1, scale = 1;
    if (m.t) {
        const Theme &th = ui.theme();
        const float el = float(ui.now() - m.t);
        const Motion &quick = th.curve("quick");
        bool outDone = false;
        const float p = curveAt(quick, false, el, &outDone);
        if (!outDone) {
            face = m.s[1];
            opacity = 1 - p, scale = 1 - 0.4f * p;
        } else {
            const float e2 = el - float(quick.duration);
            bool fadeDone = false, growDone = false;
            opacity = curveAt(th.curve("fade"), false, e2, &fadeDone);
            scale = 0.6f + 0.4f * curveAt(th.curve("standard"), true, e2, &growDone);
            if (fadeDone && growDone) m.t = 0;
        }
        ui.wake();
    }
    glyph(ui, face, b.cx(), b.cy(), iconSize, fade(ink, clamp01(opacity)), s.fill, 400, rot, scale);
    ui.tip(id, s.tip);
    describeButton(ui, id, b, s.enabled, {}, s.checkable, s.checked);
}

// ── PillButton ──────────────────────────────────────────────────────────────────

namespace {
Font pillFont(const PillSpec &s) { return s.compact ? type::labelMedium : type::labelLarge; }
}  // namespace

float pillWidth(Ui &ui, const PillSpec &s) {
    const float h = pillHeight(s);
    const float lw = textWidth(ui, s.text, pillFont(s));
    const float pad = s.variant == PillVariant::Text ? 2 * space3 : (s.compact ? 2 * space4 : 2 * space6);
    return std::max(h * 2, lw + (s.icon.empty() ? 0.f : 18 + space2) + pad);
}

float pillButton(Ui &ui, const std::string &id, float x, float y, const PillSpec &s) {
    const Palette &P = ui.pal();
    const float h = pillHeight(s), w = s.width > 0 ? s.width : pillWidth(ui, s);
    const Box b{x, y, w, h};
    const Style &st = ui.style();
    const float radius = st.corners.button.of(ui.windowRadius(), h);
    const Lift lift(ui, id, b, s.enabled);
    const bool filled = s.variant == PillVariant::Filled;
    const float fillAmount = s.centerFill ? ui.ease(id + "#fill", filled ? 1.f : 0.f, "standard", true) : (filled ? 1.f : 0.f);
    PillVariant shown = s.variant;
    if (s.centerFill && (filled || s.variant == PillVariant::Tonal)) shown = fillAmount > 0.5f ? PillVariant::Filled : PillVariant::Tonal;

    const Style::Look &look = st.pill[int(s.variant)];
    const Style::Colours now = Style::colours(look, P, s.destructive), seen = Style::colours(st.pill[int(shown)], P, s.destructive);
    const Rgba content = s.enabled ? seen.ink : fade(P.colorOnSurface, disabledContent);
    const Rgba under = s.centerFill && filled ? st.pill[Style::PillTonal].ground.of(P, s.destructive) : now.ground;
    fill(ui, b, radius, s.enabled ? under : now.ground.a > 0 ? fade(P.colorOnSurface, disabledContainer) : transparent());
    if (now.line.a > 0) stroke(ui, b, radius, look.width, s.enabled ? now.line : fade(P.colorOnSurface, disabledContainer));
    if (s.centerFill && s.enabled) {
        centerFill(ui, id + "#cf", b, filled, st.pill[Style::PillFilled].ground.of(P, s.destructive), radius);
    }
    if (now.edge.a > 0 && s.enabled) lightEdge(ui, b, radius, now.edge);
    Layer layer;
    layer.zoomHover = s.zoomHover;
    layer.enabled = s.enabled;
    layer.flags = s.flags;
    layer.hover = look.hover, layer.press = look.press;
    stateLayer(ui, id, b, radius, s.enabled ? seen.wash : content, layer);

    // The row: icon (18), spacing 8, label; centred.
    const Font f = pillFont(s);
    const float lw = textWidth(ui, s.text, f);
    const float rowW = (s.icon.empty() ? 0.f : 18 + space2) + lw;
    float cx = b.x + (w - rowW) / 2;
    if (!s.icon.empty()) {
        glyph(ui, s.icon, cx + 9, b.cy(), 18, s.enabled ? seen.glyph : content);
        cx += 18 + space2;
    }
    text(ui, s.text, cx, midBaseline(ui, f, b.y, h), f, content);
    describeButton(ui, id, b, s.enabled, s.text);
    return w;
}

// ── ToggleSwitch ────────────────────────────────────────────────────────────────

void toggleSwitch(Ui &ui, const std::string &id, float x, float y, bool checked, bool enabled, bool takesPointer) {
    const Palette &P = ui.pal();
    const Box b{x, y, kSwitchW, kSwitchH};
    Opacity op(ui, b, enabled ? 1.f : 0.4f);
    const float c = ui.ease(id + "#color", checked ? 1.f : 0.f, "fade");
    const Style &st = ui.style();
    const Style::Look &look = checked ? st.switchOn : st.switchOff;
    const Style::Colours off = Style::colours(st.switchOff, P), on = Style::colours(st.switchOn, P), &now = checked ? on : off;
    fill(ui, b, 14, mix(off.ground, on.ground, clamp01(c)));
    if (now.line.a > 0) stroke(ui, b, 14, look.width, now.line);
    if (now.edge.a > 0) lightEdge(ui, b, 14, now.edge);
    const float tw = ui.ease(id + "#w", checked ? 20.f : st.switchHandle, "standard");
    const float tx = ui.ease(id + "#x", checked ? kSwitchW - 20 - 4 : std::max(4.f, (kSwitchH - st.switchHandle) / 2 - 1), "standard");
    // The state layer: a wash round the handle on hover, a deeper one held. It
    // follows the handle, so it sits where the handle is going.
    const bool live = enabled && takesPointer;
    const bool hov = live && ui.hit(id, b, 14, kClick);
    const bool prs = live && ui.pressed(id);
    const float wash = ui.ease(id + "#state", prs ? (look.press >= 0 ? look.press : st.states.press) : hov ? (look.hover >= 0 ? look.hover : st.states.hover) : 0.f, "quick");
    if (wash > 0.001f) circle(ui, x + tx + tw / 2, b.cy(), 20, fade(now.wash, wash));
    circle(ui, x + tx + tw / 2, b.cy(), maxf(0, tw / 2), now.ink);
    if (ui.access()) {
        Access a;
        a.role = Role::Toggle;
        a.states = kAccCheckable | accIf(checked, kAccChecked) | accIf(!enabled, kAccDisabled);
        ui.describe(id, b, std::move(a), !takesPointer);
    }
}

// ── Chip ────────────────────────────────────────────────────────────────────────

float chipWidth(Ui &ui, const ChipSpec &s) {
    const bool sel = s.checkable && s.selected;
    const std::string g = sel ? "check" : s.icon;
    const float tw = textWidth(ui, s.text, type::labelLarge);
    const float row = (g.empty() ? 0.f : 18 + space2) + tw;
    return row + (g.empty() ? 2 * space4 : space2 + space3);
}

float chip(Ui &ui, const std::string &id, float x, float y, const ChipSpec &s) {
    const Palette &P = ui.pal();
    const bool sel = s.checkable && s.selected;
    const std::string g = sel ? "check" : s.icon;
    const Style::Look &look = sel ? ui.style().chipOn : ui.style().chip;
    const Style::Colours now = Style::colours(look, P);
    const float w = chipWidth(ui, s), radius = ui.style().corners.chip.of(ui.windowRadius(), 32);
    const Box b{x, y, w, 32};
    const Lift lift(ui, id, b, s.enabled);
    Opacity op(ui, b, s.enabled ? 1.f : disabledContent);
    fill(ui, b, radius, now.ground);
    if (now.line.a > 0) stroke(ui, b, radius, look.width, now.line);
    if (now.edge.a > 0 && s.enabled) lightEdge(ui, b, radius, now.edge);
    Layer layer;
    layer.zoomHover = s.zoomHover;
    layer.enabled = s.enabled;
    layer.hover = look.hover, layer.press = look.press;
    stateLayer(ui, id, b, radius, now.wash, layer);
    float cx = x + (g.empty() ? space4 : space2);
    if (!g.empty()) {
        glyph(ui, g, cx + 9, b.cy(), 18, now.glyph);
        cx += 18 + space2;
    }
    text(ui, s.text, cx, midBaseline(ui, type::labelLarge, y, 32), type::labelLarge, now.ink);
    describeButton(ui, id, b, s.enabled, s.text, s.checkable, s.selected);
    return w;
}

// ── PlayButton ──────────────────────────────────────────────────────────────────

void playButton(Ui &ui, const std::string &id, float x, float y, const PlaySpec &s) {
    const Palette &P = ui.pal();
    const Box b{x, y, s.size, s.size};
    const float radius = ui.ease(id + "#radius", s.playing ? s.size * 0.32f : s.size / 2, "standard", true);
    const float scale = ui.ease(id + "#scale", s.enabled && ui.pressed(id) ? 0.92f : 1.f, "quick");
    const Style::Colours now = Style::colours(ui.style().icon[Style::Filled], P);
    const Rgba content = s.enabled ? now.glyph : fade(P.colorOnSurface, disabledContent);
    SkCanvas *c = ui.canvas();
    c->save();
    c->translate(b.cx(), b.cy());
    c->scale(scale, scale);
    c->translate(-b.cx(), -b.cy());
    fill(ui, b, radius, s.enabled ? now.ground : fade(P.colorOnSurface, disabledContainer));
    Layer layer;
    layer.zoomHover = true;
    layer.enabled = s.enabled;
    stateLayer(ui, id, b, radius, s.enabled ? now.wash : content, layer);
    const float prog = ui.ease(id + "#prog", s.playing ? 1.f : 0.f, "emphasized");
    const float iconSize = std::round(s.size * 0.70f);
    const Box iconBox{b.cx() - iconSize / 2.f, b.cy() - iconSize / 2.f, iconSize, iconSize};
    drawPlayPause(ui, iconBox, prog, s.loading, content);
    c->restore();
    describeButton(ui, id, b, s.enabled, s.playing ? "Pause" : "Play");
}

// ── ThinSlider ──────────────────────────────────────────────────────────────────

float thinSliderPointer(Ui &ui, const std::string &id, Box b) {
    const Ui::Memo &m = ui.memo(id + "#m");
    if (ui.pressed(id)) return m.f[0];
    return clamp01((ui.pointer().fX - b.x) / maxf(1, b.w));
}

void thinSlider(Ui &ui, const std::string &id, Box b, const ThinSliderSpec &s) {
    const Palette &P = ui.pal();
    const Rgba color = s.color ? *s.color : P.primary;
    const Rgba trackColor = s.trackColor ? *s.trackColor : fade(P.colorOnSurface, 0.14f);
    // The MouseArea: 4 px past the line above and below.
    const bool hov = s.enabled && ui.hit(id, {b.x, b.y - 4, b.w, b.h + 8}, 0, kDrag | kGrabX);
    describeSlider(ui, id, b, s.enabled, {.to = 1, .value = clamp01(s.value)});
    const bool prs = s.enabled && ui.pressed(id);
    const bool moving = s.enabled && ui.dragging(id);
    auto at = [&](float px) { return clamp01((px - b.x) / maxf(1, b.w)); };
    const float px = ui.pointer().fX;

    // f[0] dragValue, f[1] the last hover ratio; i[0] was pressed, i[1] was hovered; t holding since.
    Ui::Memo &m = ui.memo(id + "#m");
    if (prs) {
        if (!m.i[0]) m.t = 0;  // a press ends a hold
        m.f[0] = at(px);
    } else if (m.i[0]) {
        m.t = ui.now() ? ui.now() : 1;  // released: hold
    }
    if (hov) m.f[1] = at(px);
    else if (m.i[1] && !prs && !m.t) m.f[0] = m.f[1];  // off the line, the faint fill draws back from where it left
    m.i[0] = prs, m.i[1] = hov;

    const bool active = hov || prs;
    const float eased = moving ? (ui.snap(id + "#eased", s.value), s.value) : ui.easeLinear(id + "#eased", s.value, 400);
    bool holding = m.t != 0;
    if (holding && (ui.now() - m.t >= 1000 || std::fabs(eased - m.f[0]) < 0.02f)) holding = false, m.t = 0;
    if (holding) ui.wake();
    const float grip = ui.ease(id + "#grip", moving ? 1.f : 0.f, "standard", true);
    const float shown = eased + (m.f[0] - eased) * grip;
    const float pointer = prs ? m.f[0] : at(px);
    const float played = clamp01(shown);
    const float reach = ui.ease(id + "#reach", active || holding ? 1.f : 0.f, "quick", true);
    const float edge = played + ((hov || prs ? pointer : m.f[0]) - played) * reach;

    const float th = ui.ease(id + "#thick", active ? s.thickness + 2 : s.thickness, "quick");
    const Box track{b.x, b.cy() - th / 2, b.w, th};
    fill(ui, track, th / 2, trackColor);
    const float faint = track.w * maxf(played, edge);
    if (faint > 0.5f) fill(ui, {track.x, track.y, faint, th}, th / 2, alpha(color, 0.28f));
    fill(ui, {track.x, track.y, maxf(th, track.w * std::min(played, edge)), th}, th / 2, color);

    // The handle pops in on hover and swells while held.
    const float amount = ui.ease(id + "#handle", active ? 1.f : 0.f, "standard", true);
    if (amount > 0.01f) {
        const float sc = ui.ease(id + "#hscale", prs ? 1.3f : 1.f, "quick");
        circle(ui, b.x + b.w * played, b.cy(), 7 * maxf(amount, 0) * sc, color);
    }
    // The tip over the pointer (over everything: drawn last).
    const float tipA = ui.ease(id + "#tip", active && !s.tipText.empty() ? 1.f : 0.f, "standard", true);
    if (tipA > 0.01f && !s.tipText.empty()) {
        const SkPoint o = ui.origin();
        const std::string txt = s.tipText;
        const float atX = b.x + b.w * pointer + o.fX, midY = b.cy() + o.fY;
        Ui *u = &ui;
        ui.later([u, txt, atX, midY, tipA] {
            const Font f{12, 400, true};
            const float tw = textWidth(*u, txt, f), lh = lineHeight(*u, f);
            const float w = tw + 16, h = lh + 8;
            const float x = std::max(8.f, std::min(u->width() - w - 8, atX - w / 2));
            const float bottom = midY - 12;
            SkCanvas *c = u->canvas();
            // Grows from its bottom centre, drawn at 100% into a scaled layer (scaled_layer.hpp).
            const float k = 0.75f + 0.25f * tipA;
            const SkRect bounds = SkRect::MakeXYWH(x, bottom - h, w, h).makeOutset(2.f, 2.f);
            const int n = saveScaledLayer(c, &bounds, x + w / 2, bottom, k, clamp01(tipA));
            fill(*u, {x, bottom - h, w, h}, radiusSm, {0.08f, 0.08f, 0.09f, 0.9f});
            text(*u, txt, x + w / 2, midBaseline(*u, f, bottom - h, h), f, {1, 1, 1, 1}, Align::Center);
            c->restoreToCount(n);
        });
    }
}

// ── SeekBar, LevelSlider ────────────────────────────────────────────────────────

namespace {
constexpr float kSliderPad = 6, kHandle = 20;  // Basic style's Slider padding; the handle
float visualPos(const SliderRange &r) { return r.to != r.from ? clamp01((r.value - r.from) / (r.to - r.from)) : 0.f; }
float sliderPosOf(const SliderRange &r, float value) { return r.to != r.from ? clamp01((value - r.from) / (r.to - r.from)) : 0.f; }

// Tracks the slider's pre-interaction value in Ui's persistent origin map (when enabled).
// Returns the origin value to display, or nullopt if unchanged / disabled / feature off.
std::optional<float> trackSliderOrigin(Ui &ui, const std::string &id, const SliderRange &r, bool enabled, bool prs) {
    Ui::Origin *o = ui.origin(id);
    if (!o) return std::nullopt;
    if (!o->locked) {
        if (prs && o->set) o->locked = true;
        else {
            o->value = r.value;
            o->set = true;
        }
    }
    if (!enabled || !o->set || !o->locked) return std::nullopt;
    const float span = std::fabs(r.to - r.from);
    const float tol = std::max(span * 0.002f, r.step > 0 ? r.step * 0.25f : 1e-4f);
    if (std::fabs(r.value - o->value) <= tol) return std::nullopt;
    return o->value;
}

void drawSliderOrigin(Ui &ui, const std::string &id, Box b, const SliderRange &r, float originVal, float th,
                      const std::function<std::string(float)> &fmt, std::optional<Rgba> ringColor) {
    const Palette &P = ui.pal();
    const float availW = b.w - 2 * kSliderPad;
    const float oPos = sliderPosOf(r, originVal);
    const float localX = kSliderPad + kHandle / 2 + oPos * maxf(1.f, availW - kHandle);
    const float ox = b.x + localX;
    const std::string oid = id + "/origin";
    const float dotY = b.cy() - th / 2 - 4.5f;
    // Generous touch-friendly hit box centered on the marker, stopping above the tick label row.
    const float hitLeft = std::max(b.x, ox - 14.f);
    const float hitRight = std::min(b.right(), ox + 14.f);
    const float hitTop = dotY - 9.f;
    const float hitBottom = std::min(b.bottom(), b.cy() + 7.f);
    const Box hitB{hitLeft, hitTop, maxf(1.f, hitRight - hitLeft), maxf(1.f, hitBottom - hitTop)};
    const bool hov = ui.hitAlias(oid, hitB, 8.f, id, localX, b.h / 2);
    const float hovK = ui.ease(oid + "#hov", hov ? 1.f : 0.f, "quick");

    const Rgba halo = ringColor ? *ringColor : P.surfaceContainerLow;
    const Rgba mark = mix(P.colorOnSurfaceVariant, P.primary, hovK);
    const float notchH = th + 6.f + 2.f * hovK;
    const float notchW = 2.25f + 0.75f * hovK;
    const float dotR = 3.25f + 1.25f * hovK;

    Ui::Quiet quiet(ui);
    if (hovK > 0.01f) {
        fill(ui, {ox - 10.f, b.cy() - 12.f, 20.f, 22.f}, 10.f, fade(P.primary, 0.14f * hovK));
    }
    fill(ui, {ox - notchW / 2 - 1.f, b.cy() - notchH / 2 - 1.f, notchW + 2.f, notchH + 2.f}, (notchW + 2.f) / 2, fade(halo, 0.9f));
    fill(ui, {ox - notchW / 2, b.cy() - notchH / 2, notchW, notchH}, notchW / 2, mark);
    circle(ui, ox, dotY, dotR + 1.2f, halo);
    circle(ui, ox, dotY, dotR, mark);

    if (hov || ui.ringed(id)) {
        const std::string lbl = fmt ? fmt(originVal) : [&] {
            char buf[32];
            std::snprintf(buf, sizeof buf, "%g", double(originVal));
            return std::string(buf);
        }();
        if (hov) ui.tip(oid, "Reset to " + lbl, Ui::TipSide::Above);
        else ui.tip(id, "Reset to " + lbl + " (Backspace)", Ui::TipSide::Above);
    }
}
}  // namespace

float sliderValue(const Event &e, const SliderRange &r) {
    const float avail = e.w - 2 * kSliderPad;
    const float pos = clamp01((e.x - kSliderPad - kHandle / 2) / maxf(1, avail - kHandle));
    float v = r.from + (r.to - r.from) * pos;
    if (r.step > 0) v = r.from + std::round((v - r.from) / r.step) * r.step;
    return std::clamp(v, std::min(r.from, r.to), std::max(r.from, r.to));
}

void seekBar(Ui &ui, const std::string &id, Box b, const SeekBarSpec &s) {
    const Palette &P = ui.pal();
    const SliderRange &r = s.range;
    const bool hov = s.enabled && ui.hit(id, b, 0, kDrag | kGrabX);
    describeSlider(ui, id, b, s.enabled, {r.from, r.to, r.step, r.value, kSliderPad + kHandle / 2},
                   s.scaleText && ui.access() ? s.scaleText(r.value) : std::string());
    const bool prs = s.enabled && ui.pressed(id);
    const float availW = b.w - 2 * kSliderPad, left = b.x + kSliderPad;
    const float vp = visualPos(r);
    // f[0] heldAt, f[1] landed position (-1 none); i[0] was pressed; t holding since.
    Ui::Memo &m = ui.memo(id + "#m");
    if (!m.init) m.init = true, m.f[1] = -1;
    const bool dragged = prs && ui.dragging(id);
    if (prs && !m.i[0]) m.t = 0, m.f[1] = vp;
    if (!prs && m.i[0]) {
        m.f[0] = vp;
        m.t = ui.now() ? ui.now() : 1;
        m.f[1] = -1;
    }
    m.i[0] = prs;
    const float hoverRatio = clamp01((ui.pointer().fX - left) / maxf(1, availW));
    if (hov && m.t && std::fabs(hoverRatio - m.f[2]) > 1e-4f) m.t = 0;  // onHoverRatioChanged: holding = false
    m.f[2] = hoverRatio;
    bool holding = m.t && ui.now() - m.t < 1000;
    if (!holding) m.t = 0;
    else ui.wake();
    const bool active = s.enabled && (hov || prs);
    const float shown = dragged ? (ui.snap(id + "#shown", vp), vp) : ui.ease(id + "#shown", vp, "standard", true);
    const float previewT = holding ? m.f[0] : active && !prs ? hoverRatio : shown;
    const float preview = dragged ? (ui.snap(id + "#preview", previewT), previewT) : ui.ease(id + "#preview", previewT, "quick", true);
    const Rgba fillColor = s.enabled ? P.primary : P.outline;

    const float th = ui.ease(id + "#h", active ? 8.f : 6.f, "quick");
    const Box track{left, b.cy() - th / 2, availW, th};
    fill(ui, track, th / 2, P.surfaceContainerHighest);
    const float faint = maxf(0, maxf(shown, preview) * track.w);
    if (faint > 0.5f) fill(ui, {track.x, track.y, faint, th}, th / 2, fade(fillColor, 0.28f));
    fill(ui, {track.x, track.y, std::min(shown, preview) * track.w, th}, th / 2, fillColor);
    const float hs = ui.ease(id + "#hs", prs ? 1.3f : (active ? 1.1f : 1.f), "quick");
    const float hx = left + shown * (availW - kHandle) + kHandle / 2;
    circle(ui, hx, b.cy(), kHandle / 2 * hs, fillColor);
    SkPaint ring;
    ring.setAntiAlias(true);
    ring.setStyle(SkPaint::kStroke_Style);
    ring.setStrokeWidth(3 * hs);
    ring.setColor4f(sk(P.surfaceContainerLow));
    ui.canvas()->drawCircle(hx, b.cy(), (kHandle / 2 - 1.5f) * hs, ring);

    // Format helper shared by scale labels and the optional origin indicator tooltip.
    const float decimalsOf = s.scaleStep > 0 ? s.scaleStep : r.step;
    int dec = 0;
    if (decimalsOf > 0) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", double(decimalsOf));
        if (const char *dot = std::strchr(buf, '.')) dec = std::min(3, int(std::strlen(dot + 1)));
    }
    auto formatTick = [&](float v) {
        if (s.scaleText) return s.scaleText(v);
        char lbl[48];
        std::snprintf(lbl, sizeof lbl, "%.*f", dec, double(v));
        return std::string(lbl) + s.scaleUnit;
    };
    const auto originVal = trackSliderOrigin(ui, id, r, s.enabled, prs);

    // The scale under the track (on hover, or always when scaleAlways is set).
    const float so = s.scaleAlways ? 1.f : ui.ease(id + "#scale", active ? 1.f : 0.f, "quick");
    if (s.scaleShown && so > 0.01f && availW >= 64) {
    const float lo = std::min(r.from, r.to), hi = std::max(r.from, r.to), span = hi - lo;
    if (span > 0) {
    float step = s.scaleStep;
    if (!s.scaleMarks.empty()) step = span;  // unused below: the marks are the ticks
    else if (step <= 0) {
        const float fit = std::max(1.f, std::floor(availW / 64)), want = span / fit;
        const float mag = std::pow(10.f, std::floor(std::log10(want)));
        const float mults[] = {1, 2, 2.5f, 3, 5, 6, 10};
        step = span;
        bool found = false;
        for (int k = 0; k < 2 && !found; ++k)
            for (float mu : mults) {
                const float st = mu * mag * std::pow(10.f, float(k));
                if (st < want - 1e-6f) continue;
                if (r.step > 0 && std::fabs(st / r.step - std::round(st / r.step)) > 1e-4f) continue;
                step = st, found = true;
                break;
            }
    }
    std::vector<float> ticks;
    if (!s.scaleMarks.empty()) {
        for (float v : s.scaleMarks)
            if (v >= lo - 1e-6f && v <= hi + 1e-6f) ticks.push_back(v);
        std::sort(ticks.begin(), ticks.end());
    } else {
        ticks.push_back(lo);
        for (float v = std::ceil(lo / step - 1e-6f) * step; v < hi - step * 0.5f + 1e-6f; v += step)
            if (v - lo >= step * 0.5f - 1e-6f) ticks.push_back(v);
        ticks.push_back(hi);
    }
    if (!ticks.empty()) {
    // The mark at the current value (within half a step) is the selected preset.
    const float selTol = std::max(span * 0.005f, 1e-4f);
    const float rowY = b.cy() + 8, edgeX = preview * availW;
    const float hiAtX = (ticks.back() - r.from) / (r.to - r.from) * availW;
    const Font hiF{10, 400};
    const std::string hiTxt = formatTick(ticks.back());
    const float hiLeft = std::max(-kSliderPad, std::min(availW + kSliderPad - textWidth(ui, hiTxt, hiF), hiAtX - textWidth(ui, hiTxt, hiF) / 2));
    // A scale that only shows under the pointer isn't read out.
    std::optional<Ui::Quiet> quiet;
    if (!(s.enabled && s.scaleAlways)) quiet.emplace(ui);
    float prevRight = -1e9f;
    for (size_t ti = 0; ti < ticks.size(); ++ti) {
        const float v = ticks[ti];
        const float atX = (v - r.from) / (r.to - r.from) * availW;
        const float d = (atX - edgeX) / 18;
        float near = active ? std::exp(-d * d) : 0.f;
        const std::string t = formatTick(v);
        const Font f0{10, 400};
        const float tw0 = textWidth(ui, t, f0);
        const float lx0 = std::max(-kSliderPad, std::min(availW + kSliderPad - tw0, atX - tw0 / 2));
        if (ti > 0 && ti + 1 < ticks.size() && (lx0 < prevRight + 6.f || lx0 + tw0 > hiLeft - 6.f)) continue;
        prevRight = lx0 + tw0;

        // Hover eases in and out (a soft lift), rather than snapping bold.
        float hovK = 0.f;
        if (s.enabled && s.scaleAlways) {
            char vbuf[32];
            std::snprintf(vbuf, sizeof vbuf, "%g", double(v));
            const std::string tickId = id + "/tick/" + vbuf;
            const bool tickHov = ui.hit(tickId, {left + lx0 - 4.f, rowY - 2.f, tw0 + 8.f, 18.f}, 4.f, kClick);
            if (ui.pressed(tickId))
                if (Ui::Origin *o = ui.origin(id); o && o->set && !o->locked) o->locked = true;
            hovK = ui.ease(tickId + "#hov", tickHov ? 1.f : 0.f, "standard");
            describeButton(ui, tickId, {left + lx0 - 4.f, rowY - 2.f, tw0 + 8.f, 18.f}, true, t);
        }
        const bool selected = !s.scaleMarks.empty() && std::fabs(r.value - v) <= selTol;
        const float selK = s.scaleMarks.empty() ? 0.f : ui.ease(id + "/tick#sel" + t, selected ? 1.f : 0.f, "standard");
        near = std::max(near, 0.9f * hovK);
        const float emph = std::max(near, selK);
        const Font f{10, emph > 0.5f ? 700 : 400};
        const float k = 1 + 0.35f * near + 0.08f * hovK, tw = textWidth(ui, t, f);
        const float lx = std::max(-kSliderPad, std::min(availW + kSliderPad - tw, atX - tw / 2));
        const float base = so * (s.enabled ? (0.45f + 0.55f * emph) : 0.38f);
        const float alpha = base + (1.f - base) * hovK;
        SkCanvas *c = ui.canvas();
        if (hovK > 0.01f) {  // a faint state layer behind the hovered mark
            const float pw = tw0 + 10.f, ph = 16.f;
            fill(ui, {left + lx0 + tw0 / 2 - pw / 2, rowY - 1.f, pw, ph}, ph / 2, fade(P.primary, 0.10f * hovK));
        }
        c->save();
        c->translate(left + lx + tw / 2, rowY);
        c->scale(k, k);
        text(ui, t, -tw / 2, 10, f, fade(emph > 0.5f ? P.primary : P.colorOnSurfaceVariant, alpha));
        c->restore();
    }
    }
    }
    }
    // Drawn and registered after ticks so the origin marker always takes priority over overlapping ticks.
    if (originVal) drawSliderOrigin(ui, id, b, r, *originVal, th, formatTick, std::nullopt);
}

void levelSlider(Ui &ui, const std::string &id, Box b, const LevelSliderSpec &s) {
    const Palette &P = ui.pal();
    const SliderRange &r = s.range;
    const bool hov = s.enabled && ui.hit(id, b, 0, kDrag | kGrabX);
    describeSlider(ui, id, b, s.enabled, {r.from, r.to, s.keyStep > 0 ? s.keyStep : r.step, r.value, kSliderPad + kHandle / 2}, {}, s.name);
    const bool prs = s.enabled && ui.pressed(id);
    const bool dragged = prs && ui.dragging(id);
    const bool active = s.enabled && (hov || prs);
    const float boostFrom = s.boostFrom < 0 ? r.to : s.boostFrom;
    const float boostPos = (boostFrom - r.from) / maxf(1, r.to - r.from);
    const float vp = visualPos(r);
    const float availW = b.w - 2 * kSliderPad, left = b.x + kSliderPad;
    // The motion is SeekBar's: the level eases to a new value (a click, the snapshot
    // catching up, the wheel) and follows a drag at once; under the pointer the track
    // thickens and a faint fill previews where a click would set it.
    const float shown = dragged ? (ui.snap(id + "#shown", vp), vp) : ui.ease(id + "#shown", vp, "standard", true);
    const float hoverPos = clamp01((ui.pointer().fX - left - kHandle / 2) / maxf(1, availW - kHandle));
    const float previewT = active && !prs ? hoverPos : shown;
    const float preview = dragged ? (ui.snap(id + "#preview", previewT), previewT) : ui.ease(id + "#preview", previewT, "quick", true);
    const float th = ui.ease(id + "#h", active ? 8.f : 6.f, "quick");
    // The colours fade: muted (disabled) greys out, past boostFrom turns tertiary.
    const float on = ui.ease(id + "#on", s.enabled ? 1.f : 0.f, "fade");
    const float boost = ui.ease(id + "#boost", boostFrom < r.to && shown > boostPos + 1e-4f ? 1.f : 0.f, "fade");
    const Rgba base = mix(P.outline, P.primary, on), high = mix(P.outline, P.tertiary, on);

    const Box track{left, b.cy() - th / 2, availW, th};
    SkCanvas *c = ui.canvas();
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(track.sk(), th / 2, th / 2), true);
    fill(ui, track, th / 2, s.trackColor ? *s.trackColor : P.surfaceContainerHighest);
    const float solid = std::min(shown, preview), faint = std::max(shown, preview);
    if ((faint - solid) * track.w > 0.5f) fill(ui, {track.x, track.y, faint * track.w, th}, th / 2, fade(base, 0.28f));
    fill(ui, {track.x, track.y, std::min(solid, boostPos) * track.w, th}, th / 2, base);
    if (solid > boostPos) fill(ui, {track.x + boostPos * track.w, track.y, (solid - boostPos) * track.w, th}, 0, high);
    c->restore();
    if (boostFrom < r.to) fill(ui, {left + boostPos * (availW - kHandle) + kHandle / 2 - 1, b.cy() - (th + 8) / 2, 2, th + 8}, 1, P.outline);
    const float hs = ui.ease(id + "#hs", prs ? 1.2f : (hov ? 1.1f : 1.f), "quick");
    const float hx = left + shown * (availW - kHandle) + kHandle / 2;
    circle(ui, hx, b.cy(), kHandle / 2 * hs, mix(base, high, boost));
    SkPaint ring;
    ring.setAntiAlias(true);
    ring.setStyle(SkPaint::kStroke_Style);
    ring.setStrokeWidth(3 * hs);
    ring.setColor4f(sk(s.ringColor ? *s.ringColor : P.surfaceContainerLow));
    c->drawCircle(hx, b.cy(), (kHandle / 2 - 1.5f) * hs, ring);
    const auto originVal = trackSliderOrigin(ui, id, r, s.enabled, prs);
    if (!s.scaleMarks.empty() && r.to > r.from) {
        std::vector<float> ticks;
        for (float v : s.scaleMarks)
            if (v >= r.from - 1e-6f && v <= r.to + 1e-6f) ticks.push_back(v);
        std::sort(ticks.begin(), ticks.end());
        const float rowY = b.cy() + 10.f;
        const float selTol = std::max((r.to - r.from) * 0.005f, 1e-4f);
        float prevRight = -1e9f;
        for (float v : ticks) {
            const float atX = (v - r.from) / (r.to - r.from) * (availW - kHandle) + kHandle / 2;
            char vbuf[32];
            std::snprintf(vbuf, sizeof vbuf, "%g", double(v));
            const std::string t = std::string(vbuf) + s.scaleUnit;
            const Font f0{10, 400};
            const float tw0 = textWidth(ui, t, f0);
            const float lx0 = std::max(-kSliderPad, std::min(availW + kSliderPad - tw0, atX - tw0 / 2));
            if (lx0 < prevRight + 6.f) continue;
            prevRight = lx0 + tw0;
            const std::string tickId = id + "/tick/" + vbuf;
            const bool tickHov = s.enabled && ui.hit(tickId, {left + lx0 - 4.f, rowY - 2.f, tw0 + 8.f, 18.f}, 4.f, kClick);
            if (s.enabled && ui.pressed(tickId))
                if (Ui::Origin *o = ui.origin(id); o && o->set && !o->locked) o->locked = true;
            const float hovK = ui.ease(tickId + "#hov", tickHov ? 1.f : 0.f, "standard");
            const bool selected = std::fabs(r.value - v) <= selTol;
            const float selK = ui.ease(id + "/tick#sel" + t, selected ? 1.f : 0.f, "standard");
            const float emph = std::max(0.9f * hovK, selK);
            const Font f{10, emph > 0.5f ? 700 : 400};
            const float tw = textWidth(ui, t, f);
            const float lx = std::max(-kSliderPad, std::min(availW + kSliderPad - tw, atX - tw / 2));
            const float base = s.enabled ? (0.55f + 0.45f * emph) : 0.38f;
            const float alpha = base + (1.f - base) * hovK;
            if (hovK > 0.01f) {
                const float pw = tw0 + 10.f, ph = 16.f;
                fill(ui, {left + lx0 + tw0 / 2 - pw / 2, rowY - 1.f, pw, ph}, ph / 2, fade(P.primary, 0.10f * hovK));
            }
            text(ui, t, left + lx, rowY + 10.f, f, fade(emph > 0.5f ? P.primary : P.colorOnSurfaceVariant, alpha));
        }
    }
    // Drawn and registered after ticks so the origin marker always takes priority over overlapping ticks.
    if (originVal) {
        auto formatLevel = [&](float v) {
            char lbl[48];
            std::snprintf(lbl, sizeof lbl, "%g", double(v));
            return std::string(lbl) + s.scaleUnit;
        };
        drawSliderOrigin(ui, id, b, r, *originVal, th, formatLevel, s.ringColor);
    }
}

// ── LineEdit, SearchField ───────────────────────────────────────────────────────

namespace {
uint32_t g_keyChar = 0;
}
void setKeyChar(uint32_t codePoint) { g_keyChar = codePoint; }
uint32_t keyChar() { return g_keyChar; }

std::string keysymText(uint32_t sym) {
    uint32_t cp = 0;
    if (g_keyChar >= 0x20 && g_keyChar != 0x7f && g_keyChar <= 0x10ffff) cp = g_keyChar;
    else if ((sym >= 0x20 && sym <= 0x7e) || (sym >= 0xa0 && sym <= 0xff)) cp = sym;
    else if (sym >= 0x1000100 && sym <= 0x110ffff) cp = sym - 0x1000000;
    else return {};
    std::string s;
    if (cp < 0x80) s += char(cp);
    else if (cp < 0x800) s += char(0xC0 | cp >> 6), s += char(0x80 | (cp & 0x3F));
    else if (cp < 0x10000) s += char(0xE0 | cp >> 12), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F));
    else s += char(0xF0 | cp >> 18), s += char(0x80 | ((cp >> 12) & 0x3F)), s += char(0x80 | ((cp >> 6) & 0x3F)), s += char(0x80 | (cp & 0x3F));
    return s;
}

namespace {
size_t prevChar(const std::string &s, size_t i) {
    if (i == 0) return 0;
    --i;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    return i;
}
size_t nextChar(const std::string &s, size_t i) {
    if (i >= s.size()) return s.size();
    ++i;
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
}
}  // namespace

void LineEdit::set(const std::string &t, uint64_t now) {
    text = t;
    cursor = text.size();
    all = false;
    edited = now;
}

void LineEdit::insert(const std::string &u, uint64_t now) {
    if (all) text.clear(), cursor = 0, all = false;
    cursor = std::min(cursor, text.size());
    text.insert(cursor, u);
    cursor += u.size();
    edited = now;
}

bool LineEdit::key(uint32_t sym, uint32_t mods, uint64_t now) {
    constexpr uint32_t kBack = 0xff08, kDel = 0xffff, kLeft = 0xff51, kRightClick = 0xff53, kHome = 0xff50, kEnd = 0xff57;
    const bool ctrl = mods & MS_MOD_CTRL;
    cursor = std::min(cursor, text.size());
    if (ctrl && (sym == 'a' || sym == 'A')) {
        all = !text.empty();
        cursor = text.size();
    } else if (sym == kBack) {
        if (all) text.clear(), cursor = 0, all = false;
        else if (ctrl) {
            size_t i = cursor;
            while (i > 0 && text[i - 1] == ' ') --i;
            while (i > 0 && text[i - 1] != ' ') i = prevChar(text, i);
            text.erase(i, cursor - i);
            cursor = i;
        } else if (cursor > 0) {
            const size_t p = prevChar(text, cursor);
            text.erase(p, cursor - p);
            cursor = p;
        } else {
            return false;
        }
    } else if (sym == kDel) {
        if (all) text.clear(), cursor = 0, all = false;
        else if (cursor < text.size()) text.erase(cursor, nextChar(text, cursor) - cursor);
        else return false;
    } else if (sym == kLeft) {
        cursor = all ? 0 : prevChar(text, cursor), all = false;
    } else if (sym == kRightClick) {
        cursor = all ? text.size() : nextChar(text, cursor), all = false;
    } else if (sym == kHome) {
        cursor = 0, all = false;
    } else if (sym == kEnd) {
        cursor = text.size(), all = false;
    } else if (!(mods & (MS_MOD_CTRL | MS_MOD_ALT | MS_MOD_LOGO))) {
        const std::string t = keysymText(sym);
        if (t.empty()) return false;
        insert(t, now);
        return true;
    } else {
        return false;
    }
    edited = now;
    return true;
}

void searchField(Ui &ui, const std::string &id, Box b, const LineEdit &e, const SearchSpec &s) {
    const Palette &P = ui.pal();
    const float radius = s.onGlass ? b.h / 2 : ui.shapeRadius(b.h);
    // Hover darkens the outline (a field takes no state layer: it is for typing in).
    const bool hov = ui.hit(id, b, radius, kClick | kNoHover);
    if (ui.access()) ui.describe(id, b, accessOf(e, s.placeholder, s.focused, false));
    const float hv = ui.ease(id + "#hover", hov && !s.focused ? 1.f : 0.f, "quick");
    const Rgba rest = fade(P.colorOnSurface, P.dark ? 0.06f : 0.10f);
    if (s.onGlass && !s.focused) fill(ui, b, radius, fade(P.colorOnSurface, .07f + .05f * clamp01(hv)));
    else
        rect(ui, b, radius, P.dark ? P.surfaceContainerLow : P.surfaceContainerLowest, s.focused ? 2.f : 1.f,
             s.focused ? P.primary : mix(rest, fade(P.colorOnSurface, 0.87f), clamp01(hv)));
    float x = b.x + 12;
    glyph(ui, "search", x + 10, b.cy(), 20, P.colorOnSurfaceVariant);
    x += 20 + 8;
    float right = b.right() - 6;
    if (!e.text.empty()) {
        right -= 28;
        IconButtonSpec clear;
        clear.icon = "close";
        clear.size = 28;
        clear.radius = ui.shapeRadius(28);
        clear.tip = "Clear";
        iconButton(ui, id + "/clear", right, b.cy() - 14, clear);
        right -= 8;
    } else if (!s.hint.empty() && !s.focused && b.w >= 240) {
        const Font hf = type::labelSmall;
        const float hw = textWidth(ui, s.hint, hf) + 10, hh = lineHeight(ui, hf) + 4;
        right -= 4 + hw;
        const Box hb{right, b.cy() - hh / 2, hw, hh};
        rect(ui, hb, ui.shapeRadius(hh), transparent(), 1, P.outlineVariant);
        label(ui, s.hint, hb, hf, P.colorOnSurfaceVariant, Align::Center);
        right -= 8;
    }
    const Font f = type::bodyMedium;
    const Box tb{x, b.y, std::max(0.f, right - x), b.h};
    const float base = midBaseline(ui, f, b.y, b.h);
    SkCanvas *c = ui.canvas();
    c->save();
    c->clipRect(tb.inset(0, 2).sk());
    if (e.text.empty()) {
        text(ui, s.placeholder, tb.x, base, f, P.colorOnSurfaceVariant);
    } else {
        // Scrolled so the caret stays in view.
        const float caretX = textWidth(ui, e.text.substr(0, std::min(e.cursor, e.text.size())), f);
        const float shift = std::max(0.f, caretX - tb.w + 2);
        if (e.all) fill(ui, {tb.x - shift, b.cy() - 9, textWidth(ui, e.text, f), 18}, 2, fade(P.primary, 0.3f));
        text(ui, e.text, tb.x - shift, base, f, P.colorOnSurface);
    }
    if (s.focused && ((ui.now() - e.edited) / 500) % 2 == 0) {
        const float caretX = textWidth(ui, e.text.substr(0, std::min(e.cursor, e.text.size())), f);
        const float shift = std::max(0.f, caretX - tb.w + 2);
        fill(ui, {tb.x + caretX - shift, b.cy() - 9, 1, 18}, 0, P.colorOnSurface);
    }
    c->restore();
}

// ── TextField ───────────────────────────────────────────────────────────────────

namespace {
size_t codePoints(const std::string &s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}
}  // namespace

void textField(Ui &ui, const std::string &id, Box b, const LineEdit &e, const TextFieldSpec &s) {
    const Palette &P = ui.pal();
    constexpr Font f{15, 400};
    constexpr float kDot = 11, kRadius = 16;
    ui.hit(id, b, kRadius, kClick | kNoHover);
    // Shown or not, a password is told as dots.
    if (ui.access()) ui.describe(id, b, accessOf(e, s.placeholder, s.focused, s.password));
    fill(ui, b, kRadius, P.surfaceContainerLow);
    stroke(ui, b, kRadius, s.focused || s.error ? 2.f : 1.f, s.error ? P.errorColor : s.focused ? P.primary : P.outlineVariant);
    float x0 = b.x + 16;
    if (!s.icon.empty()) {
        glyph(ui, s.icon, x0 + 10, b.cy(), 20, P.colorOnSurfaceVariant);
        x0 += 20 + 8;
    }
    const bool canReveal = s.password && s.revealable && !s.reveal && !e.text.empty();
    const bool shown = !s.password || s.reveal || (canReveal && ui.pressed(id + "/reveal"));
    const float x1 = b.right() - 8 - (canReveal ? 28 : 0);
    const size_t cur = std::min(e.cursor, e.text.size());
    // The caret's x from the text's start, and the shift that keeps it in view.
    const float caretX = shown ? textWidth(ui, e.text.substr(0, cur), f) : float(codePoints(e.text.substr(0, cur))) * kDot;
    const float shift = std::max(0.f, caretX - (x1 - x0) + 4);
    {
        Ui::Scope clip(ui, {x0, b.y, std::max(0.f, x1 - x0), b.h});
        if (e.text.empty()) {
            label(ui, s.placeholder, {x0, b.y, x1 - x0, b.h}, f, P.colorOnSurfaceVariant);
        } else if (shown) {
            if (e.all) fill(ui, {x0 - shift, b.cy() - 10, textWidth(ui, e.text, f), 20}, 2, fade(P.primary, 0.3f));
            text(ui, e.text, x0 - shift, midBaseline(ui, f, b.y, b.h), f, P.colorOnSurface);
        } else {
            const size_t n = codePoints(e.text);
            if (e.all) fill(ui, {x0 - shift, b.cy() - 10, float(n) * kDot, 20}, 2, fade(P.primary, 0.3f));
            for (size_t i = 0; i < n; ++i) circle(ui, x0 - shift + 4 + float(i) * kDot, b.cy(), 3.5f, P.colorOnSurface);
        }
        if (s.focused && ((ui.now() - e.edited) / 500) % 2 == 0) fill(ui, {x0 - shift + caretX, b.cy() - 9, 1.5f, 18}, 0.75f, P.colorOnSurface);
    }
    if (canReveal) {
        const Box rb{b.right() - 8 - 28, b.cy() - 14, 28, 28};
        ui.hit(id + "/reveal", rb, 14, kClick | kNoHover);
        glyph(ui, ui.pressed(id + "/reveal") ? "visibility_off" : "visibility", rb.cx(), rb.cy(), 20, P.colorOnSurfaceVariant);
        describeButton(ui, id + "/reveal", rb, true, "Show the password");
    }
}

// ── SegmentedButton ─────────────────────────────────────────────────────────────

namespace {
float segmentW(Ui &ui, const Segment &sg, float padding) {
    float content = 0;
    if (!sg.icon.empty()) content += 18;
    if (!sg.label.empty()) content += (content > 0 ? space1 : 0) + textWidth(ui, sg.label, type::labelLarge);
    return std::max(48.f, content + 2 * padding);
}
}  // namespace

float segmentedWidth(Ui &ui, const std::vector<Segment> &opts, float padding) {
    float w = 0;
    for (const Segment &sg : opts) w += segmentW(ui, sg, padding);
    return w + 8;
}

float segmented(Ui &ui, const std::string &id, float x, float y, const std::vector<Segment> &opts, const std::string &value,
                bool zoomHover, float padding) {
    const Palette &P = ui.pal();
    const float w = segmentedWidth(ui, opts, padding), h = 36;
    const Style &st = ui.style();
    const Style::Colours row = Style::colours(st.segments, P), chosen = Style::colours(st.segment, P);
    const float R = st.corners.segmented.of(ui.windowRadius(), h);
    const float r = st.corners.segmented.kind == Style::Corner::Full ? (h - 8) / 2 : std::max(0.f, R - 4);
    fill(ui, {x, y, w, h}, R, row.ground);
    if (row.line.a > 0) stroke(ui, {x, y, w, h}, R, st.segments.width, row.line);
    if (row.edge.a > 0) lightEdge(ui, {x, y, w, h}, R, row.edge);
    int index = -1;
    std::vector<float> xs, ws;
    float sx = x + 4;
    for (size_t i = 0; i < opts.size(); ++i) {
        const float sw = segmentW(ui, opts[i], padding);
        xs.push_back(sx), ws.push_back(sw);
        if (opts[i].value == value) index = int(i);
        sx += sw;
    }
    if (index >= 0) {
        const float ix = ui.ease(id + "#ix", xs[size_t(index)], "standard"), iw = ui.ease(id + "#iw", ws[size_t(index)], "standard");
        fill(ui, {ix, y + 4, iw, h - 8}, r, chosen.ground);
        if (chosen.line.a > 0) stroke(ui, {ix, y + 4, iw, h - 8}, r, st.segment.width, chosen.line);
        if (chosen.edge.a > 0) lightEdge(ui, {ix, y + 4, iw, h - 8}, r, chosen.edge);
    }
    for (size_t i = 0; i < opts.size(); ++i) {
        const Segment &sg = opts[i];
        const bool sel = int(i) == index;
        const Style::Look &look = sel ? st.segment : st.segments;
        const Style::Colours &now = sel ? chosen : row;
        const Rgba fg = now.ink;
        const Box sb{xs[i], y + 4, ws[i], h - 8};
        const std::string sid = id + "/" + sg.value;
        Layer layer;
        layer.zoomHover = zoomHover;
        layer.hover = look.hover, layer.press = look.press;
        stateLayer(ui, sid, sb, r, now.wash, layer);
        ui.tip(sid, sg.tip);
        if (ui.access()) {
            Access a;
            a.role = Role::Radio;
            a.name = sg.label;
            a.states = kAccCheckable | accIf(sel, kAccChecked);
            ui.describe(sid, sb, std::move(a));
        }
        float content = 0;
        const float lw = sg.label.empty() ? 0.f : textWidth(ui, sg.label, type::labelLarge);
        if (!sg.icon.empty()) content += 18;
        if (!sg.label.empty()) content += (content > 0 ? space1 : 0) + lw;
        float cx = sb.cx() - content / 2;
        if (!sg.icon.empty()) {
            glyph(ui, sg.icon, cx + 9, sb.cy(), 18, now.glyph);
            cx += 18 + space1;
        }
        if (!sg.label.empty()) text(ui, sg.label, cx, midBaseline(ui, type::labelLarge, sb.y, sb.h), type::labelLarge, fg);
    }
    return w;
}

// ── SwapButton ──────────────────────────────────────────────────────────────────

namespace {
float faceWidth(Ui &ui, const std::string &icon, const std::string &text) {
    return (icon.empty() ? 0.f : 18 + space2) + textWidth(ui, text, type::labelMedium);
}
}  // namespace

float swapWidth(Ui &ui, const SwapSpec &s) {
    if (!s.texts.empty()) {
        float widest = 0;
        for (const std::string &t : s.texts) widest = std::max(widest, textWidth(ui, t, type::labelMedium));
        return widest + 18 + space2 + 2 * space4;
    }
    return faceWidth(ui, s.icon, s.text) + 2 * space4;
}

float swapButton(Ui &ui, const std::string &id, float x, float y, const SwapSpec &s) {
    const Palette &P = ui.pal();
    const float w = swapWidth(ui, s), h = 32;
    const Box b{x, y, w, h};
    const float fe = ui.ease(id + "#filled", s.filled ? 1.f : 0.f, "fade");
    const float te = ui.ease(id + "#tonal", s.tonal ? 1.f : 0.f, "fade");
    const Style &st = ui.style();
    const Style::Colours plain = Style::colours(st.pill[Style::PillText], P), tonal = Style::colours(st.pill[Style::PillTonal], P),
                         full = Style::colours(st.pill[Style::PillFilled], P);
    const Rgba content = mix(mix(plain.ink, tonal.ink, te), full.ink, fe);
    const Rgba color = mix(mix(plain.ground, tonal.ground, te), full.ground, fe);
    const float radius = st.corners.button.of(ui.windowRadius(), h);
    const Lift lift(ui, id, b, true);
    // Faces A and B: s[0], s[1] their "icon\ntext"; f[0], f[1] amounts' targets; i[0] onA; f[2], f[3] sides.
    Ui::Memo &m = ui.memo(id + "#faces");
    const std::string want = s.icon + "\n" + s.text;
    if (!m.init) {
        m.init = true;
        m.s[0] = want, m.i[0] = 1;
        m.f[0] = 1, m.f[1] = 0, m.f[2] = 1, m.f[3] = 1;
        ui.snap(id + "#a", 1), ui.snap(id + "#b", 0);
    }
    const int front = m.i[0] ? 0 : 1;
    if (m.s[front] != want) {
        const int next = 1 - front;
        m.s[next] = want;
        // The new face comes in from the side the view goes toward, the old one leaves the other way.
        m.f[2 + next] = s.forward ? 1.f : -1.f;
        ui.snap(id + (next == 0 ? "#a" : "#b"), 0);
        m.f[next] = 1;
        m.f[front] = 0;
        m.f[2 + front] = s.forward ? -1.f : 1.f;
        m.i[0] = next == 0;
    }
    fill(ui, b, radius, color);
    if (const Rgba edge = mix(mix(plain.edge, tonal.edge, te), full.edge, fe); edge.a > 0) lightEdge(ui, b, radius, edge);
    if (s.outlined) stroke(ui, b, radius, st.pill[Style::PillOutlined].width, st.pill[Style::PillOutlined].line.of(P));
    Layer layer;
    layer.zoomHover = s.zoomHover;
    stateLayer(ui, id, b, radius, content, layer);
    SkCanvas *c = ui.canvas();
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(b.sk(), radius, radius), true);
    for (int k = 0; k < 2; ++k) {
        const float amount = ui.ease(id + (k == 0 ? "#a" : "#b"), m.f[k], "standard", true);
        if (amount <= 0.001f) continue;
        const size_t nl = m.s[k].find('\n');
        const std::string icon = m.s[k].substr(0, nl), txt = nl == std::string::npos ? "" : m.s[k].substr(nl + 1);
        const float fw = faceWidth(ui, icon, txt);
        float fx = x + (w - fw) / 2 + (1 - maxf(amount, 0)) * m.f[2 + k] * 14;
        const Rgba ink = fade(content, std::min(1.f, maxf(amount, 0)));
        if (!icon.empty()) {
            glyph(ui, icon, fx + 9, b.cy(), 18, ink);
            fx += 18 + space2;
        }
        text(ui, txt, fx, midBaseline(ui, type::labelMedium, y, h), type::labelMedium, ink);
    }
    c->restore();
    describeButton(ui, id, b, true, s.text);
    return w;
}

// ── ListRow ─────────────────────────────────────────────────────────────────────

Box listRow(Ui &ui, const std::string &id, Box b, const ListRowSpec &s) {
    const Palette &P = ui.pal();
    float cfAmount = s.checked ? 1.f : 0.f;
    const Style::Colours picked = Style::colours(ui.style().row, P);
    const Rgba chosen = s.quiet ? quietSelection(P) : picked.ground;
    if (s.centerFill) {
        cfAmount = centerFill(ui, id + "#cf", b, s.checked, chosen, s.radius, {.itemKey = s.itemKey});
    } else {
        fill(ui, b, s.radius, s.checked ? chosen : transparent());
    }
    if (picked.edge.a > 0 && !s.quiet && cfAmount > 0.002f) lightEdge(ui, b, s.radius, fade(picked.edge, clamp01(cfAmount)));
    const Rgba normalContent = s.destructive ? P.errorColor : P.colorOnSurface;
    const Rgba checkedContent = s.destructive ? P.errorColor : s.quiet ? P.colorOnSurface : picked.ink;
    const Rgba content = mix(normalContent, checkedContent, std::clamp(cfAmount, 0.f, 1.f));
    // ListRow draws its hover ripple itself (in the row's own radius) and
    // lets the StateLayer do press and selection.
    const bool hov = s.enabled && ui.over(id);
    hoverRipple(ui, id + "#zw", b, s.radius, content, !s.followsSelection && s.zoomHover && s.enabled && hov);
    Layer layer;
    layer.selected = s.selected;
    layer.hoverVisible = !s.followsSelection && !s.zoomHover;
    layer.enabled = s.enabled;
    layer.flags = s.flags;
    stateLayer(ui, id, b, s.radius, content, layer);

    if (ui.access()) {
        Access a;
        a.role = Role::ListItem;
        a.name = s.text;
        a.states = accIf(!s.enabled, kAccDisabled) | accIf(s.selected || s.checked, kAccSelectable | kAccSelected);
        ui.describe(id, b, std::move(a));
    }
    Opacity op(ui, b, s.enabled ? 1.f : disabledContent);
    const bool rtl = isRtl();
    const float dirStart = rtl ? -1.f : 1.f;
    const float dirEnd = rtl ? 1.f : -1.f;
    float startX = rtl ? b.right() - s.leftPadding : b.x + s.leftPadding;
    float endX = rtl ? b.x + space3 : b.right() - space3;
    auto place = [](float &edge, float dir, float w) {
        const float x0 = dir > 0.f ? edge : edge - w;
        edge += dir * w;
        return x0;
    };
    Box slot{endX, b.y, 0, b.h};
    if (s.trailingWidth > 0) {
        slot = {place(endX, dirEnd, s.trailingWidth), b.y, s.trailingWidth, b.h};
        endX += dirEnd * space3;
    }
    if (!s.trailingIcon.empty()) {
        const float ix = place(endX, dirEnd, 20.f);
        glyph(ui, s.trailingIcon, ix + 10.f, b.cy(), 20, P.colorOnSurfaceVariant);
        endX += dirEnd * space3;
    }
    if (!s.trailingText.empty()) {
        const float ttw = textWidth(ui, s.trailingText, type::labelMedium);
        const float tx = place(endX, dirEnd, ttw);
        text(ui, s.trailingText, tx, midBaseline(ui, type::labelMedium, b.y, b.h), type::labelMedium, P.colorOnSurfaceVariant);
        endX += dirEnd * space3;
    }
    if (s.image) {
        const float lx = place(startX, dirStart, 20.f);
        ui.canvas()->drawImageRect(s.image, SkRect::MakeXYWH(lx, b.cy() - 10, 20, 20), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
        startX += dirStart * space3;
    } else if (s.ownIcon) {
        place(startX, dirStart, 20.f);
        startX += dirStart * space3;
    } else if (!s.icon.empty()) {
        const Rgba normalIcon = s.destructive ? P.errorColor : P.colorOnSurfaceVariant;
        const Rgba checkedIcon = s.destructive ? P.errorColor : s.quiet ? P.primary : P.colorOnSecondaryContainer;
        const Rgba iconColor = mix(normalIcon, checkedIcon, std::clamp(cfAmount, 0.f, 1.f));
        const float lx = place(startX, dirStart, 20.f);
        glyph(ui, s.icon, lx + 10.f, b.cy(), 20, iconColor);
        startX += dirStart * space3;
    }
    const float x = rtl ? endX : startX;
    const float tw = std::max(0.f, (rtl ? startX : endX) - x);
    if (s.supportingText.empty()) {
        label(ui, s.text, {x, b.y, tw, b.h}, type::bodyMedium, content, Align::Start);
    } else {
        const float l1 = lineHeight(ui, type::bodyMedium), l2 = lineHeight(ui, type::bodySmall);
        const float top = b.y + (b.h - l1 - l2) / 2;
        label(ui, s.text, {x, top, tw, l1}, type::bodyMedium, content, Align::Start);
        label(ui, s.supportingText, {x, top + l1, tw, l2}, type::bodySmall, P.colorOnSurfaceVariant, Align::Start);
    }
    return slot;
}

// ── CenterFill ──────────────────────────────────────────────────────────────────

float centerFill(Ui &ui, const std::string &id, Box b, bool isOn, Rgba color, float radius, const CenterFillSpec &s) {
    Ui::Memo &m = ui.memo(id + "#cf");
    const float target = isOn ? 1.f : 0.f;
    if (!m.init || !s.animated || m.s[0] != s.itemKey) {
        m.init = true;
        m.s[0] = s.itemKey;
        m.i[0] = isOn ? 1 : 0;
        m.i[1] = 0;
        m.f[0] = b.cx();
        m.f[1] = b.cy();
        ui.snap(id + "#amount", target);
        ui.snap(id + "#prog", 1.f);
    }
    const float amount = ui.ease(id + "#amount", target, "standard", true);

    if (s.minScale > 0.f) {
        if (amount > 0.001f) {
            const float k = s.minScale + (1.f - s.minScale) * maxf(amount, 0.f);
            const Box f = b.scaled(k);
            const float r = std::min(radius, std::min(f.w, f.h) / 2.f);
            fill(ui, f, r, s.fade ? fade(color, clamp01(amount)) : color);
            if (s.strokeWidth > 0.f && s.strokeColor.a > 0.f) {
                stroke(ui, f, r, s.strokeWidth, s.fade ? fade(s.strokeColor, clamp01(amount)) : s.strokeColor);
            }
        }
        return amount;
    }

    const Style::Select &fx = ui.style().select;
    if (fx.effect != Style::Select::Ripple) {
        m.i[0] = isOn ? 1 : 0, m.i[1] = 0;
        const float a = fx.effect == Style::Select::None ? target : clamp01(ui.ease(id + "#fade", target, fx.curve.c_str(), true, fx.time));
        if (a > 0.002f) {
            const float r = std::max(0.f, std::min(radius, std::min(b.w, b.h) / 2.f));
            fill(ui, b, r, fade(color, a));
            if (s.strokeWidth > 0.f && s.strokeColor.a > 0.f) stroke(ui, b, r, s.strokeWidth, fade(s.strokeColor, a));
        }
        return fx.effect == Style::Select::None ? target : a;
    }
    const bool clicked = fx.from == Style::Hover::Pointer;
    if (isOn && m.i[0] == 0) {
        m.i[0] = 1;
        m.i[1] = 1;
        SkPoint clickPt;
        if (clicked && ui.lastClickIn(b, &clickPt)) {
            m.f[0] = std::clamp(clickPt.fX, b.x, b.right());
            m.f[1] = std::clamp(clickPt.fY, b.y, b.bottom());
        } else {
            m.f[0] = b.cx();
            m.f[1] = b.cy();
        }
        ui.snap(id + "#prog", 0.f);
    } else if (!isOn && m.i[0] == 1) {
        m.i[0] = 0;
        m.i[1] = 2;
        SkPoint clickPt;
        if (clicked && ui.lastClickIn(b, &clickPt)) {
            m.f[0] = std::clamp(clickPt.fX, b.x, b.right());
            m.f[1] = std::clamp(clickPt.fY, b.y, b.bottom());
        } else {
            m.f[0] = b.cx();
            m.f[1] = b.cy();
        }
        ui.snap(id + "#prog", 0.f);
    }

    const float prog = m.i[1] != 0 ? ui.ease(id + "#prog", 1.f, fx.curve.c_str(), true, fx.time) : 1.f;
    if (m.i[1] != 0 && prog >= 0.999f) m.i[1] = 0;

    const float r = std::max(0.f, std::min(radius, std::min(b.w, b.h) / 2.f));
    if (m.i[1] == 1) {
        const float fillR = maxDistToCorners(b, m.f[0], m.f[1]) * maxf(prog, 0.f);
        const Rgba fc = s.fade ? fade(color, clamp01(prog)) : color;
        drawClippedCircle(ui, b, r, m.f[0], m.f[1], fillR, fc);
        if (s.strokeWidth > 0.f && s.strokeColor.a > 0.f) {
            stroke(ui, b, r, s.strokeWidth, s.fade ? fade(s.strokeColor, clamp01(prog)) : s.strokeColor);
        }
    } else if (m.i[1] == 2) {
        const float holeR = maxDistToCorners(b, m.f[0], m.f[1]) * maxf(prog, 0.f);
        const Rgba fc = s.fade ? fade(color, clamp01(1.f - prog)) : color;
        drawClippedWithHole(ui, b, r, 0, 0, -1.f, m.f[0], m.f[1], holeR, fc);
        if (s.strokeWidth > 0.f && s.strokeColor.a > 0.f) {
            stroke(ui, b, r, s.strokeWidth, s.fade ? fade(s.strokeColor, clamp01(1.f - prog)) : s.strokeColor);
        }
    } else if (isOn) {
        fill(ui, b, r, color);
        if (s.strokeWidth > 0.f && s.strokeColor.a > 0.f) {
            stroke(ui, b, r, s.strokeWidth, s.strokeColor);
        }
    }
    return amount;
}

void treeBranch(Ui &ui, const TreeBranchSpec &s, const std::vector<TreeBranchChild> &children) {
    if (children.empty() || s.opacity <= 0.001f) return;
    float lastCy = -1.f;
    for (const auto &ch : children) {
        if (ch.opacity > 0.001f) lastCy = ch.cy;
    }
    if (lastCy <= s.trunkTop) return;

    const Palette &P = ui.pal();
    const Rgba lineCol = s.color.value_or(mix(P.outlineVariant, P.colorOnSurfaceVariant, 0.25f));
    const float r = std::min(s.radius, std::max(0.f, s.endX - s.trunkX));

    SkPaint lp;
    lp.setAntiAlias(true);
    lp.setStyle(SkPaint::kStroke_Style);
    lp.setStrokeWidth(s.strokeWidth);
    lp.setStrokeCap(SkPaint::kRound_Cap);
    lp.setStrokeJoin(SkPaint::kRound_Join);
    lp.setColor4f(sk(fade(lineCol, s.opacity)));

    const float trunkEnd = std::max(s.trunkTop, lastCy - r);
    ui.canvas()->drawLine(s.trunkX, s.trunkTop, s.trunkX, trunkEnd, lp);

    for (const auto &ch : children) {
        if (ch.opacity <= 0.001f) continue;
        const float chEndX = ch.endX.value_or(s.endX);
        const float chR = std::min(r, std::max(0.f, chEndX - s.trunkX));
        lp.setColor4f(sk(fade(lineCol, s.opacity * ch.opacity)));
        SkPathBuilder pb;
        pb.moveTo(s.trunkX, std::max(s.trunkTop, ch.cy - chR));
        pb.quadTo(s.trunkX, ch.cy, s.trunkX + chR, ch.cy);
        if (chEndX > s.trunkX + chR) pb.lineTo(chEndX, ch.cy);
        ui.canvas()->drawPath(pb.detach(), lp);
    }
}

// ── ScrollBar ───────────────────────────────────────────────────────────────────

void scrollBar(Ui &ui, const std::string &id, Box b, const ScrollBarSpec &s) {
    if (s.viewport <= 0.f || s.content <= s.viewport || b.w <= 0.f || b.h <= 0.f) return;
    const Palette &P = ui.pal();
    const float maxOff = s.content - s.viewport;
    const float off = std::clamp(s.offset, 0.f, maxOff);
    const float trackLen = s.horizontal ? b.w : b.h;
    const float minThumb = std::min(trackLen, 24.f);
    const float thumbLen = std::clamp(trackLen * (s.viewport / s.content), minThumb, trackLen);
    const float travel = std::max(0.f, trackLen - thumbLen);
    const float pos = maxOff > 0.f ? (off / maxOff) * travel : 0.f;

    const float hitR = (s.horizontal ? b.h : b.w) * 0.5f;
    const bool hov = s.enabled && ui.hit(id, b, hitR, kClick | kDrag | kNoHover | kGrab);
    if (ui.access()) {
        Access a;
        a.role = Role::ScrollBar;
        a.name = s.horizontal ? "Scroll sideways" : "Scroll";
        a.states = accIf(!s.enabled, kAccDisabled);
        // Its press goes by the thumb: whoever owns it answers a new value (never a press).
        a.range = {0, maxOff, s.viewport * 0.8f, off, 0, !s.horizontal};
        ui.describe(id, b, std::move(a));
    }
    const bool prs = s.enabled && ui.pressed(id);
    const float active = ui.ease(id + "#active", prs ? 1.f : hov ? 0.5f : 0.f, "quick");

    if (active > 0.01f) {
        fill(ui, b, hitR, fade(P.colorOnSurface, 0.06f * active));
    }

    const float pad = s.horizontal ? std::max(0.f, (b.h - (prs || hov ? 6.f : 4.f)) * 0.5f)
                                   : std::max(0.f, (b.w - (prs || hov ? 6.f : 4.f)) * 0.5f);
    const Box thumb = s.horizontal
        ? Box{b.x + pos, b.y + pad, thumbLen, std::max(2.f, b.h - 2.f * pad)}
        : Box{b.x + pad, b.y + pos, std::max(2.f, b.w - 2.f * pad), thumbLen};
    const float tr = (s.horizontal ? thumb.h : thumb.w) * 0.5f;
    const float alpha = prs ? 0.72f : hov ? 0.55f : 0.34f;
    fill(ui, thumb, tr, fade(P.colorOnSurfaceVariant, s.enabled ? alpha : alpha * disabledContent));
}

}  // namespace stillwater::ui::kit
