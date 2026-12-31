#include "app.hpp"
#include "ui/kit/window_chrome.hpp"
#include "util/qsettings_ini.hpp"
#include "util/window_buttons.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace settings {
using namespace kit;
using stillwater::svc::monoMs;
namespace winbtn = stillwater::winbuttons;

namespace {

std::string fmtTwoDec(float v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%.2f", double(v) / 100.0);
    return buf;
}

std::string fmtPctOff(float v) {
    const int iv = int(std::lround(v));
    return iv <= 0 ? "Off" : (std::to_string(iv) + "%");
}

void drawDivider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + 16, y, w - 32, 1}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

struct WinSliderSpec {
    std::string id;
    std::string title;
    std::string subtitle;
    SliderRange range;
    std::string scaleUnit;
    float scaleStep = 0;
    std::function<std::string(float)> scaleText;
    std::string valueText;
    bool enabled = true;
};

float measureWinSlider(const WinSliderSpec &s) { return s.subtitle.empty() ? 86.f : 102.f; }

void drawWinSlider(Ui &ui, float x, float &y, float w, const WinSliderSpec &s) {
    const auto &P = ui.pal();
    const float h = measureWinSlider(s);
    const float pad = 16.f;
    const PillSpec vp{.text = s.valueText, .compact = true, .enabled = false, .flags = 0};
    const float vw = pillWidth(ui, vp);
    const float rightX = x + w - pad - vw;

    rect(ui, {rightX, y + 12, vw, 24}, 12, s.enabled ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
    label(ui, s.valueText, {rightX, y + 12, vw, 24}, type::labelSmall,
          s.enabled ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);

    const float titleW = std::max(80.f, rightX - (x + pad) - 8.f);
    label(ui, s.title, {x + pad, y + 12, titleW, 22}, type::titleSmall,
          s.enabled ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
    if (!s.subtitle.empty()) {
        label(ui, s.subtitle, {x + pad, y + 32, titleW, 18}, type::bodySmall,
              s.enabled ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
    }

    const float trackTop = y + (s.subtitle.empty() ? 36.f : 52.f);
    seekBar(ui, "win/slider/" + s.id, {x + pad, trackTop, std::max(120.f, w - 2.f * pad), 26.f}, {
        .range = s.range,
        .scaleUnit = s.scaleUnit,
        .scaleStep = s.scaleStep,
        .scaleShown = true,
        .scaleAlways = true,
        .scaleText = s.scaleText,
        .enabled = s.enabled,
    });
    y += h;
}

void drawWinSwitch(Ui &ui, const std::string &id, const std::string &title, const std::string &subtitle,
                   const std::string &icon, bool checked, bool enabled, float x, float &y, float w) {
    const ListRowSpec spec{
        .icon = icon,
        .text = title,
        .supportingText = subtitle,
        .enabled = enabled,
        .trailingWidth = kSwitchW,
        .flags = enabled ? kClick : 0u,
    };
    const float h = listRowHeight(spec) + 8.f;
    const Box slot = listRow(ui, id, {x + 4, y + 4, w - 8, h - 8}, spec);
    toggleSwitch(ui, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, checked, enabled, false);
    y += h;
}

void drawBloomModeTabs(Ui &ui, float x, float y, float w, float h, bool tabDark, bool previewing) {
    const auto &P = ui.pal();
    struct Tab { bool dark; const char *id; const char *label; const char *icon; };
    static constexpr Tab kTabs[] = {
        {false, "light", "Light mode", "light_mode"},
        {true, "dark", "Dark mode", "dark_mode"},
    };
    const float tabW = w / 2.f;
    const int selIdx = tabDark ? 1 : 0;
    const float indX = ui.ease("win/bloomTab#x", x + float(selIdx) * tabW + 24.f, "standard", true);
    const float indW = std::max(48.f, tabW - 48.f);

    for (int i = 0; i < 2; ++i) {
        const Box tb{x + float(i) * tabW, y, tabW, h};
        const std::string hid = std::string("win/bloomTab/") + kTabs[i].id;
        const bool sel = i == selIdx;
        stateLayer(ui, hid, tb, radiusSm, P.colorOnSurface, {.zoomHover = true});
        const auto fg = sel ? P.primary : P.colorOnSurfaceVariant;
        std::string txt = kTabs[i].label;
        if (sel && previewing) txt += " · preview";
        const Font f = sel ? type::titleSmall : type::bodyMedium;
        const float tw = textWidth(ui, txt, f);
        const float sx = tb.cx() - (18.f + 6.f + tw) / 2.f;
        glyph(ui, kTabs[i].icon, sx + 9.f, tb.cy(), 18, fg, sel ? 1.f : 0.f);
        text(ui, txt, sx + 24.f, midBaseline(ui, f, tb.y, tb.h), f, fg);
    }
    fill(ui, {indX, y + h - 3.f, indW, 3.f}, 1.5f, P.primary);
}

}  // namespace

SliderRange App::winSliderRange(const std::string &k) const {
    if (k == "radius") return {0.f, 32.f, 1.f, float(appearCfg_.frameRadiusPx)};
    if (k == "winH") return {10.f, 100.f, 5.f, float(appearCfg_.windowHeightPct)};
    if (k == "popH") return {10.f, 300.f, 5.f, float(appearCfg_.popoutHeightPct)};
    if (k == "ambient") return {0.f, 100.f, 5.f, float(appearCfg_.ambientPct)};
    if (k == "bloomStr") return {0.f, 300.f, 5.f, float(bloomTabDark_ ? appearCfg_.bloomStrengthDarkPct : appearCfg_.bloomStrengthLightPct)};
    if (k == "bloomBack") return {0.f, 500.f, 10.f, float(bloomTabDark_ ? appearCfg_.bloomBackDarkPct : appearCfg_.bloomBackLightPct)};
    if (k == "bloomReflect") return {0.f, 300.f, 5.f, float(bloomTabDark_ ? appearCfg_.bloomReflectDarkPct : appearCfg_.bloomReflectLightPct)};
    if (k == "bloomSize") return {1.f, 16.f, 1.f, float(appearCfg_.bloomSizePx)};
    if (k == "bloomTail") return {0.f, 100.f, 5.f, float(appearCfg_.bloomTailPct)};
    if (k == "blurRad") return {1.f, 20.f, 1.f, float(appearCfg_.blurRadius)};
    if (k == "blurTone") return {0.f, 100.f, 5.f, float(appearCfg_.blurTonePct)};
    if (k == "lensBand") return {0.f, 64.f, 1.f, float(appearCfg_.lensBandPx)};
    if (k == "lensBend") return {0.f, 40.f, 1.f, float(appearCfg_.lensBendPx)};
    if (k == "lensCurve") return {10.f, 80.f, 1.f, float(appearCfg_.lensCurveTenths)};
    if (k.rfind("rOp_", 0) == 0) {
        const size_t idx = size_t(std::atoi(k.c_str() + 4));
        return {10.f, 100.f, 5.f, idx < appearCfg_.windowRules.size() ? float(appearCfg_.windowRules[idx].opacity) : 100.f};
    }
    if (k.rfind("rEdge_", 0) == 0) {
        const size_t idx = size_t(std::atoi(k.c_str() + 6));
        return {0.f, 8.f, 1.f, idx < appearCfg_.windowRules.size() ? float(appearCfg_.windowRules[idx].edge) : 0.f};
    }
    return {0.f, 100.f, 1.f, 0.f};
}

void App::updateWinSliderDraft(const std::string &k, float value) {
    const int iv = int(std::lround(value));
    if (k == "radius") appearCfg_.frameRadiusPx = std::clamp(iv, 0, 32);
    else if (k == "winH") appearCfg_.windowHeightPct = std::clamp(iv, 10, 100);
    else if (k == "popH") appearCfg_.popoutHeightPct = std::clamp(iv, 10, 300);
    else if (k == "ambient") appearCfg_.ambientPct = std::clamp(iv, 0, 100);
    else if (k == "bloomStr") (bloomTabDark_ ? appearCfg_.bloomStrengthDarkPct : appearCfg_.bloomStrengthLightPct) = std::clamp(iv, 0, 300);
    else if (k == "bloomBack") (bloomTabDark_ ? appearCfg_.bloomBackDarkPct : appearCfg_.bloomBackLightPct) = std::clamp(iv, 0, 500);
    else if (k == "bloomReflect") (bloomTabDark_ ? appearCfg_.bloomReflectDarkPct : appearCfg_.bloomReflectLightPct) = std::clamp(iv, 0, 300);
    else if (k == "bloomSize") appearCfg_.bloomSizePx = std::clamp(iv, 1, 16);
    else if (k == "bloomTail") appearCfg_.bloomTailPct = std::clamp(iv, 0, 100);
    else if (k == "blurRad") appearCfg_.blurRadius = std::clamp(iv, 1, 20);
    else if (k == "blurTone") appearCfg_.blurTonePct = std::clamp(iv, 0, 100);
    else if (k == "lensBand") appearCfg_.lensBandPx = std::clamp(iv, 0, 64);
    else if (k == "lensBend") appearCfg_.lensBendPx = std::clamp(iv, 0, 40);
    else if (k == "lensCurve") appearCfg_.lensCurveTenths = std::clamp(iv, 10, 80);
    else if (k.rfind("rOp_", 0) == 0) {
        const size_t idx = size_t(std::atoi(k.c_str() + 4));
        if (idx < appearCfg_.windowRules.size()) appearCfg_.windowRules[idx].opacity = std::clamp(iv, 10, 100);
    } else if (k.rfind("rEdge_", 0) == 0) {
        const size_t idx = size_t(std::atoi(k.c_str() + 6));
        if (idx < appearCfg_.windowRules.size()) appearCfg_.windowRules[idx].edge = std::clamp(iv, 0, 8);
    }
}

void App::pushWindowsToCompositor() {
    if (readOnly_) return;
    const auto scheme = resolvedAppearanceScheme(appearCfg_, appearCfg_.isDarkMode);
    const std::string focusHex = scheme.contains("primary") ? scheme.at("primary") : appearCfg_.seedColor;
    const std::string unfocusHex = scheme.contains("outlineVariant") ? scheme.at("outlineVariant") : "#505050";
    wl_.pushWindowFrame(1u, uint32_t(std::clamp(appearCfg_.frameRadiusPx, 0, 32)),
                        argbFromHex(focusHex), argbFromHex(unfocusHex, 0xFF505050u));

    const int effPop = std::max(appearCfg_.windowHeightPct, appearCfg_.popoutHeightPct);
    wl_.pushShadowHeights(uint32_t(appearCfg_.windowHeightPct), uint32_t(effPop),
                          uint32_t(appearCfg_.windowReceiverPct), uint32_t(appearCfg_.ambientPct));

    const int str = appearCfg_.isDarkMode ? appearCfg_.bloomStrengthDarkPct : appearCfg_.bloomStrengthLightPct;
    const int back = appearCfg_.isDarkMode ? appearCfg_.bloomBackDarkPct : appearCfg_.bloomBackLightPct;
    const int reflect = appearCfg_.isDarkMode ? appearCfg_.bloomReflectDarkPct : appearCfg_.bloomReflectLightPct;
    wl_.pushEdgeBloom(uint32_t(str), uint32_t(appearCfg_.bloomSizePx), uint32_t(appearCfg_.bloomTailPct),
                      uint32_t(back), appearCfg_.bloomShadows, uint32_t(reflect), appearCfg_.bloomAllSides);

    const auto tone = blurToneMille(appearCfg_.isDarkMode, appearCfg_.blurTonePct);
    wl_.pushBlur(appearCfg_.blurWindows, appearCfg_.blurPopouts, appearCfg_.blurDock,
                 uint32_t(appearCfg_.blurRadius), uint32_t(appearCfg_.blurPasses),
                 tone[0], tone[1], tone[2], uint32_t(std::clamp(appearCfg_.rimBoostPct, 0, 100) * 10));

    std::vector<wl::RulePush> rp;
    rp.reserve(appearCfg_.windowRules.size());
    for (const auto &r : appearCfg_.windowRules) rp.push_back({r.appId, r.blur, r.opacity, r.edge, r.appBlur});
    wl_.pushWindowRules(rp);
    pushLens(false);
}

void App::pushLens(bool force) {
    if (readOnly_) return;
    const int now[4] = {appearCfg_.lensBandPx, appearCfg_.lensBendPx, appearCfg_.lensCurveTenths, appearCfg_.lensRgbSplit ? 1 : 0};
    if (std::equal(now, now + 4, lensSent_)) return;
    const int64_t t = monoMs();
    if (!force && t - lensSentMs_ < 60) return;
    std::copy(now, now + 4, lensSent_);
    lensSentMs_ = t;
    applyGlassLens(now[0], now[1], now[2], now[3] != 0);
}

void App::commitWinSlider(const std::string &k, float value) {
    updateWinSliderDraft(k, value);
    saveAppearanceNow(false, false);
    pushWindowsToCompositor();
    pushLens(true);
}

void App::restoreBloomPreviewIfNeeded() {
    if (!bloomPreviewActive_) return;
    bloomPreviewActive_ = false;
    if (!readOnly_ && appearCfg_.isDarkMode != bloomSavedDark_) {
        appearCfg_.isDarkMode = bloomSavedDark_;
        colorEditDark_ = bloomSavedDark_;
        bloomTabDark_ = bloomSavedDark_;
        saveAppearanceNow(true, false);
        pushWindowsToCompositor();
    } else {
        bloomTabDark_ = appearCfg_.isDarkMode;
    }
}

// ── Window buttons ── (util/window_buttons.hpp; settingsd keeps GNOME's and KDE's setting the same)

void App::setWindowButtons(const winbtn::Layout &l) {
    if (l == theme_.windowButtons) return;
    theme_.windowButtons = l;  // here at once; the other windows see the file change
    if (!stillwater::qs::setRaw(stillwater::qs::shellConfPath(), "WindowButtons", "layout", "\"" + winbtn::text(l) + "\""))
        notify({Notice::Error, "Could not save TelemetryService.conf"});
    dirty_ = true;
}

bool App::windowButtonsEvent(const Event &e) {
    winbtn::Layout l = theme_.windowButtons;
    std::string tail;
    if (e.under("win/btnside/", &tail)) l.toSide(tail == "left");
    else if (e.under("win/btnshow/", &tail)) {
        const auto b = tail.rfind("maximize", 0) == 0 ? winbtn::Button::Maximize : winbtn::Button::Minimize;
        l.has(b) ? l.remove(b) : l.add(b);
    } else if (e.under("win/btn/")) {
        if (!winBtnDraft_) return true;
        l = *std::exchange(winBtnDraft_, std::nullopt);
    } else return false;
    setWindowButtons(l);
    return true;
}

void App::windowButtonsCard(float x, float &y, float w) {
    using winbtn::Button;
    const auto &p = ui_.pal();
    static constexpr struct { Button b; const char *id, *icon, *name; } kinds[] = {
        {Button::Minimize, "minimize", "remove", "Minimize"}, {Button::Maximize, "maximize", "crop_square", "Maximize"}, {Button::Close, "close", "close", "Close"}};
    const winbtn::Layout now = theme_.windowButtons;
    section("buttons", "Window buttons", x, y, w);

    // A window's titlebar, its buttons to be dragged along it and from one end to the other.
    constexpr float prevH = 128.f, rowH = 64.f;
    const auto [btnW, step] = kit::windowButtonPlaces(ui_.style());
    const float top = y;
    card({x, y, w, prevH + rowH + 2 * 64.f});
    {
        const float ww = std::min(440.f, w - 48.f);
        const Box area{x, y, w, prevH}, win{x + (w - ww) / 2, y + 30.f, ww, prevH - 30.f + 24.f};
        Ui::Scope clip(ui_, area);
        rect(ui_, win, 14.f, p.windowBody, 1.f, fade(p.colorOnSurface, .14f));
        {
            Ui::Scope head(ui_, {win.x + 1, win.y + 1, win.w - 2, kit::kBarH});
            rect(ui_, {win.x + 1, win.y + 1, win.w - 2, win.h}, 13.f, kit::barMaterial(ui_, true, 1));
        }
        fill(ui_, {win.x + 1, win.y + kit::kBarH, win.w - 2, win.h - kit::kBarH}, 0, p.windowBody);
        fill(ui_, {win.x + 1, win.y + kit::kBarH, win.w - 2, 1}, 0, kit::barSeam(ui_, .6f));
        label(ui_, "Window", {win.x, win.y, win.w, kit::kBarH}, type::titleSmall, p.colorOnSurfaceVariant, Align::Center);

        const float cy = win.y + kit::kBarH / 2;
        // Where the one in the hand would go: by the middles of those that stay.
        winBtnDraft_.reset();
        std::optional<Button> held;
        for (const auto &k : kinds)
            if (ui_.dragging(std::string("win/btn/") + k.id)) held = k.b;
        const float px = ui_.pointer().fX;
        winbtn::Layout shown = now;
        if (held) {
            shown.remove(*held);
            const bool left = px < win.cx();
            const auto &side = left ? shown.left : shown.right;
            const float x0 = left ? win.x + kit::kWindowButtonEdge : win.right() - kit::kWindowButtonEdge - step * float(side.size()) + step - btnW;
            size_t at = 0;
            while (at < side.size() && px > x0 + step * float(at) + btnW / 2) ++at;
            shown.place(*held, left, at);
            winBtnDraft_ = shown;
        }
        const auto draw = [&](Button b, float at) {
            const auto &k = kinds[int(b)];
            const std::string id = std::string("win/btn/") + k.id;
            const bool inHand = held == b;
            const float rest = ui_.ease(id + "#x", at, "standard", true);
            if (inHand) ui_.snap(id + "#x", std::clamp(px - btnW / 2, win.x + 4, win.right() - 4 - btnW));
            const Box round{inHand ? std::clamp(px - btnW / 2, win.x + 4, win.right() - 4 - btnW) : rest, cy - btnW / 2,
                            btnW, btnW};
            const bool hov = ui_.hit(id, {round.cx() - step / 2, win.y, step, kit::kBarH}, 0, kClick | kDrag);
            if (inHand) fill(ui_, {round.cx() - 14, round.cy() - 14, 28, 28}, 14, fade(p.primary, .35f));
            kit::windowButton(ui_, b, round.cx(), round.cy(), false, true, 1, inHand ? 1.f : hov ? .5f : 0.f);
            if (ui_.access()) ui_.describe(id, round, {.role = kit::Role::Button, .name = k.name});
        };
        for (const bool left : {true, false}) {
            const auto &side = left ? shown.left : shown.right;
            float at = left ? win.x + kit::kWindowButtonEdge : win.right() - kit::kWindowButtonEdge - step * float(side.size()) + step - btnW;
            for (const Button b : side) {
                if (held != b) draw(b, at);
                at += step;
            }
        }
        if (held) draw(*held, 0);
        y += prevH;
    }
    drawDivider(ui_, x, y, w);
    {
        const std::vector<Segment> sides = {{"left", "Left", "", ""}, {"right", "Right", "", ""}};
        const float sw = segmentedWidth(ui_, sides, 16.f);
        const bool both = !now.left.empty() && !now.right.empty();
        label(ui_, "Side", {x + 16.f, y + 12.f, w - sw - 44.f, 20.f}, type::titleSmall, p.colorOnSurface);
        label(ui_, both ? "Some at each end; pick one for all" : "Or drag the buttons above into any order",
              {x + 16.f, y + 32.f, w - sw - 44.f, 18.f}, type::bodySmall, p.colorOnSurfaceVariant);
        segmented(ui_, "win/btnside", x + w - 16.f - sw, y + 14.f, sides, both ? "" : now.left.empty() ? "right" : "left", true, 16.f);
        y += rowH;
    }
    for (const bool maximize : {false, true}) {
        drawDivider(ui_, x, y, w);
        drawWinSwitch(ui_, maximize ? "win/btnshow/maximize" : "win/btnshow/minimize", maximize ? "Maximize button" : "Minimize button",
                      maximize ? "Without it: a double click on the titlebar" : "Without it: the app's icon in the bar", maximize ? "crop_square" : "remove",
                      now.has(maximize ? Button::Maximize : Button::Minimize), true, x, y, w);
    }
    y = top + prevH + rowH + 2 * 64.f + 8.f;
    label(ui_, "Apps that draw their own titlebar are told too, through GNOME's and KDE's settings.", {x + 4.f, y, w - 8.f, 18.f}, type::bodySmall, p.colorOnSurfaceVariant);
    y += 18.f + 16.f;
}

void App::windows(float x, float &y, float w) {
    const auto &p = ui_.pal();

    // ── Section 1: Corners & shadows ──
    section("windows", "Corners & shadows", x, y, w);

    // 1. Corners card (only corner radius is user-editable; edges follow system palette)
    {
        card({x, y, w, 104.f});
        const Box outer{x + 16.f, y + 14.f, 112.f, 76.f};
        fill(ui_, outer, 10.f, p.windowBody);
        const float r = std::min(float(appearCfg_.frameRadiusPx), 26.f);
        rect(ui_, {outer.cx() - 40.f, outer.cy() - 26.f, 80.f, 52.f}, r, p.windowCard, 2.f, p.primary);

        const float rx = outer.right() + 18.f;
        const float rw = std::max(140.f, x + w - 16.f - rx);
        const std::string radTxt = std::to_string(appearCfg_.frameRadiusPx) + " px";
        const PillSpec vp{.text = radTxt, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui_, vp);
        rect(ui_, {x + w - 16.f - vw, y + 14.f, vw, 22.f}, 11.f, p.secondaryContainer);
        label(ui_, radTxt, {x + w - 16.f - vw, y + 14.f, vw, 22.f}, type::labelSmall, p.colorOnSecondaryContainer, Align::Center);

        label(ui_, "Corners", {rx, y + 12.f, rw - vw - 8.f, 20.f}, type::titleSmall, p.colorOnSurface);
        label(ui_, "Window edges automatically take your system theme accent",
              {rx, y + 30.f, rw, 16.f}, type::bodySmall, p.colorOnSurfaceVariant);
        seekBar(ui_, "win/slider/radius", {rx, y + 52.f, rw, 24.f}, {
            .range = {0.f, 32.f, 1.f, float(appearCfg_.frameRadiusPx)},
            .scaleUnit = " px",
            .scaleStep = 8.f,
            .scaleShown = true,
            .scaleAlways = true,
        });
        y += 104.f + 16.f;
    }

    // 2. Shadows card (the receiver darkness, "Shadow on windows", is not carried by the plugin: omitted)
    {
        const int effPop = std::max(appearCfg_.windowHeightPct, appearCfg_.popoutHeightPct);
        const std::vector<WinSliderSpec> shadowSliders = {
            {"winH", "Window height", "How high windows float; lower casts tighter shadows",
             {10.f, 100.f, 5.f, float(appearCfg_.windowHeightPct)}, "", 15.f, fmtTwoDec, fmtTwoDec(float(appearCfg_.windowHeightPct))},
            {"popH", "Popout height", "Height of floating popouts and launcher (at least window height)",
             {10.f, 300.f, 5.f, float(appearCfg_.popoutHeightPct)}, "", 50.f, fmtTwoDec, fmtTwoDec(float(effPop))},
            {"ambient", "Ambient occlusion", "Contact crease darkness where surfaces meet what sits below",
             {0.f, 100.f, 5.f, float(appearCfg_.ambientPct)}, "", 25.f, fmtPctOff, fmtPctOff(float(appearCfg_.ambientPct))},
        };
        float cardH = 0.f;
        for (const auto &s : shadowSliders) cardH += measureWinSlider(s);
        card({x, y, w, cardH});
        for (size_t i = 0; i < shadowSliders.size(); ++i) {
            if (i > 0) drawDivider(ui_, x, y, w);
            drawWinSlider(ui_, x, y, w, shadowSliders[i]);
        }
        y += 16.f;
    }

    windowButtonsCard(x, y, w);

    // ── Section 2: Edge bloom (a Light / Dark tab switches the system theme for a preview) ──
    section("bloom", "Edge bloom", x, y, w);
    {
        const int curStr = bloomTabDark_ ? appearCfg_.bloomStrengthDarkPct : appearCfg_.bloomStrengthLightPct;
        const int curBack = bloomTabDark_ ? appearCfg_.bloomBackDarkPct : appearCfg_.bloomBackLightPct;
        const int curReflect = bloomTabDark_ ? appearCfg_.bloomReflectDarkPct : appearCfg_.bloomReflectLightPct;
        const std::vector<WinSliderSpec> bloomSliders = {
            {"bloomStr", "Strength", "Glow brightness at glass highlights; switching tabs previews that system theme",
             {0.f, 300.f, 5.f, float(curStr)}, "", 50.f, fmtPctOff, fmtPctOff(float(curStr))},
            {"bloomReflect", "Reflection", "Brightness of the white reflected edge glow",
             {0.f, 300.f, 5.f, float(curReflect)}, "", 50.f, fmtPctOff, fmtPctOff(float(curReflect))},
            {"bloomBack", "Back light", "Glow through the shaded side of glass edges",
             {0.f, 500.f, 10.f, float(curBack)}, "", 100.f, fmtPctOff, fmtPctOff(float(curBack))},
            {"bloomSize", "Size", "Reach of the edge glow in logical pixels",
             {1.f, 16.f, 1.f, float(appearCfg_.bloomSizePx)}, " px", 3.f, nullptr, std::to_string(appearCfg_.bloomSizePx) + " px"},
            {"bloomTail", "Tail", "How softly the glow fades away from the edge",
             {0.f, 100.f, 5.f, float(appearCfg_.bloomTailPct)}, "%", 25.f, nullptr, std::to_string(appearCfg_.bloomTailPct) + "%"},
        };
        const float tabH = 48.f;
        float slidersH = 0.f;
        for (const auto &s : bloomSliders) slidersH += measureWinSlider(s);
        const float swH = 64.f;
        card({x, y, w, tabH + slidersH + swH});

        drawBloomModeTabs(ui_, x, y, w, tabH, bloomTabDark_, bloomPreviewActive_);
        drawDivider(ui_, x, y + tabH - 1.f, w);
        y += tabH;

        for (size_t i = 0; i < bloomSliders.size(); ++i) {
            if (i > 0) drawDivider(ui_, x, y, w);
            drawWinSlider(ui_, x, y, w, bloomSliders[i]);
        }
        drawDivider(ui_, x, y, w);
        drawWinSwitch(ui_, "win/bloomAllSides", "Transmit all sides",
                      "Show transmissive edge glow on all sides regardless of light direction",
                      "wb_twilight", appearCfg_.bloomAllSides, true, x, y, w);
        y += 16.f;
    }

    // ── Section 3: Blur & glass ──
    section("blur", "Blur & glass", x, y, w);
    {
        const bool anyBlur = appearCfg_.blurWindows || appearCfg_.blurPopouts || appearCfg_.blurDock || appearCfg_.blurBar;
        const std::vector<WinSliderSpec> blurSliders = {
            {"blurRad", "Blur radius", "", {1.f, 20.f, 1.f, float(appearCfg_.blurRadius)}, " px", 4.f, nullptr, std::to_string(appearCfg_.blurRadius) + " px", anyBlur},
            {"blurTone", "Glass backdrop", "How strongly what is behind glass is dimmed or lightened for contrast",
             {0.f, 100.f, 5.f, float(appearCfg_.blurTonePct)}, "%", 25.f, nullptr, std::to_string(appearCfg_.blurTonePct) + "%", anyBlur},
            {"lensBand", "Lens width", "How far from a glass edge the blur bends inward",
             {0.f, 64.f, 1.f, float(appearCfg_.lensBandPx)}, " px", 16.f, nullptr, std::to_string(appearCfg_.lensBandPx) + " px", anyBlur},
            {"lensBend", "Lens bend", "How far the backdrop is pulled at the edge itself (0 turns the lens off)",
             {0.f, 40.f, 1.f, float(appearCfg_.lensBendPx)}, " px", 10.f, nullptr, std::to_string(appearCfg_.lensBendPx) + " px", anyBlur},
            {"lensCurve", "Lens falloff", "Higher keeps the bend close to the edge",
             {10.f, 80.f, 1.f, float(appearCfg_.lensCurveTenths)}, "", 10.f, [](float v) { return std::to_string(int(std::lround(v)) / 10) + "." + std::to_string(int(std::lround(v)) % 10); },
             std::to_string(appearCfg_.lensCurveTenths / 10) + "." + std::to_string(appearCfg_.lensCurveTenths % 10), anyBlur},
        };

        // Where blur shows: one card of switches.
        card({x, y, w, 4.f * 64.f});
        drawWinSwitch(ui_, "win/blur/windows", "Behind windows",
                      "Frosted glass behind translucent and tiled windows", "web_asset", appearCfg_.blurWindows, true, x, y, w);
        drawDivider(ui_, x, y, w);
        drawWinSwitch(ui_, "win/blur/popouts", "Behind popouts",
                      "Glass over live backdrop blur behind calendar, notifications and quick settings", "layers", appearCfg_.blurPopouts, true, x, y, w);
        drawDivider(ui_, x, y, w);
        drawWinSwitch(ui_, "win/blur/dock", "Dock and desktop",
                      "Blurred wallpaper glass under dock, widgets and selection pills", "dock_to_left", appearCfg_.blurDock, true, x, y, w);
        drawDivider(ui_, x, y, w);
        drawWinSwitch(ui_, "win/blur/bar", "Top bar",
                      "Glass under the top bar and its popouts, tinted by the dock opacity", "toolbar", appearCfg_.blurBar, true, x, y, w);
        y += 16.f;

        // How the glass looks: radius, passes, backdrop tone, style.
        const float passesH = 66.f, styleH = 92.f;
        card({x, y, w, measureWinSlider(blurSliders[0]) + 1.f + passesH + 1.f + measureWinSlider(blurSliders[1]) + 1.f + styleH});
        drawWinSlider(ui_, x, y, w, blurSliders[0]);

        drawDivider(ui_, x, y, w);
        const std::vector<Segment> passOpts = {{"1", "1", "", ""}, {"2", "2", "", ""}, {"3", "3", "", ""}, {"4", "4", "", ""}};
        const float passW = segmentedWidth(ui_, passOpts, 14.f);
        label(ui_, "Passes", {x + 16.f, y + 12.f, w - passW - 44.f, 20.f}, type::titleSmall, anyBlur ? p.colorOnSurface : fade(p.colorOnSurface, 0.45f));
        label(ui_, "More passes spread blur wider", {x + 16.f, y + 32.f, w - passW - 44.f, 18.f}, type::bodySmall, p.colorOnSurfaceVariant);
        segmented(ui_, "win/passes", x + w - 16.f - passW, y + 15.f, passOpts, std::to_string(appearCfg_.blurPasses), true, 14.f);
        y += passesH;

        drawDivider(ui_, x, y, w);
        drawWinSlider(ui_, x, y, w, blurSliders[1]);

        drawDivider(ui_, x, y, w);
        const std::vector<Segment> glassOpts = {
            {"droplet", "Droplet", "", ""}, {"islands", "Islands", "", ""}, {"sheet", "Sheet", "", ""},
        };
        const float gw = segmentedWidth(ui_, glassOpts, 12.f);
        const std::string gDesc = appearCfg_.glassStyle == "droplet"
            ? "Thickens toward window edges with a clearer centre"
            : (appearCfg_.glassStyle == "sheet" ? "Even solid tint under all text" : "Light tint with crisp cards and blur between them");
        label(ui_, "Glass style", {x + 16.f, y + 12.f, w - gw - 44.f, 20.f}, type::titleSmall, p.colorOnSurface);
        label(ui_, gDesc, {x + 16.f, y + 32.f, w - gw - 44.f, 32.f}, type::bodySmall, p.colorOnSurfaceVariant);
        segmented(ui_, "win/glass", x + w - 16.f - gw, y + 20.f, glassOpts, appearCfg_.glassStyle, true, 12.f);
        y += styleH + 16.f;

        // The glass lens: the blur bent inward near glass edges.
        float lensH = 64.f;
        for (size_t i = 2; i < blurSliders.size(); ++i) lensH += measureWinSlider(blurSliders[i]) + 1.f;
        card({x, y, w, lensH});
        for (size_t i = 2; i < blurSliders.size(); ++i) {
            if (i > 2) drawDivider(ui_, x, y, w);
            drawWinSlider(ui_, x, y, w, blurSliders[i]);
        }
        drawDivider(ui_, x, y, w);
        drawWinSwitch(ui_, "win/lensRgbSplit", "RGB lens split",
                      "Wavelength-based chromatic dispersion on bent glass edges",
                      "lens_blur", appearCfg_.lensRgbSplit, anyBlur, x, y, w);
        y += 16.f;
    }
    glassSurfaces(x, y, w);

    // ── Section 4: Per-app rules ──
    section("apps", "Per-app rules", x, y, w);
    if (!appearCfg_.blurWindows) {
        const PillSpec turnOn{.text = "Turn on", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        const float bw = pillWidth(ui_, turnOn);
        card({x, y, w, 64.f});
        const Box slot = listRow(ui_, "win/blurHint", {x + 4, y + 4, w - 8, 56}, {
            .icon = "info",
            .text = "Window blur is off",
            .supportingText = "Blur rules take effect once Behind windows is enabled above.",
            .trailingWidth = bw,
            .flags = kNoHover,
        });
        pillButton(ui_, "win/blur/windows", slot.x, slot.cy() - pillHeight(turnOn) / 2.f, turnOn);
        y += 64.f + 12.f;
    }

    if (appearCfg_.windowRules.empty()) {
        card({x, y, w, 56.f});
        label(ui_, "No custom per-app rules yet — add an app ID below.",
              {x + 16.f, y + 16.f, w - 32.f, 24.f}, type::bodyMedium, p.colorOnSurfaceVariant);
        y += 56.f + 12.f;
    } else {
        for (size_t i = 0; i < appearCfg_.windowRules.size(); ++i) {
            const auto &r = appearCfg_.windowRules[i];
            const std::string idx = std::to_string(i);
            const WinSliderSpec opSpec{
                "rOp_" + idx, "Opacity", r.blur && r.opacity >= 100 ? "At 100%, blur shows only in see-through areas" : "",
                {10.f, 100.f, 5.f, float(r.opacity)}, "%", 15.f, nullptr, std::to_string(r.opacity) + "%", true,
            };
            const WinSliderSpec edgeSpec{
                "rEdge_" + idx, "Edge cover", "Covers outermost client-drawn edge pixels with the window border",
                {0.f, 8.f, 1.f, float(r.edge)}, " px", 2.f, nullptr, r.edge == 0 ? "Off" : (std::to_string(r.edge) + " px"), true,
            };
            const float headH = 56.f;
            const float ruleH = headH + measureWinSlider(opSpec) + measureWinSlider(edgeSpec) + 64.f;
            card({x, y, w, ruleH});

            const PillSpec delBtn{.text = "Remove", .icon = "delete", .variant = PillVariant::Text, .destructive = true, .compact = true, .zoomHover = true};
            const float dw = pillWidth(ui_, delBtn);
            glyph(ui_, "select_window", x + 28.f, y + 28.f, 20, p.colorOnSurfaceVariant);
            label(ui_, r.appId, {x + 50.f, y + 14.f, std::max(80.f, w - dw - kSwitchW - 120.f), 26.f}, type::titleSmall, p.colorOnSurface);

            const float delX = x + w - 16.f - dw;
            const float swX = delX - 12.f - kSwitchW;
            const float blX = swX - 36.f;
            text(ui_, "Blur", blX, y + 32.f, type::labelSmall, p.colorOnSurfaceVariant);
            toggleSwitch(ui_, "win/ruleBlur/" + idx, swX, y + 14.f, r.blur, true, true);
            pillButton(ui_, "win/ruleDel/" + idx, delX, y + 12.f, delBtn);
            y += headH;

            drawDivider(ui_, x, y, w);
            drawWinSlider(ui_, x, y, w, opSpec);
            drawDivider(ui_, x, y, w);
            drawWinSlider(ui_, x, y, w, edgeSpec);
            drawDivider(ui_, x, y, w);
            drawWinSwitch(ui_, "win/ruleAppBlur/" + idx, "Use the app's own blur",
                          r.blur ? "Window blur above covers the whole window" : "Honor app requests via ext-background-effect-v1",
                          "blur_on", r.appBlur, !r.blur, x, y, w);
            y += 12.f;
        }
    }

    // Add an app rule card
    {
        card({x, y, w, 68.f});
        const PillSpec addBtn{.text = "Add", .icon = "add", .variant = PillVariant::Filled, .compact = true, .zoomHover = true,
                              .enabled = !appIdEdit_.text.empty()};
        const float aw = pillWidth(ui_, addBtn);
        const float fieldW = std::clamp(w * 0.36f, 160.f, 240.f);
        const float fieldX = x + w - 16.f - aw - 8.f - fieldW;

        glyph(ui_, "edit", x + 28.f, y + 34.f, 18, p.colorOnSurfaceVariant);
        label(ui_, "Add by app ID", {x + 48.f, y + 14.f, std::max(60.f, fieldX - x - 56.f), 20.f}, type::titleSmall, p.colorOnSurface);
        label(ui_, "e.g. org.gnome.Nautilus", {x + 48.f, y + 34.f, std::max(60.f, fieldX - x - 56.f), 16.f}, type::bodySmall, p.colorOnSurfaceVariant);

        appIdBox_ = {fieldX, y + 16.f, fieldW, 36.f};
        searchField(ui_, "win/appId", appIdBox_, appIdEdit_, {.placeholder = "App ID", .focused = focus_ == 3});
        if (focus_ == 3) preedit(appIdBox_, appIdEdit_, false);
        pillButton(ui_, "win/ruleAdd", x + w - 16.f - aw, y + 18.f, addBtn);
        y += 68.f + 16.f;
    }
}

// Blur & glass > Surface transparency (it was on Appearance > Colors). Only the surfaces something
// reads: the shelf, the title bar (Settings, Files), cards and the dock (libs/ui bar_theme).
void App::glassSurfaces(float x, float &y, float w) {
    const auto &p = ui_.pal();
    struct SurfItem { const char *type; const char *icon; const char *title; const char *desc; };
    static constexpr SurfItem kSurfs[] = {
        {"shelf", "select_window", "Shelf", "Sidebar sheet and translucent window base"},
        {"bar", "toolbar", "Title bar", "Floating pill bar across window tops"},
        {"card", "crop_square", "Card", "Settings cards and notification surfaces"},
        {"dock", "view_sidebar", "Dock", "Screen-edge dock strip and the top bar's glass"},
    };
    constexpr size_t kN = sizeof kSurfs / sizeof kSurfs[0];
    const float headH = 56.f, perSurfH = 84.f, resetH = 54.f;
    card({x, y, w, headH + float(kN) * perSurfH + resetH});

    label(ui_, "Surface transparency", {x + 16.f, y + 10.f, w - 32.f, 22.f}, type::titleSmall, p.colorOnSurface);
    label(ui_, "Surfaces only turn translucent where blur is on above.",
          {x + 16.f, y + 30.f, w - 32.f, 18.f}, type::bodySmall, p.colorOnSurfaceVariant);
    float sy = y + headH;

    for (const auto &s : kSurfs) {
        drawDivider(ui_, x, sy, w);
        const bool isAuto = !appearCfg_.surfaceOpacity.contains(s.type);
        const int pctVal = int(std::lround(effectiveSurfaceOpacity(appearCfg_, s.type) * 100.0));

        glyph(ui_, s.icon, x + 28.f, sy + 24.f, 18, p.colorOnSurfaceVariant);
        const std::string badge = (isAuto ? "Auto · " : "") + std::to_string(pctVal) + "%";
        const PillSpec vp{.text = badge, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui_, vp);

        const float autoRight = x + w - 16.f;
        const float swX = autoRight - 36.f - kSwitchW;
        text(ui_, "Auto", autoRight, sy + 57.f, type::labelSmall, p.colorOnSurfaceVariant, Align::Right);
        toggleSwitch(ui_, std::string("appear/surfAuto/") + s.type, swX, sy + 40.f, isAuto, true, true);

        rect(ui_, {autoRight - vw, sy + 10.f, vw, 22.f}, 11.f, p.secondaryContainer);
        label(ui_, badge, {autoRight - vw, sy + 10.f, vw, 22.f}, type::labelSmall, p.colorOnSecondaryContainer, Align::Center);

        label(ui_, s.title, {x + 48.f, sy + 10.f, std::max(60.f, autoRight - vw - x - 56.f), 20.f}, type::titleSmall, p.colorOnSurface);
        label(ui_, s.desc, {x + 48.f, sy + 28.f, std::max(60.f, autoRight - vw - x - 56.f), 16.f}, type::bodySmall, p.colorOnSurfaceVariant);

        const float sbW = std::max(80.f, swX - x - 28.f);
        seekBar(ui_, std::string("appear/slider/surf_") + s.type, {x + 16.f, sy + 44.f, sbW, 24.f}, {
            .range = {0.f, 100.f, 1.f, float(pctVal)},
            .scaleUnit = "%",
            .scaleStep = 25.f,
            .scaleShown = true,
            .scaleAlways = true,
        });
        sy += perSurfH;
    }

    drawDivider(ui_, x, sy, w);
    const PillSpec rstAll{.text = "Make all automatic", .icon = "auto_awesome", .variant = PillVariant::Text, .compact = true, .zoomHover = true, .enabled = !appearCfg_.surfaceOpacity.empty()};
    const float rw = pillWidth(ui_, rstAll);
    label(ui_, "Reset custom surface opacities", {x + 16.f, sy + 14.f, w - 40.f - rw, 26.f}, type::bodyMedium, p.colorOnSurfaceVariant);
    pillButton(ui_, "appear/surfResetAll", x + w - 16.f - rw, sy + 11.f, rstAll);
    y += headH + float(kN) * perSurfH + resetH + 20.f;
}

}  // namespace settings
