#include "app.hpp"
#include "pages/desktop_preview.hpp"
#include "util/i18n.hpp"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/effects/SkGradient.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace settings {
using namespace kit;
namespace Rg = stillwater::ui;

Rg::Rgba schemeRgba(const palette::SchemeMap &m, const std::string &role, float alpha) {
    palette::Rgb rgb{0x80, 0x80, 0x80};
    if (const auto it = m.find(role); it != m.end()) palette::parseHex(it->second, rgb);
    return {rgb.r / 255.f, rgb.g / 255.f, rgb.b / 255.f, std::clamp(alpha, 0.f, 1.f)};
}

namespace {

SkColor4f sk4(Rg::Rgba c) { return {c.r, c.g, c.b, c.a}; }

std::string prettyRoleLabel(const std::string &key) {
    std::string s = key;
    if (s.rfind("colorOn", 0) == 0) s = "on" + s.substr(7);
    if (s.size() > 5 && s.rfind("Color") == s.size() - 5) s.erase(s.size() - 5);
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const char ch = s[i];
        if (i > 0 && std::isupper(static_cast<unsigned char>(ch))) {
            out += ' ';
            out += char(std::tolower(static_cast<unsigned char>(ch)));
        } else if (i == 0) {
            out += char(std::toupper(static_cast<unsigned char>(ch)));
        } else {
            out += ch;
        }
    }
    return out;
}

void drawDivider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + 16, y, w - 32, 1}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

void fillGradientH(Ui &ui, Box b, float r, const std::vector<Rg::Rgba> &colors, const std::vector<float> &pos = {}) {
    auto *c = ui.canvas();
    SkPaint p;
    p.setAntiAlias(true);
    std::vector<SkColor4f> sc;
    sc.reserve(colors.size());
    for (const auto &col : colors) sc.push_back(sk4(col));
    const SkPoint pts[2] = {{b.x, b.cy()}, {b.right(), b.cy()}};
    p.setShader(SkShaders::LinearGradient(
        pts, SkGradient(SkGradient::Colors(sc, pos, SkTileMode::kClamp), {})));
    if (r > 0) c->drawRRect(SkRRect::MakeRectXY(b.sk(), r, r), p);
    else c->drawRect(b.sk(), p);
}

// Symbolic window preview styled directly after this application (myshell-settings):
// blurred frosted left sidebar with VS Code-style chevron tree + active pill,
// floating top titlebar with back/forward + min/max/close controls, and card body
// with toggle switch, seek slider, and semantic chips over a vivid brand backdrop.
void drawAppWindowPreview(
    Ui &ui, Box area, const palette::SchemeMap &m, bool dark, const AppearanceConfig &cfg,
    bool interactive, bool activeEdit, const std::string &selectedRole, const std::string &selectedSurface) {

    const float rad = std::clamp(float(cfg.rawJson.get("frameRadiusPx") ? cfg.rawJson.get("frameRadiusPx")->n : 16.0), 8.f, 20.f);
    const float shelfA = cfg.blurWindows ? float(effectiveSurfaceOpacity(cfg, "shelf")) : 1.f;
    const float barA = cfg.blurWindows ? float(effectiveSurfaceOpacity(cfg, "bar")) : 1.f;
    const float bodyA = cfg.blurWindows ? float(effectiveSurfaceOpacity(cfg, "body")) : 1.f;
    const float cardA = float(effectiveSurfaceOpacity(cfg, "card"));
    const float dockA = cfg.blurDock ? float(effectiveSurfaceOpacity(cfg, "dock")) : 1.f;
    const float popA = cfg.blurPopouts ? float(effectiveSurfaceOpacity(cfg, "card")) : 1.f;

    auto *c = ui.canvas();
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(area.sk(), 12, 12), true);

    drawVividBackdrop(ui, area, m);

    int hitIdx = 0;
    auto reg = [&](Box b, float r, const std::string &role, const std::string &surf, float alpha) {
        const Rg::Rgba base = schemeRgba(m, role, alpha);
        fill(ui, b, r, base);
        if (interactive) {
            const std::string hid = "appear/pv/" + std::to_string(hitIdx++) + "/" + role + "|" + surf;
            const bool hov = ui.hit(hid, b, r, kClick);
            ui.tip(hid, prettyRoleLabel(role) + (surf.empty() ? "" : " · " + surf + " surface"));
            if (hov) stroke(ui, b, r, 1.5f, {1, 1, 1, 0.65f});
            const bool picked = activeEdit && (selectedRole == role || (!surf.empty() && selectedSurface == surf));
            if (picked) {
                stroke(ui, b.inset(-1.5f, -1.5f), r + 1.5f, 2.f, {1, 1, 1, 0.95f});
                stroke(ui, b.inset(0.5f, 0.5f), std::max(1.f, r - 0.5f), 1.f, {0, 0, 0, 0.9f});
            }
        }
    };

    const bool full = interactive;
    const float pad = full ? 14.f : 8.f;
    const float dockW = full ? 52.f : 0.f;
    const float dockGap = full ? 10.f : 0.f;
    const float bottomDockH = full ? 42.f : 0.f;
    const float bottomGap = full ? 10.f : 0.f;

    const Box win{area.x + pad, area.y + pad, area.w - 2.f * pad - dockW - dockGap, area.h - 2.f * pad - bottomDockH - bottomGap};
    const float winR = full ? std::min(rad, 14.f) : 9.f;
    const float sideW = full ? std::clamp(win.w * 0.30f, 118.f, 152.f) : win.w * 0.31f;

    // Soft drop shadow behind main window.
    fill(ui, win.moved(0, full ? 4.f : 2.f), winR, {0, 0, 0, dark ? 0.34f : 0.16f});

    // Left frosted sidebar (surface / shelf opacity).
    const Box sideBox{win.x, win.y, sideW, win.h};
    c->save();
    c->clipRRect(SkRRect::MakeRectXY(win.sk(), winR, winR), true);
    reg(sideBox, 0, "surface", "shelf", shelfA);

    // Content container behind titlebar & cards.
    const Box rightBox{win.x + sideW, win.y, win.w - sideW, win.h};
    const std::string bodyRole = dark ? "surfaceContainer" : "surfaceContainerLow";
    reg(rightBox, 0, bodyRole, "body", bodyA);
    c->restore();

    // Subtle window outline + sidebar divider.
    stroke(ui, win, winR, 1.f, schemeRgba(m, "outlineVariant", 0.7f));
    fill(ui, {win.x + sideW - 1.f, win.y, 1.f, win.h}, 0, schemeRgba(m, "outlineVariant", 0.5f));

    // Sidebar header: app icon badge + title + collapse icon.
    const float badgeS = full ? 16.f : 9.f;
    const float sidePad = full ? 10.f : 6.f;
    reg({sideBox.x + sidePad, sideBox.y + sidePad, badgeS, badgeS}, badgeS * 0.32f, "primary", "", 1.f);
    if (full) {
        glyph(ui, "settings", sideBox.x + sidePad + badgeS / 2.f, sideBox.y + sidePad + badgeS / 2.f, 10, schemeRgba(m, "colorOnPrimary"));
        text(ui, "Settings", sideBox.x + sidePad + 22.f, sideBox.y + sidePad + 12.f, {10, 600}, schemeRgba(m, "colorOnSurface"));
        glyph(ui, "left_panel_close", sideBox.right() - 14.f, sideBox.y + sidePad + 8.f, 12, schemeRgba(m, "colorOnSurfaceVariant"));
    } else {
        fill(ui, {sideBox.x + sidePad + badgeS + 4.f, sideBox.y + sidePad + 2.f, sideW * 0.42f, 5.f}, 2.5f, schemeRgba(m, "colorOnSurface", 0.7f));
    }

    // Search pill inside sidebar.
    const float searchY = sideBox.y + (full ? 34.f : 21.f);
    const float searchH = full ? 18.f : 10.f;
    reg({sideBox.x + sidePad, searchY, sideW - 2.f * sidePad, searchH}, searchH / 2.f, "surfaceContainerLowest", "", 0.92f);
    if (full) {
        glyph(ui, "search", sideBox.x + sidePad + 9.f, searchY + 9.f, 10, schemeRgba(m, "colorOnSurfaceVariant"));
        text(ui, "Search", sideBox.x + sidePad + 18.f, searchY + 12.f, {8, 400}, schemeRgba(m, "colorOnSurfaceVariant"));
    }

    // VS Code-style chevron + vertical curved tree in sidebar!
    const float treeTop = searchY + searchH + (full ? 10.f : 6.f);
    const float chevX = sideBox.x + (full ? 14.f : 8.f);
    if (full) {
        glyph(ui, "chevron_right", chevX, treeTop + 8.f, 11, schemeRgba(m, "colorOnSurfaceVariant"), 0, 400, 90.f);
        glyph(ui, "palette", chevX + 13.f, treeTop + 8.f, 11, schemeRgba(m, "colorOnSurfaceVariant"));
        text(ui, "Appearance", chevX + 23.f, treeTop + 11.f, {8.5f, 500}, schemeRgba(m, "colorOnSurface"));
    } else {
        fill(ui, {chevX - 2.f, treeTop + 2.f, 4.f, 4.f}, 2.f, schemeRgba(m, "colorOnSurfaceVariant", 0.8f));
        fill(ui, {chevX + 5.f, treeTop + 2.f, sideW * 0.48f, 4.f}, 2.f, schemeRgba(m, "colorOnSurface", 0.55f));
    }

    const float childY0 = treeTop + (full ? 20.f : 11.f);
    const float childStep = full ? 20.f : 11.f;
    const float childH = full ? 17.f : 9.f;
    const float childX = chevX + (full ? 11.f : 6.f);
    const float childW = sideBox.right() - childX - (full ? 8.f : 5.f);
    const Rg::Rgba lineCol = schemeRgba(m, "outlineVariant", 0.85f);
    fill(ui, {chevX, treeTop + (full ? 14.f : 7.f), 1.f, childStep * 2.f - (full ? 6.f : 3.f)}, 0.5f, lineCol);

    const char *childNames[] = {"Appearance", "Colors", "Wallpaper"};
    const int childCount = full ? 3 : 2;
    for (int i = 0; i < childCount; ++i) {
        const float cy = childY0 + float(i) * childStep;
        fill(ui, {chevX, cy + childH / 2.f, childX - chevX - 1.f, 1.f}, 0.5f, lineCol);
        const bool sel = i == 0;
        if (sel) reg({childX, cy, childW, childH}, childH / 2.f, "secondaryContainer", "", 1.f);
        if (full) {
            text(ui, childNames[i], childX + 8.f, cy + 11.5f, {8.5f, sel ? 600 : 400},
                 schemeRgba(m, sel ? "colorOnSecondaryContainer" : "colorOnSurfaceVariant"));
        } else {
            fill(ui, {childX + 4.f, cy + childH / 2.f - 1.5f, childW * 0.65f, 3.f}, 1.5f,
                 schemeRgba(m, sel ? "colorOnSecondaryContainer" : "colorOnSurfaceVariant", sel ? 0.9f : 0.45f));
        }
    }

    // Floating pill Titlebar inside right content pane (distinctive THIS-app style!).
    const float titleM = full ? 8.f : 5.f;
    const float titleH = full ? 24.f : 14.f;
    const Box barBox{rightBox.x + titleM, rightBox.y + titleM, rightBox.w - 2.f * titleM, titleH};
    const std::string barRole = dark ? "surfaceContainerHigh" : "surfaceContainer";
    reg(barBox, titleH / 2.f, barRole, "bar", barA);
    stroke(ui, barBox, titleH / 2.f, 0.8f, schemeRgba(m, "outlineVariant", 0.6f));
    if (full) {
        glyph(ui, "arrow_back", barBox.x + 12.f, barBox.cy(), 11, schemeRgba(m, "colorOnSurfaceVariant"));
        text(ui, "Colors", barBox.x + 24.f, barBox.cy() + 3.5f, {9.5f, 600}, schemeRgba(m, "colorOnSurface"));
        reg({barBox.right() - 28.f, barBox.cy() - 4.f, 8.f, 8.f}, 4.f, "primary", "", 1.f);
        reg({barBox.right() - 16.f, barBox.cy() - 4.f, 8.f, 8.f}, 4.f, "errorColor", "", 1.f);
    } else {
        fill(ui, {barBox.x + 7.f, barBox.cy() - 2.f, barBox.w * 0.36f, 4.f}, 2.f, schemeRgba(m, "colorOnSurface", 0.7f));
        fill(ui, {barBox.right() - 14.f, barBox.cy() - 2.f, 4.f, 4.f}, 2.f, schemeRgba(m, "primary"));
        fill(ui, {barBox.right() - 8.f, barBox.cy() - 2.f, 4.f, 4.f}, 2.f, schemeRgba(m, "errorColor"));
    }

    // Content card inside right pane (toggle + slider).
    const float cardY = barBox.bottom() + (full ? 8.f : 5.f);
    const float cardH = full ? 64.f : 38.f;
    const Box cardBox{rightBox.x + titleM, cardY, rightBox.w - 2.f * titleM, cardH};
    const std::string cardRole = dark ? "surfaceContainerHighest" : "surfaceContainerLowest";
    reg(cardBox, full ? 8.f : 5.f, cardRole, "card", cardA);
    stroke(ui, cardBox, full ? 8.f : 5.f, 0.8f, schemeRgba(m, "outlineVariant", 0.45f));

    if (full) {
        text(ui, "Dark mode", cardBox.x + 10.f, cardBox.y + 16.f, {9.5f, 600}, schemeRgba(m, "colorOnSurface"));
        text(ui, "Follow the system", cardBox.x + 10.f, cardBox.y + 28.f, {8.f, 400}, schemeRgba(m, "colorOnSurfaceVariant"));
        // Toggle switch on card right.
        const Box sw{cardBox.right() - 36.f, cardBox.y + 10.f, 26.f, 14.f};
        reg(sw, 7.f, "primary", "", 1.f);
        reg({sw.right() - 12.f, sw.y + 2.f, 10.f, 10.f}, 5.f, "colorOnPrimary", "", 1.f);
        // Seekbar track + knob.
        const Box trk{cardBox.x + 10.f, cardBox.y + 44.f, cardBox.w - 20.f, 5.f};
        fill(ui, trk, 2.5f, schemeRgba(m, "surfaceContainerHigh"));
        reg({trk.x, trk.y, trk.w * 0.62f, trk.h}, 2.5f, "primary", "", 1.f);
        reg({trk.x + trk.w * 0.62f - 5.5f, trk.cy() - 5.5f, 11.f, 11.f}, 5.5f, "primary", "", 1.f);
    } else {
        fill(ui, {cardBox.x + 6.f, cardBox.y + 7.f, cardBox.w * 0.45f, 4.f}, 2.f, schemeRgba(m, "colorOnSurface", 0.72f));
        fill(ui, {cardBox.right() - 20.f, cardBox.y + 5.f, 14.f, 8.f}, 4.f, schemeRgba(m, "primary"));
        circle(ui, cardBox.right() - 9.f, cardBox.y + 9.f, 2.6f, schemeRgba(m, "colorOnPrimary"));
        const Box trk{cardBox.x + 6.f, cardBox.y + 24.f, cardBox.w - 12.f, 3.5f};
        fill(ui, trk, 1.75f, schemeRgba(m, "surfaceContainerHigh"));
        fill(ui, {trk.x, trk.y, trk.w * 0.58f, trk.h}, 1.75f, schemeRgba(m, "primary"));
        circle(ui, trk.x + trk.w * 0.58f, trk.cy(), 4.f, schemeRgba(m, "primary"));
    }

    // Semantic pill chips inside body below card.
    const float pillsY = cardBox.bottom() + (full ? 8.f : 5.f);
    if (full) {
        const float px0 = rightBox.x + titleM;
        reg({px0, pillsY, 54, 20}, 10, "primary", "", 1.f);
        text(ui, "Apply", px0 + 27, pillsY + 13.f, {8.5f, 600}, schemeRgba(m, "colorOnPrimary"), Align::Center);

        reg({px0 + 60, pillsY, 54, 20}, 10, "secondaryContainer", "", 1.f);
        text(ui, "Tonal", px0 + 87, pillsY + 13.f, {8.5f, 500}, schemeRgba(m, "colorOnSecondaryContainer"), Align::Center);

        reg({px0 + 120, pillsY, 44, 20}, 10, "tertiaryContainer", "", 1.f);
        text(ui, "Tag", px0 + 142, pillsY + 13.f, {8.5f, 500}, schemeRgba(m, "colorOnTertiaryContainer"), Align::Center);

        const float pillsY2 = pillsY + 26.f;
        reg({px0, pillsY2, 64, 20}, 10, "primaryContainer", "", 1.f);
        text(ui, "Selected", px0 + 32, pillsY2 + 13.f, {8.5f, 500}, schemeRgba(m, "colorOnPrimaryContainer"), Align::Center);

        reg({px0 + 70, pillsY2, 62, 20}, 10, "errorContainer", "", 1.f);
        text(ui, "Warning", px0 + 101, pillsY2 + 13.f, {8.5f, 500}, schemeRgba(m, "colorOnErrorContainer"), Align::Center);

        const Box outPill{px0 + 138, pillsY2, 46, 20};
        reg(outPill, 10, bodyRole, "", 1.f);
        stroke(ui, outPill, 10, 1.f, schemeRgba(m, "outline"));
        text(ui, "Outline", outPill.cx(), pillsY2 + 13.f, {8.f, 500}, schemeRgba(m, "colorOnSurfaceVariant"), Align::Center);
    } else {
        const float px0 = rightBox.x + titleM;
        fill(ui, {px0, pillsY, 26, 9}, 4.5f, schemeRgba(m, "primary"));
        fill(ui, {px0 + 30, pillsY, 26, 9}, 4.5f, schemeRgba(m, "secondaryContainer"));
        fill(ui, {px0 + 60, pillsY, 22, 9}, 4.5f, schemeRgba(m, "tertiaryContainer"));
    }

    // Full preview extras: translucent side dock + notification card + snackbar.
    if (full) {
        const Box dock{area.right() - pad - dockW, area.y + pad, dockW, win.h};
        reg(dock, winR, "surface", "dock", dockA);
        stroke(ui, dock, winR, 0.8f, schemeRgba(m, "outlineVariant", 0.5f));
        const char *dockRoles[] = {"primaryContainer", "tertiaryContainer", "secondaryContainer", "errorContainer"};
        for (int i = 0; i < 4; ++i) {
            reg({dock.cx() - 14.f, dock.y + 10.f + float(i) * 32.f, 28, 24}, 8, dockRoles[i], "", 1.f);
        }
        reg({dock.cx() - 13.f, dock.bottom() - 34.f, 26, 24}, 12, "primary", "", 1.f);
        glyph(ui, "power_settings_new", dock.cx(), dock.bottom() - 22.f, 13, schemeRgba(m, "colorOnPrimary"));

        // Bottom Notification card
        const float notifW = std::max(140.f, (area.w - 2.f * pad - 10.f) * 0.56f);
        const Box notif{area.x + pad, area.bottom() - pad - bottomDockH, notifW, bottomDockH};
        reg(notif, 11.f, "surfaceContainerHigh", "card", popA);
        stroke(ui, notif, 11.f, 0.8f, schemeRgba(m, "outlineVariant", 0.5f));
        reg({notif.x + 10.f, notif.cy() - 11.f, 22.f, 22.f}, 11.f, "tertiary", "", 1.f);
        glyph(ui, "notifications", notif.x + 21.f, notif.cy(), 13, schemeRgba(m, "colorOnTertiary"));
        text(ui, "Theme live preview", notif.x + 40.f, notif.y + 17.f, {9.5f, 600}, schemeRgba(m, "colorOnSurface"));
        text(ui, "Click any element to edit its role", notif.x + 40.f, notif.y + 30.f, {8.f, 400}, schemeRgba(m, "colorOnSurfaceVariant"));

        // Bottom Snackbar
        const Box snack{notif.right() + 10.f, notif.y, area.right() - pad - notif.right() - 10.f, bottomDockH};
        reg(snack, 9.f, "inverseSurface", "", 1.f);
        text(ui, "Saved", snack.x + 12.f, snack.cy() + 3.5f, {9.5f, 500}, schemeRgba(m, "inverseOnSurface"));
        const Box undoB{snack.right() - 48.f, snack.cy() - 9.f, 38.f, 18.f};
        reg(undoB, 4.f, "inverseSurface", "", 1.f);
        text(ui, "Undo", undoB.cx(), snack.cy() + 3.5f, {9.5f, 700}, schemeRgba(m, "inversePrimary"), Align::Center);
    }

    c->restore();
}

void drawProfileColorTabs(Ui &ui, float x, float y, float w, float h, bool editDark, bool systemDark) {
    const auto &P = ui.pal();
    struct ModeTab { bool dark; const char *id; const char *label; const char *icon; };
    static constexpr ModeTab kTabs[] = {
        {false, "light", "Light mode", "light_mode"},
        {true, "dark", "Dark mode", "dark_mode"},
    };
    const float tabW = w / 2.f;
    const int selIdx = editDark ? 1 : 0;
    const float indX = ui.ease("appear/colorTab#x", x + float(selIdx) * tabW + 24.f, "standard", true);
    const float indW = std::max(48.f, tabW - 48.f);

    for (int i = 0; i < 2; ++i) {
        const Box tb{x + float(i) * tabW, y, tabW, h};
        const std::string hitId = std::string("appear/colorTab/") + kTabs[i].id;
        const bool sel = i == selIdx;
        const bool activeSys = systemDark == kTabs[i].dark;
        stateLayer(ui, hitId, tb, radiusSm, P.colorOnSurface, {.zoomHover = true});
        const auto fg = sel ? P.primary : P.colorOnSurfaceVariant;
        const std::string txt = activeSys ? (std::string(kTabs[i].label) + " • active") : std::string(kTabs[i].label);
        const Font f = sel ? type::titleSmall : type::bodyMedium;
        const float tw = textWidth(ui, txt, f);
        const float sx = tb.cx() - (18.f + 6.f + tw) / 2.f;
        glyph(ui, kTabs[i].icon, sx + 9.f, tb.cy(), 18, fg, sel ? 1.f : 0.f);
        text(ui, txt, sx + 24.f, midBaseline(ui, f, tb.y, tb.h), f, fg);
    }
    fill(ui, {indX, y + h - 3.f, indW, 3.f}, 1.5f, P.primary);
}

void drawVividHsvSlider(
    Ui &ui, const std::string &id, const std::string &title, const std::string &valueText,
    const SliderRange &range, const std::vector<Rg::Rgba> &stops, const std::vector<std::pair<float, std::string>> &ticks,
    float x, float &y, float w) {
    const auto &P = ui.pal();
    const float pad = 16.f;

    const PillSpec valSpec{.text = valueText, .compact = true, .enabled = false, .flags = 0};
    const float vw = pillWidth(ui, valSpec);
    rect(ui, {x + w - pad - vw, y + 8, vw, 22}, 11, P.secondaryContainer);
    label(ui, valueText, {x + w - pad - vw, y + 8, vw, 22}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);
    label(ui, title, {x + pad, y + 8, w - 2.f * pad - vw - 8.f, 22}, type::titleSmall, P.colorOnSurface);

    const float sbX = x + pad, sbY = y + 32.f, sbW = std::max(120.f, w - 2.f * pad), sbH = 26.f;
    const Box sb{sbX, sbY, sbW, sbH};
    const bool hov = ui.hit(id, sb, 0, kDrag | kGrabX);
    const bool prs = ui.pressed(id);
    const float ratio = range.to > range.from ? std::clamp((range.value - range.from) / (range.to - range.from), 0.f, 1.f) : 0.f;
    const float padX = 6.f, availW = sbW - 2.f * padX;
    const float th = ui.ease(id + "#th", (hov || prs) ? 12.f : 10.f, "quick");

    // Vivid linear gradient track
    fillGradientH(ui, {sbX + padX, sb.cy() - th / 2.f, availW, th}, th / 2.f, stops);
    stroke(ui, {sbX + padX, sb.cy() - th / 2.f, availW, th}, th / 2.f, 1.f, fade(P.outlineVariant, 0.45f));

    // Ringed thumb
    const float hx = sbX + padX + ratio * (availW - 20.f) + 10.f;
    const float hs = ui.ease(id + "#hs", prs ? 1.25f : (hov ? 1.1f : 1.f), "quick");
    circle(ui, hx, sb.cy(), 10.f * hs, P.surfaceContainerLowest);
    circle(ui, hx, sb.cy(), 7.f * hs, P.primary);

    // Ticks directly below track (clickable to snap to that value).
    const Font tf{10, 400};
    for (size_t i = 0; i < ticks.size(); ++i) {
        const float tr = range.to > range.from ? std::clamp((ticks[i].first - range.from) / (range.to - range.from), 0.f, 1.f) : 0.f;
        const float tw0 = textWidth(ui, ticks[i].second, tf);
        const float lx0 = std::clamp(tr * availW - tw0 / 2.f, -padX, availW + padX - tw0);
        char vbuf[32];
        std::snprintf(vbuf, sizeof vbuf, "%g", double(ticks[i].first));
        const std::string tickId = id + "/tick/" + vbuf;
        const bool tickHov = ui.hit(tickId, {sbX + padX + lx0 - 4.f, sb.cy() + 6.f, tw0 + 8.f, 18.f}, 4.f, kClick);
        const Font drawF{10, tickHov ? 700 : 400};
        const float tw = textWidth(ui, ticks[i].second, drawF);
        const float lx = std::clamp(tr * availW - tw / 2.f, -padX, availW + padX - tw);
        text(ui, ticks[i].second, sbX + padX + lx, sb.cy() + 18.f, drawF,
             tickHov ? P.primary : fade(P.colorOnSurfaceVariant, 0.78f));
    }
    y += 72.f;
}

void drawWallpaperTile(Ui &ui, const std::string &id, Box b, const sk_sp<SkImage> &img, const std::string &emptyText) {
    const auto &P = ui.pal();
    const bool hov = ui.hit(id, b, radiusMd, kClick);
    ui.tip(id, "Click to choose image");
    rect(ui, b, radiusMd, P.surfaceContainer, hov ? 1.5f : 1.f, hov ? P.primary : fade(P.outlineVariant, 0.45f));
    if (img) {
        auto *c = ui.canvas();
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(b.inset(1, 1).sk(), radiusMd - 1.f, radiusMd - 1.f), true);
        const float iw = float(img->width()), ih = float(img->height());
        if (iw > 0 && ih > 0) {
            const float sc = std::max(b.w / iw, b.h / ih);
            const float dw = iw * sc, dh = ih * sc;
            const SkRect dst = SkRect::MakeXYWH(b.cx() - dw / 2.f, b.cy() - dh / 2.f, dw, dh);
            SkPaint p;
            c->drawImageRect(img, dst, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &p);
        }
        if (hov) {
            SkPaint scrim;
            scrim.setColor(SkColorSetARGB(80, 0, 0, 0));
            c->drawRect(b.sk(), scrim);
        }
        c->restore();
    } else {
        glyph(ui, "wallpaper", b.cx(), b.cy() - 14.f, 34, P.colorOnSurfaceVariant);
        label(ui, emptyText, {b.x + 12.f, b.cy() + 12.f, b.w - 24.f, 20.f}, type::bodySmall, P.colorOnSurfaceVariant, Align::Center);
    }
    if (hov) {
        const PillSpec hSpec{.text = "Change", .icon = "folder_open", .variant = PillVariant::Filled, .compact = true};
        const float hw = pillWidth(ui, hSpec);
        pillButton(ui, id + "#btn", b.cx() - hw / 2.f, b.cy() - 14.f, hSpec);
    }
}

}  // namespace

// Vivid wallpaper backdrop (brandVivid gradient + glowing ambient bokeh orbs).
void drawVividBackdrop(Ui &ui, Box area, const palette::SchemeMap &m) {
    fillGradientH(ui, area, 0,
                  {schemeRgba(m, "brandVividStart"), schemeRgba(m, "brandVividMid"), schemeRgba(m, "brandVividEnd")},
                  {0.f, 0.55f, 1.f});
    circle(ui, area.x + area.w * 0.16f, area.y + area.h * 0.78f, area.h * 0.30f, {1, 1, 1, 0.24f});
    circle(ui, area.x + area.w * 0.62f, area.y + area.h * 0.16f, area.h * 0.18f, {0, 0, 0, 0.16f});
    circle(ui, area.x + area.w * 0.88f, area.y + area.h * 0.72f, area.h * 0.34f, {1, 1, 1, 0.18f});
}

sk_sp<SkImage> App::presetThumb(const std::string &path) {
    return getWallpaperThumb(path, 320, 180);
}

void App::syncAppearanceHsv() {
    const std::string key = std::string(colorEditDark_ ? "D/" : "L/") + colorRole_;
    const auto sch = resolvedAppearanceScheme(appearCfg_, colorEditDark_);
    palette::Rgb curRgb{0x80, 0x80, 0x80};
    if (const auto it = sch.find(colorRole_); it != sch.end()) palette::parseHex(it->second, curRgb);
    const auto hsv = palette::rgbToHsv(curRgb);
    if (hsv.s > 0.001f) colorH_ = hsv.h;
    else if (key != colorLoadedKey_) {
        palette::Rgb pRgb{0x67, 0x50, 0xA4};
        if (const auto pit = sch.find("primary"); pit != sch.end()) palette::parseHex(pit->second, pRgb);
        const auto pHsv = palette::rgbToHsv(pRgb);
        colorH_ = pHsv.s > 0.001f ? pHsv.h : 0.f;
    }
    colorLoadedKey_ = key;
    colorS_ = hsv.s;
    colorV_ = hsv.v;
}

SliderRange App::appearSliderRange(const std::string &k) const {
    if (k == "sweep") return {0.f, 90.f, 5.f, float(appearCfg_.gradientSweepDeg)};
    if (k == "contrast") return {0.f, 100.f, 5.f, float(appearCfg_.gradientContrastPct)};
    if (k == "hue") return {0.f, 359.f, 1.f, colorH_};
    if (k == "sat") return {0.f, 100.f, 1.f, colorS_ * 100.f};
    if (k == "val") return {0.f, 100.f, 1.f, colorV_ * 100.f};
    if (k.rfind("surf_", 0) == 0) {
        const std::string t = k.substr(5);
        return {0.f, 100.f, 1.f, float(std::lround(effectiveSurfaceOpacity(appearCfg_, t) * 100.0))};
    }
    return {0.f, 100.f, 1.f, 0.f};
}

void App::updateAppearSliderDraft(const std::string &k, float value) {
    const int iv = int(std::lround(value));
    if (k == "sweep") appearCfg_.gradientSweepDeg = std::clamp(iv, 0, 90);
    else if (k == "contrast") appearCfg_.gradientContrastPct = std::clamp(iv, 0, 100);
    else if (k == "hue" || k == "sat" || k == "val") {
        if (k == "hue") colorH_ = std::clamp(value, 0.f, 359.f);
        else if (k == "sat") colorS_ = std::clamp(value / 100.f, 0.f, 1.f);
        else colorV_ = std::clamp(value / 100.f, 0.f, 1.f);
        const std::string hex = palette::toHex(palette::hsvToRgb({colorH_, colorS_, colorV_}));
        auto &ov = colorEditDark_ ? appearCfg_.colorOverridesDark : appearCfg_.colorOverridesLight;
        ov[colorRole_] = hex;
    } else if (k.rfind("surf_", 0) == 0) {
        appearCfg_.surfaceOpacity[k.substr(5)] = std::clamp(iv, 0, 100);
    }
}

void App::saveAppearanceNow(bool applyDark, bool applyCursor) {
    if (readOnly_) {
        appearCfg_ = appearSaved_;
        syncAppearanceHsv();
        notify({Notice::Info, "Read-only mode: no system setting was changed."});
        return;
    }
    if (writeAppearanceConfig(appearCfg_)) {
        appearSaved_ = appearCfg_;
        stillwater::ui::Theme t;
        if (stillwater::ui::loadTheme(t)) {
            theme_ = std::move(t);
            themeStamp_ = stillwater::ui::themeStamp();
        }
        if (applyDark) applyDesktopDarkMode(appearCfg_.isDarkMode);
        if (applyCursor || applyDark) {
            if (applyCursor) {
                applyDesktopCursorSize(appearCfg_.cursorSize);
                wl_.pushCursorSize(uint32_t(std::clamp(appearCfg_.cursorSize, 24, 96)));
            }
            applyDesktopCursorTheme(effectiveCursorTheme(appearCfg_));
        }
        const auto tone = blurToneMille(appearCfg_.isDarkMode, appearCfg_.blurTonePct);
        wl_.pushBlur(appearCfg_.blurWindows, appearCfg_.blurPopouts, appearCfg_.blurDock,
                     uint32_t(appearCfg_.blurRadius), uint32_t(appearCfg_.blurPasses),
                     tone[0], tone[1], tone[2], uint32_t(std::clamp(appearCfg_.rimBoostPct, 0, 100) * 10));
    } else {
        notify({Notice::Error, "Could not save app_theme.json"});
    }
}

void App::commitAppearSlider(const std::string &k, float value) {
    updateAppearSliderDraft(k, value);
    saveAppearanceNow(false, false);
}

void App::appearance(float x, float &y, float w) {
    const auto &p = ui_.pal();
    const auto lightScheme = resolvedAppearanceScheme(appearCfg_, false);
    const auto darkScheme = resolvedAppearanceScheme(appearCfg_, true);

    // ── Section 1: Theme (Color scheme + Compact theme color) ──
    section("appearance", stillwater::i18n::tr("settings.section.appearance.appearance", "Light & dark"), x, y, w);
    {
        const float tileGap = 14.f;
        const float tileW = (w - 32.f - tileGap) / 2.f;
        const float tilesH = 162.f;
        const float rowH = 56.f;
        card({x, y, w, tilesH + rowH + 16.f});

        struct ModeTile { bool dark; const char *icon; };
        static constexpr ModeTile kModes[] = {{false, "light_mode"}, {true, "dark_mode"}};
        for (int i = 0; i < 2; ++i) {
            const Box tb{x + 16.f + float(i) * (tileW + tileGap), y + 14.f, tileW, tilesH - 16.f};
            const bool sel = appearCfg_.isDarkMode == kModes[i].dark;
            const std::string hid = std::string("appear/dark/") + (kModes[i].dark ? "1" : "0");
            rect(ui_, tb, 14.f, sel ? p.secondaryContainer : fade(p.surfaceVariant, 0.30f),
                 sel ? 2.f : 1.f, sel ? p.primary : fade(p.outlineVariant, 0.65f));
            stateLayer(ui_, hid, tb, 14.f, p.colorOnSurface, {.zoomHover = true});

            const Box winBox{tb.x + 10.f, tb.y + 10.f, tb.w - 20.f, tb.h - 44.f};
            drawAppWindowPreview(ui_, winBox, kModes[i].dark ? darkScheme : lightScheme,
                                 kModes[i].dark, appearCfg_, false, false, "", "");

            const float lblY = tb.bottom() - 28.f;
            const std::string modeLabel = kModes[i].dark ? stillwater::i18n::tr("settings.appearance.dark", "Dark")
                                                         : stillwater::i18n::tr("settings.appearance.light", "Light");
            glyph(ui_, kModes[i].icon, tb.x + 20.f, lblY + 12.f, 16, sel ? p.primary : p.colorOnSurfaceVariant);
            label(ui_, modeLabel, {tb.x + 34.f, lblY, tb.w - 64.f, 24.f},
                  sel ? type::titleSmall : type::bodyMedium,
                  sel ? p.colorOnSecondaryContainer : p.colorOnSurface);
            if (sel) glyph(ui_, "check_circle", tb.right() - 18.f, lblY + 12.f, 18, p.primary, 1.f);
        }
        drawDivider(ui_, x, y + tilesH + 8.f, w);

        const TimerSlot darkSlot = timerSlot(settingsd_.timers(), "darkMode");
        const PillSpec tBtn{.text = darkSlot.active ? darkSlot.badgeText : stillwater::i18n::tr("common.timer", "Timer"), .icon = "schedule",
                            .variant = darkSlot.active ? PillVariant::Tonal : PillVariant::Outlined, .compact = true,
                            .zoomHover = true, .enabled = darkSlot.available};
        const float tw = pillWidth(ui_, tBtn);
        const ListRowSpec tmSpec{
            .icon = "dark_mode",
            .text = stillwater::i18n::tr("settings.appearance.switchTemp", "Switch temporarily"),
            .supportingText = darkSlot.active ? darkSlot.note : stillwater::i18n::tr("settings.appearance.switchTemp.desc", "Use the other color scheme for a scheduled interval"),
            .trailingWidth = tw,
            .flags = kNoHover,
        };
        const Box slot = listRow(ui_, "appear/tmRow", {x + 4, y + tilesH + 12.f, w - 8, 56}, tmSpec);
        pillButton(ui_, "timer/darkMode", slot.x, slot.cy() - pillHeight(tBtn) / 2.f, tBtn);
        ui_.tip("timer/darkMode", darkSlot.note);
        y += tilesH + rowH + 16.f + 12.f;
    }

    // Compact Theme Color card
    {
        struct Seed { const char *name; const char *hex; };
        static constexpr Seed kSeeds[] = {
            {"Violet", "#6750A4"}, {"Blue", "#3F63C8"}, {"Teal", "#006A6A"},
            {"Green", "#3A6A1F"}, {"Amber", "#8B6000"}, {"Terracotta", "#9C4323"}, {"Rose", "#984061"},
        };
        static constexpr const char *kVariants[] = {"Tonal", "Vibrant", "Expressive", "Rainbow", "Fruit salad"};

        const bool wallHasSeed = !appearCfg_.wallpaperSeedColor.empty();
        const bool dimmedSwatches = appearCfg_.seedFromWallpaper && wallHasSeed;
        const float row1H = 52.f, row2H = 50.f, row3H = 98.f, row4H = 50.f;
        card({x, y, w, row1H + row2H + row3H + row4H});

        // Row 1: Compact Accent Swatches inline
        label(ui_, "Theme color", {x + 16.f, y + 14.f, 112.f, 24.f}, type::titleSmall, p.colorOnSurface);
        const float swGap = 10.f, swSize = 28.f;
        const float swStartX = x + 132.f;
        for (int i = 0; i < 7; ++i) {
            const float sx = swStartX + float(i) * (swSize + swGap);
            if (sx + swSize > x + w - 16.f) break;
            const Box sb{sx, y + 12.f, swSize, swSize};
            palette::Rgb sRgb{};
            palette::parseHex(kSeeds[i].hex, sRgb);
            const Rg::Rgba fillCol{sRgb.r / 255.f, sRgb.g / 255.f, sRgb.b / 255.f, dimmedSwatches ? 0.45f : 1.f};
            const bool sel = !dimmedSwatches && appearCfg_.seedColor == kSeeds[i].hex;
            const std::string hid = std::string("appear/seed/") + kSeeds[i].hex;
            const bool hov = ui_.hit(hid, sb, swSize / 2.f, kClick);
            ui_.tip(hid, kSeeds[i].name);
            fill(ui_, sb, swSize / 2.f, fillCol);
            if (sel || hov) stroke(ui_, sb, swSize / 2.f, sel ? 2.5f : 1.5f, p.colorOnSurface);
            if (sel) glyph(ui_, "check", sb.cx(), sb.cy(), 16, {1, 1, 1, 1});
        }

        // Row 2: Compact horizontal 5-style pills in one row
        drawDivider(ui_, x, y + row1H, w);
        const float stY = y + row1H + 7.f;
        const float stGap = 8.f;
        const float stW = (w - 32.f - 4.f * stGap) / 5.f;
        const palette::Style curStyle = appearanceStyle(appearCfg_);
        const std::string effSeed = effectiveSeedColor(appearCfg_);
        for (int v = 0; v < 5; ++v) {
            const Box vb{x + 16.f + float(v) * (stW + stGap), stY, stW, 36.f};
            const bool sel = appearCfg_.paletteVariant == v;
            const std::string hid = "appear/variant/" + std::to_string(v);
            rect(ui_, vb, 10.f, sel ? p.secondaryContainer : fade(p.surfaceVariant, 0.25f),
                 sel ? 1.5f : 1.f, sel ? p.primary : fade(p.outlineVariant, 0.55f));
            stateLayer(ui_, hid, vb, 10.f, p.colorOnSurface, {.zoomHover = true});

            const auto trio = palette::variantHues(effSeed, appearCfg_.isDarkMode, curStyle, static_cast<palette::Variant>(v));
            const float dotsX = vb.x + 8.f;
            for (int d = 2; d >= 0; --d) {
                palette::Rgb drgb{};
                palette::parseHex(trio[size_t(d)], drgb);
                const float cx = dotsX + float(d) * 7.f + 6.f;
                circle(ui_, cx, vb.cy(), 6.5f, sel ? p.secondaryContainer : mix(p.windowCard, p.surfaceVariant, 0.25f));
                circle(ui_, cx, vb.cy(), 5.f, {drgb.r / 255.f, drgb.g / 255.f, drgb.b / 255.f, 1.f});
            }
            const float txtX = dotsX + 31.f;
            text(ui_, elided(ui_, kVariants[v], type::labelSmall, std::max(10.f, vb.right() - txtX - 6.f)),
                 txtX, midBaseline(ui_, type::labelSmall, vb.y, vb.h), type::labelSmall,
                 sel ? p.colorOnSecondaryContainer : p.colorOnSurface);
        }

        // Row 3: Compact Gradient bar + side-by-side Sweep & Contrast sliders
        drawDivider(ui_, x, y + row1H + row2H, w);
        const float grY = y + row1H + row2H;
        const auto &curScheme = appearCfg_.isDarkMode ? darkScheme : lightScheme;
        label(ui_, "Accent gradient", {x + 16.f, grY + 8.f, 140.f, 22.f}, type::titleSmall, p.colorOnSurface);
        fillGradientH(ui_, {x + w - 16.f - 180.f, grY + 10.f, 180.f, 18.f}, 9.f,
                      {schemeRgba(curScheme, "brandStart"), schemeRgba(curScheme, "brandMid"), schemeRgba(curScheme, "brandEnd")},
                      {0.f, 0.5f, 1.f});
        stroke(ui_, {x + w - 16.f - 180.f, grY + 10.f, 180.f, 18.f}, 9.f, 0.8f, fade(p.outlineVariant, 0.5f));

        const float halfW = (w - 48.f) / 2.f;
        auto drawHalfSlider = [&](const std::string &id, const std::string &lbl, const std::string &valTxt,
                                  const SliderRange &r, float sx, float sy, const std::function<std::string(float)> &fmt) {
            label(ui_, lbl, {sx, sy, halfW - 64.f, 20.f}, type::labelMedium, p.colorOnSurfaceVariant);
            label(ui_, valTxt, {sx + halfW - 64.f, sy, 64.f, 20.f}, type::labelSmall, p.primary, Align::Right);
            seekBar(ui_, id, {sx, sy + 20.f, halfW, 24.f}, {
                .range = r, .scaleStep = r.to / 2.f, .scaleShown = true, .scaleAlways = true, .scaleText = fmt,
            });
        };
        drawHalfSlider("appear/slider/sweep", "Color sweep",
                       appearCfg_.gradientSweepDeg == 0 ? "Single" : ("±" + std::to_string(appearCfg_.gradientSweepDeg) + "°"),
                       {0.f, 90.f, 5.f, float(appearCfg_.gradientSweepDeg)}, x + 16.f, grY + 34.f,
                       [](float v) { return v < 1.f ? std::string("0°") : (std::to_string(int(std::lround(v))) + "°"); });
        drawHalfSlider("appear/slider/contrast", "Gradient contrast",
                       std::to_string(appearCfg_.gradientContrastPct) + "%",
                       {0.f, 100.f, 5.f, float(appearCfg_.gradientContrastPct)}, x + 32.f + halfW, grY + 34.f,
                       [](float v) { return std::to_string(int(std::lround(v))) + "%"; });

        // Row 4: Match wallpaper toggle
        drawDivider(ui_, x, y + row1H + row2H + row3H, w);
        const float wY = y + row1H + row2H + row3H;
        const std::string wallDesc = wallHasSeed ? "Take accent hue from the current wallpaper" : "No strong wallpaper hue available";
        const Box slot = listRow(ui_, "appear/seedWall", {x + 4, wY + 2, w - 8, 46}, {
            .icon = "wallpaper",
            .text = "Match wallpaper",
            .supportingText = wallDesc,
            .enabled = wallHasSeed,
            .trailingWidth = kSwitchW + 28.f,
            .flags = wallHasSeed ? kClick : 0u,
        });
        if (wallHasSeed) {
            palette::Rgb wrgb{};
            palette::parseHex(appearCfg_.wallpaperSeedColor, wrgb);
            circle(ui_, slot.x + 8.f, slot.cy(), 9.f, {wrgb.r / 255.f, wrgb.g / 255.f, wrgb.b / 255.f, 1.f});
        }
        toggleSwitch(ui_, "appear/seedWall/sw", slot.x + 28.f, slot.cy() - kSwitchH / 2.f,
                     appearCfg_.seedFromWallpaper && wallHasSeed, wallHasSeed, false);
        y += row1H + row2H + row3H + row4H + 16.f;
    }

    // ── Section 2: Wallpaper ──
    section("wallpaper", "Wallpaper", x, y, w);
    {
        if (wpCachedPath_[0] != appearCfg_.wallpaperPath || !wpImg_[0]) {
            wpCachedPath_[0] = appearCfg_.wallpaperPath;
            wpImg_[0] = getWallpaperThumb(appearCfg_.wallpaperPath, 640, 360);
        }
        if (wpCachedPath_[1] != appearCfg_.darkWallpaperPath || !wpImg_[1]) {
            wpCachedPath_[1] = appearCfg_.darkWallpaperPath;
            wpImg_[1] = getWallpaperThumb(appearCfg_.darkWallpaperPath, 640, 360);
        }

        const float imgH = std::round(std::clamp((w - 48.f) * 9.f / 32.f, 110.f, 160.f));
        const float tileW = (w - 48.f) / 2.f;
        const float pathH = 70.f;
        card({x, y, w, imgH + pathH + 54.f});
        label(ui_, "Desktop wallpapers", {x + 16.f, y + 12.f, w - 32.f, 22.f}, type::titleSmall, p.colorOnSurface);

        drawWallpaperTile(ui_, "appear/wpTile", {x + 16.f, y + 40.f, tileW, imgH}, wpImg_[0], "Default background");
        drawWallpaperTile(ui_, "appear/dwpTile", {x + 32.f + tileW, y + 40.f, tileW, imgH}, wpImg_[1], "Same as light mode");

        const float py0 = y + 40.f + imgH + 8.f;
        const float py1 = py0 + 26.f;

        // Light mode slot
        label(ui_, appearCfg_.wallpaperPath.empty() ? "Light: Built-in gradient" : ("Light: " + elided(ui_, appearCfg_.wallpaperPath, type::bodySmall, tileW)),
              {x + 16.f, py0, tileW, 20.f}, type::bodySmall, p.colorOnSurfaceVariant);

        const PillSpec wpChooseSpec{.text = "Choose image…", .icon = "image", .variant = PillVariant::Filled, .compact = true, .zoomHover = true};
        pillButton(ui_, "appear/wpChoose", x + 16.f, py1, wpChooseSpec);
        if (!appearCfg_.wallpaperPath.empty()) {
            const PillSpec cSpec{.text = "Clear", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            pillButton(ui_, "appear/wpClear", x + 16.f + pillWidth(ui_, wpChooseSpec) + 8.f, py1, cSpec);
        }

        // Dark mode slot
        const float rx = x + 32.f + tileW;
        label(ui_, appearCfg_.darkWallpaperPath.empty() ? "Dark: Follows light mode" : ("Dark: " + elided(ui_, appearCfg_.darkWallpaperPath, type::bodySmall, tileW)),
              {rx, py0, tileW, 20.f}, type::bodySmall, p.colorOnSurfaceVariant);

        const PillSpec dwpChooseSpec{.text = "Choose image…", .icon = "dark_mode", .variant = PillVariant::Filled, .compact = true, .zoomHover = true};
        pillButton(ui_, "appear/dwpChoose", rx, py1, dwpChooseSpec);
        if (!appearCfg_.darkWallpaperPath.empty()) {
            const PillSpec dSpec{.text = "Use same", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            pillButton(ui_, "appear/dwpClear", rx + pillWidth(ui_, dwpChooseSpec) + 8.f, py1, dSpec);
        }

        y += imgH + pathH + 54.f + 16.f;

        // ── The wallpaper generator (stillwater-wallpaper-viewer): the default wallpaper ──
        {
            const float genH = 72.f;
            card({x, y, w, genH});
            glyph(ui_, "landscape", x + 32.f, y + genH / 2.f, 26, p.primary);
            const PillSpec genSpec{.text = "Open generator", .icon = "auto_awesome", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
            const float gw = pillWidth(ui_, genSpec);
            label(ui_, "Coastline generator", {x + 60.f, y + 14.f, w - gw - 92.f, 22.f}, type::titleSmall, p.colorOnSurface);
            label(ui_, "The default wallpaper: drawn for this screen, rounded like your windows, with a day and a night",
                  {x + 60.f, y + 36.f, w - gw - 92.f, 18.f}, type::bodySmall, p.colorOnSurfaceVariant);
            pillButton(ui_, "appear/wpGenerate", x + w - 16.f - gw, y + (genH - 32.f) / 2.f, genSpec);
            y += genH + 16.f;
        }

        // ── Presets Grid: System Wallpapers ──
        if (!wpPresets_.empty()) {
            const int cols = (w >= 540.f) ? 4 : (w >= 380.f ? 3 : 2);
            const float gap = 12.f;
            const float gridPad = 16.f;
            const float colW = (w - 2.f * gridPad - float(cols - 1) * gap) / float(cols);
            const float thumbH = std::round(colW * 9.f / 16.f);
            const float itemH = thumbH + 26.f;
            const int rows = int((wpPresets_.size() + size_t(cols - 1)) / size_t(cols));
            const float gridCardH = 48.f + float(rows) * (itemH + gap) + 42.f;

            card({x, y, w, gridCardH});
            label(ui_, "System wallpapers", {x + 16.f, y + 12.f, w - 32.f, 22.f}, type::titleSmall, p.colorOnSurface);
            label(ui_, "Choose from built-in Fedora and theme wallpapers", {x + 16.f, y + 30.f, w - 32.f, 16.f}, type::bodySmall, p.colorOnSurfaceVariant);

            float gy = y + 54.f;
            for (size_t i = 0; i < wpPresets_.size(); ++i) {
                const int col = int(i % size_t(cols));
                const int row = int(i / size_t(cols));
                const float gx = x + gridPad + float(col) * (colW + gap);
                const float cy = gy + float(row) * (itemH + gap);
                const Box tb{gx, cy, colW, thumbH};
                const auto &preset = wpPresets_[i];
                const bool active = (appearCfg_.wallpaperPath == preset.path);
                const std::string pid = "appear/preset/" + std::to_string(i);
                const bool hov = ui_.hit(pid, {gx, cy, colW, itemH}, 8.f, kClick);
                ui_.tip(pid, preset.name);

                const auto tImg = presetThumb(preset.thumbPath.empty() ? preset.path : preset.thumbPath);
                rect(ui_, tb, 8.f, p.surfaceContainer, active ? 2.f : (hov ? 1.5f : 1.f), active ? p.primary : (hov ? p.primary : fade(p.outlineVariant, 0.4f)));
                if (tImg) {
                    auto *c = ui_.canvas();
                    c->save();
                    c->clipRRect(SkRRect::MakeRectXY(tb.inset(active ? 2.f : 1.f, active ? 2.f : 1.f).sk(), 7.f, 7.f), true);
                    const float iw = float(tImg->width()), ih = float(tImg->height());
                    if (iw > 0 && ih > 0) {
                        const float sc = std::max(tb.w / iw, tb.h / ih);
                        const float dw = iw * sc, dh = ih * sc;
                        const SkRect dst = SkRect::MakeXYWH(tb.cx() - dw / 2.f, tb.cy() - dh / 2.f, dw, dh);
                        SkPaint paint;
                        c->drawImageRect(tImg, dst, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
                    }
                    c->restore();
                } else {
                    glyph(ui_, "wallpaper", tb.cx(), tb.cy(), 22, fade(p.colorOnSurfaceVariant, 0.35f));
                }

                if (active) {
                    const float badgeR = 10.f;
                    circle(ui_, tb.right() - badgeR - 4.f, tb.y + badgeR + 4.f, badgeR, p.primary);
                    glyph(ui_, "check", tb.right() - badgeR - 4.f, tb.y + badgeR + 4.f, 13, p.colorOnPrimary);
                }

                if (!preset.darkPath.empty()) {
                    circle(ui_, tb.x + 12.f, tb.y + 12.f, 8.f, fade(p.surfaceContainerHighest, 0.85f));
                    glyph(ui_, "dark_mode", tb.x + 12.f, tb.y + 12.f, 10, p.colorOnSurface);
                }

                label(ui_, preset.name, {gx + 2.f, cy + thumbH + 4.f, colW - 4.f, 18.f}, type::labelSmall, active ? p.primary : p.colorOnSurface, Align::Center);
            }

            const float by = gy + float(rows) * (itemH + gap) + 6.f;
            const PillSpec browseSpec{.text = "Browse file from disk…", .icon = "folder_open", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
            pillButton(ui_, "appear/wpChoose", x + 16.f, by, browseSpec);

            y += gridCardH + 16.f;
        }
    }

    styleCard(x, y, w);

    // ── Section 3: Colors (Vivid + Light/Dark Tabbed + In-App Preview) ──
    section("color", "Colors", x, y, w);
    const auto &editScheme = colorEditDark_ ? darkScheme : lightScheme;
    const auto &overrides = colorEditDark_ ? appearCfg_.colorOverridesDark : appearCfg_.colorOverridesLight;

    // Card 1: Mode Tabs + Vivid Interactive In-App Preview
    {
        const float tabH = 48.f;
        const float pvH = std::round(std::clamp((w - 32.f) * 0.44f, 240.f, 286.f));
        const float footerH = overrides.empty() ? 16.f : 52.f;
        card({x, y, w, tabH + pvH + 16.f + footerH});

        drawProfileColorTabs(ui_, x, y, w, tabH, colorEditDark_, appearCfg_.isDarkMode);
        drawDivider(ui_, x, y + tabH - 1.f, w);

        const Box pvBox{x + 16.f, y + tabH + 14.f, w - 32.f, pvH};
        drawAppWindowPreview(ui_, pvBox, editScheme, colorEditDark_, appearCfg_, true, true, colorRole_, colorSurface_);
        stroke(ui_, pvBox, 12.f, 1.f, fade(p.outlineVariant, 0.55f));

        if (!overrides.empty()) {
            const float fy = y + tabH + 14.f + pvH + 10.f;
            const std::string modeNm = colorEditDark_ ? "dark" : "light";
            const std::string msg = std::to_string(overrides.size()) + " edited " + modeNm +
                                    (overrides.size() == 1 ? " color" : " colors") + " — click any window element to inspect";
            label(ui_, msg, {x + 16.f, fy, w - 160.f, 32.f}, type::bodySmall, p.colorOnSurfaceVariant);
            const PillSpec rst{.text = "Reset " + modeNm, .icon = "restart_alt", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
            const float rw = pillWidth(ui_, rst);
            pillButton(ui_, "appear/resetMode", x + w - 16.f - rw, fy, rst);
        }
        y += tabH + pvH + 16.f + footerH + 12.f;
    }

    // Card 2: Vivid HSV Role Editor + Color Role Swatch Grid
    {
        struct RoleGroup { const char *title; std::vector<const char *> roles; };
        static const RoleGroup kGroups[] = {
            {"Primary", {"primary", "colorOnPrimary", "primaryContainer", "colorOnPrimaryContainer"}},
            {"Secondary", {"secondary", "colorOnSecondary", "secondaryContainer", "colorOnSecondaryContainer"}},
            {"Tertiary", {"tertiary", "colorOnTertiary", "tertiaryContainer", "colorOnTertiaryContainer"}},
            {"Error", {"errorColor", "colorOnError", "errorContainer", "colorOnErrorContainer"}},
            {"Surfaces", {"background", "colorOnBackground", "surface", "surfaceDim", "surfaceBright", "surfaceVariant",
                          "colorOnSurface", "colorOnSurfaceVariant", "surfaceContainerLowest", "surfaceContainerLow",
                          "surfaceContainer", "surfaceContainerHigh", "surfaceContainerHighest"}},
            {"Outline & inverse", {"outline", "outlineVariant", "inverseSurface", "inverseOnSurface", "inversePrimary"}},
            {"Brand gradient", {"brandStart", "brandMid", "brandEnd", "brandVividStart", "brandVividMid", "brandVividEnd"}},
        };

        const int cols = std::max(4, int((w - 24.f) / 90.f));
        float gridH = 16.f;
        for (const auto &g : kGroups) {
            const int rows = (int(g.roles.size()) + cols - 1) / cols;
            gridH += 22.f + float(rows) * 66.f + 8.f;
        }
        const float editorH = 68.f + 3.f * 72.f + 8.f;
        card({x, y, w, editorH + gridH});

        float cy = y;
        const bool isOver = overrides.contains(colorRole_);
        const palette::Rgb curRgb = palette::hsvToRgb({colorH_, colorS_, colorV_});
        const std::string hexStr = palette::toHex(curRgb);
        const std::string modeTag = colorEditDark_ ? "Dark" : "Light";

        // Selected role header
        const Box swatchBox{x + 16.f, cy + 16.f, 52.f, 34.f};
        fill(ui_, swatchBox, 10.f, {curRgb.r / 255.f, curRgb.g / 255.f, curRgb.b / 255.f, 1.f});
        stroke(ui_, swatchBox, 10.f, 1.5f, p.outlineVariant);

        const PillSpec hexPill{.text = hexStr, .compact = true, .enabled = false, .flags = 0};
        const float hw = pillWidth(ui_, hexPill);
        const PillSpec rstRole{.text = "Reset", .icon = "restart_alt", .variant = PillVariant::Outlined, .compact = true, .zoomHover = true, .enabled = isOver};
        const float rrw = pillWidth(ui_, rstRole);
        const float btnsX = x + w - 16.f - hw - (isOver ? rrw + 8.f : 0.f);
        rect(ui_, {x + w - 16.f - hw, cy + 18.f, hw, 28.f}, 14.f, p.secondaryContainer);
        label(ui_, hexStr, {x + w - 16.f - hw, cy + 18.f, hw, 28.f}, type::labelSmall, p.colorOnSecondaryContainer, Align::Center);
        if (isOver) pillButton(ui_, "appear/resetRole", btnsX, cy + 16.f, rstRole);

        label(ui_, prettyRoleLabel(colorRole_), {x + 80.f, cy + 12.f, std::max(80.f, btnsX - x - 88.f), 22.f}, type::titleMedium, p.colorOnSurface);
        label(ui_, modeTag + " · " + colorRole_ + (isOver ? " · custom" : " · from theme seed"),
              {x + 80.f, cy + 34.f, std::max(80.f, btnsX - x - 88.f), 18.f}, type::bodySmall, p.colorOnSurfaceVariant);
        cy += 64.f;

        // 3 Vivid Gradient Sliders (Hue, Saturation, Brightness)
        const std::vector<Rg::Rgba> hueStops = {
            {1, 0, 0, 1}, {1, 1, 0, 1}, {0, 1, 0, 1}, {0, 1, 1, 1}, {0, 0, 1, 1}, {1, 0, 1, 1}, {1, 0, 0, 1},
        };
        const auto satZero = palette::hsvToRgb({colorH_, 0.f, std::max(0.2f, colorV_)});
        const auto satFull = palette::hsvToRgb({colorH_, 1.f, std::max(0.2f, colorV_)});
        const auto valFull = palette::hsvToRgb({colorH_, colorS_, 1.f});
        auto rgbToRgba = [](palette::Rgb c) -> Rg::Rgba { return {c.r / 255.f, c.g / 255.f, c.b / 255.f, 1.f}; };

        drawVividHsvSlider(ui_, "appear/slider/hue", "Hue", std::to_string(int(std::lround(colorH_))) + "°",
                           {0.f, 359.f, 1.f, colorH_}, hueStops,
                           {{0, "0°"}, {60, "60°"}, {120, "120°"}, {180, "180°"}, {240, "240°"}, {300, "300°"}, {359, "359°"}},
                           x, cy, w);
        drawVividHsvSlider(ui_, "appear/slider/sat", "Saturation", std::to_string(int(std::lround(colorS_ * 100.f))) + "%",
                           {0.f, 100.f, 1.f, colorS_ * 100.f}, {rgbToRgba(satZero), rgbToRgba(satFull)},
                           {{0, "0%"}, {25, "25%"}, {50, "50%"}, {75, "75%"}, {100, "100%"}},
                           x, cy, w);
        drawVividHsvSlider(ui_, "appear/slider/val", "Brightness", std::to_string(int(std::lround(colorV_ * 100.f))) + "%",
                           {0.f, 100.f, 1.f, colorV_ * 100.f}, {{0, 0, 0, 1}, rgbToRgba(valFull)},
                           {{0, "0%"}, {25, "25%"}, {50, "50%"}, {75, "75%"}, {100, "100%"}},
                           x, cy, w);

        drawDivider(ui_, x, cy + 4.f, w);
        cy += 16.f;

        // Role Swatches Grid
        const float cellW = (w - 32.f - float(cols - 1) * 8.f) / float(cols);
        for (const auto &g : kGroups) {
            label(ui_, g.title, {x + 16.f, cy, w - 32.f, 20.f}, type::labelMedium, p.colorOnSurfaceVariant);
            cy += 22.f;
            for (size_t i = 0; i < g.roles.size(); ++i) {
                const int col = int(i) % cols, row = int(i) / cols;
                const float rx = x + 16.f + float(col) * (cellW + 8.f);
                const float ry = cy + float(row) * 66.f;
                const std::string role = g.roles[i];
                const bool sel = role == colorRole_;
                const bool edited = overrides.contains(role);
                const Box chipBox{rx, ry, cellW, 36.f};
                const Rg::Rgba fillCol = schemeRgba(editScheme, role);

                const std::string hid = "appear/role/" + role;
                const bool hov = ui_.hit(hid, {rx, ry, cellW, 60.f}, 8.f, kClick);
                fill(ui_, chipBox, 9.f, fillCol);
                stroke(ui_, chipBox, 9.f, sel ? 2.5f : (hov ? 1.5f : 1.f), sel ? p.primary : (hov ? p.colorOnSurface : fade(p.outlineVariant, 0.7f)));
                if (edited) {
                    circle(ui_, chipBox.right() - 8.f, chipBox.y + 8.f, 4.f, {1, 1, 1, 1});
                    circle(ui_, chipBox.right() - 8.f, chipBox.y + 8.f, 2.5f, p.primary);
                }
                const std::string lbl = elided(ui_, prettyRoleLabel(role), {10, sel ? 700 : 400}, cellW - 2.f);
                text(ui_, lbl, chipBox.cx(), ry + 50.f, {10, sel ? 700 : 400},
                     sel ? p.primary : p.colorOnSurfaceVariant, Align::Center);
            }
            const int rows = (int(g.roles.size()) + cols - 1) / cols;
            cy += float(rows) * 66.f + 8.f;
        }
        y += editorH + gridH + 12.f;
    }
}

}  // namespace settings
