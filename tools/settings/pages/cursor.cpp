#include "app.hpp"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include <algorithm>
#include <cmath>

namespace settings {
using namespace kit;

namespace {

void drawDivider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + 16, y, w - 32, 1}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

void drawCursorPreviewBox(Ui &ui, Box b, const sk_sp<SkImage> &img, int displayPx) {
    const auto &P = ui.pal();
    rect(ui, b, 10.f, P.surfaceContainerHigh, 1.f, fade(P.outlineVariant, 0.55f));
    if (!img) {
        glyph(ui, "arrow_selector_tool", b.cx(), b.cy(), std::clamp(float(displayPx) * 0.72f, 16.f, b.h - 8.f), P.colorOnSurfaceVariant);
        return;
    }
    const float maxSide = std::max(12.f, std::min(b.w, b.h) - 8.f);
    const float target = std::clamp(float(displayPx), 16.f, maxSide);
    const float iw = float(img->width()), ih = float(img->height());
    const float scale = target / std::max(1.f, std::max(iw, ih));
    const float dw = iw * scale, dh = ih * scale;
    const SkRect dst = SkRect::MakeXYWH(b.cx() - dw * 0.5f, b.cy() - dh * 0.5f, dw, dh);
    SkPaint paint;
    paint.setAntiAlias(true);
    ui.canvas()->drawImageRect(img, dst, SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
}

}  // namespace

void App::refreshCursorThemes() {
    cursorThemes_ = discoverCursorThemes();
    cursorPreviews_.clear();
    cursorThemesLoaded_ = true;
}

sk_sp<SkImage> App::cursorPreview(const CursorThemeInfo &t) {
    if (auto it = cursorPreviews_.find(t.id); it != cursorPreviews_.end()) return it->second;
    sk_sp<SkImage> img = loadCursorThemePreview(t.dirPath, 32);
    cursorPreviews_[t.id] = img;
    return img;
}

SliderRange App::cursorSliderRange(const std::string &k) const {
    if (k == "size") return {24.f, 96.f, 4.f, float(appearCfg_.cursorSize)};
    return {0.f, 100.f, 1.f, 0.f};
}

void App::updateCursorSliderDraft(const std::string &k, float value) {
    if (k == "size") appearCfg_.cursorSize = std::clamp(int(std::lround(value)), 24, 96);
}

void App::commitCursorSlider(const std::string &k, float value) {
    updateCursorSliderDraft(k, value);
    if (k == "size") saveAppearanceNow(false, true);
}

void App::cursorPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    if (!cursorThemesLoaded_) refreshCursorThemes();

    const std::string activeId = effectiveCursorTheme(appearCfg_);
    const std::string lightActive = appearCfg_.cursorTheme;
    const std::string darkActive = !appearCfg_.darkCursorTheme.empty() ? appearCfg_.darkCursorTheme : appearCfg_.cursorTheme;

    const CursorThemeInfo *activeInfo = nullptr;
    for (const auto &t : cursorThemes_) {
        if (t.id == activeId) {
            activeInfo = &t;
            break;
        }
    }

    // ── Section 1: Size ──
    section("cursor", "Size", x, y, w);
    {
        const float cardH = 112.f;
        card({x, y, w, cardH});

        const Box pvBox{x + 16.f, y + 14.f, 52.f, 52.f};
        const int previewPx = int(std::round(20.f + (float(appearCfg_.cursorSize - 24) / 72.f) * 24.f));
        drawCursorPreviewBox(ui_, pvBox, activeInfo ? cursorPreview(*activeInfo) : nullptr, previewPx);

        const std::string curTxt = std::to_string(appearCfg_.cursorSize) + " px";
        const PillSpec vp{.text = curTxt, .compact = true, .enabled = false, .flags = 0};
        const float vw = pillWidth(ui_, vp);
        rect(ui_, {x + w - 16.f - vw, y + 16.f, vw, 22.f}, 11.f, P.secondaryContainer);
        label(ui_, curTxt, {x + w - 16.f - vw, y + 16.f, vw, 22.f}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);

        const float tl = pvBox.right() + 14.f;
        const float tw = std::max(80.f, x + w - 16.f - vw - tl - 8.f);
        label(ui_, "Cursor size", {tl, y + 16.f, tw, 22.f}, type::titleSmall, P.colorOnSurface);
        label(ui_, "Pointer size across the desktop and applications", {tl, y + 36.f, tw, 18.f}, type::bodySmall, P.colorOnSurfaceVariant);

        seekBar(ui_, "cursor/slider/size", {x + 16.f, y + 74.f, std::max(120.f, w - 32.f), 26.f}, {
            .range = {24.f, 96.f, 4.f, float(appearCfg_.cursorSize)},
            .scaleUnit = " px",
            .scaleStep = 12.f,
            .scaleShown = true,
            .scaleAlways = true,
        });
        y += cardH + 20.f;
    }

    // ── Section 2: Theme (Light & Dark columns) ──
    {
        sectionY_["cursor_theme"] = y - 64.f;
        label(ui_, "Theme", {x + 4, y, w - 140.f, 32}, type::titleMedium, P.primary);
        const PillSpec refSpec{.text = "Refresh", .icon = "refresh", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        const float rw = pillWidth(ui_, refSpec);
        pillButton(ui_, "cursor/refresh", x + w - rw - 4.f, y + 2.f, refSpec);
        y += 32.f;
        label(ui_, "Light mode sets both modes; click in the Dark column to override dark mode.",
              {x + 4, y, w - 8, 20.f}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 28.f;
    }

    if (cursorThemes_.empty()) {
        card({x, y, w, 72.f});
        row("cursor/empty", "No cursor themes found", "Checked ~/.local/share/icons, ~/.icons, and /usr/share/icons", "info", x, y, w);
        y += 24.f;
        return;
    }

    const float hdrH = 44.f;
    const float rowH = 60.f;
    const float cardH = hdrH + 1.f + float(cursorThemes_.size()) * rowH + float(cursorThemes_.size() - 1) + 8.f;
    card({x, y, w, cardH});

    const float colW = (w - 1.f) * 0.5f;
    const float splitX = x + colW;

    // Column headers
    auto drawColHeader = [&](float cx, bool darkCol, bool isCurrent) {
        glyph(ui_, darkCol ? "dark_mode" : "light_mode", cx + 22.f, y + hdrH * 0.5f, 18.f, P.primary);
        label(ui_, darkCol ? "Dark mode" : "Light mode", {cx + 38.f, y + 10.f, colW - 110.f, 24.f}, type::titleSmall, P.colorOnSurface);
        if (isCurrent) {
            const PillSpec curPill{.text = "Current", .compact = true, .enabled = false, .flags = 0};
            const float pw = pillWidth(ui_, curPill);
            const float px = cx + colW - 14.f - pw;
            rect(ui_, {px, y + 11.f, pw, 22.f}, 11.f, P.secondaryContainer);
            label(ui_, "Current", {px, y + 11.f, pw, 22.f}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);
        }
    };
    drawColHeader(x, false, !appearCfg_.isDarkMode);
    drawColHeader(splitX + 1.f, true, appearCfg_.isDarkMode);
    fill(ui_, {splitX, y + 8.f, 1.f, cardH - 16.f}, 0, fade(P.outlineVariant, 0.35f));
    fill(ui_, {x + 12.f, y + hdrH, w - 24.f, 1.f}, 0, fade(P.outlineVariant, 0.45f));

    float ry = y + hdrH + 5.f;
    for (size_t i = 0; i < cursorThemes_.size(); ++i) {
        const auto &t = cursorThemes_[i];
        const sk_sp<SkImage> pv = cursorPreview(t);
        const std::string sub = (t.name != t.id) ? t.id : (t.userLocal ? "User theme" : "System theme");

        auto drawCell = [&](float cx, const std::string &modeKey, bool selected) {
            const Box cellBox{cx + 4.f, ry, colW - 8.f, rowH};
            const bool hov = ui_.hit("cursor/theme/" + modeKey + "/" + t.id, cellBox, 10.f, kClick);
            if (selected) {
                fill(ui_, cellBox.inset(4.f, 3.f), 10.f, fade(P.secondaryContainer, hov ? 0.85f : 0.65f));
            } else if (hov) {
                fill(ui_, cellBox.inset(4.f, 3.f), 10.f, fade(P.colorOnSurface, 0.06f));
            }

            const Box pvBox{cx + 14.f, ry + 12.f, 36.f, 36.f};
            drawCursorPreviewBox(ui_, pvBox, pv, 24);

            const float tx = pvBox.right() + 10.f;
            const float tw = std::max(40.f, cx + colW - 40.f - tx);
            label(ui_, t.name, {tx, ry + 11.f, tw, 20.f}, type::titleSmall,
                  selected ? P.colorOnSecondaryContainer : P.colorOnSurface);
            label(ui_, sub, {tx, ry + 31.f, tw, 18.f}, type::bodySmall,
                  selected ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant);

            if (selected) {
                rect(ui_, {cx + colW - 32.f, ry + 20.f, 20.f, 20.f}, 10.f, P.primary);
                glyph(ui_, "check", cx + colW - 22.f, ry + 30.f, 14.f, P.colorOnPrimary);
            } else {
                stroke(ui_, {cx + colW - 31.f, ry + 21.f, 18.f, 18.f}, 9.f, 1.5f, fade(P.outline, 0.65f));
            }
        };

        drawCell(x, "light", !lightActive.empty() && lightActive == t.id);
        drawCell(splitX + 1.f, "dark", !darkActive.empty() && darkActive == t.id);

        ry += rowH;
        if (i + 1 < cursorThemes_.size()) {
            drawDivider(ui_, x, ry, w);
            ry += 1.f;
        }
    }
    y += cardH + 24.f;
}

bool App::cursorEvent(const Event &e) {
    std::string tail;
    if (e.is("cursor/refresh")) {
        refreshCursorThemes();
        return true;
    }
    if (e.under("cursor/theme/light/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: no system setting was changed."});
            return true;
        }
        appearCfg_.cursorTheme = tail;
        appearCfg_.darkCursorTheme = tail;
        saveAppearanceNow(false, true);
        return true;
    }
    if (e.under("cursor/theme/dark/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: no system setting was changed."});
            return true;
        }
        appearCfg_.darkCursorTheme = tail;
        saveAppearanceNow(false, true);
        return true;
    }
    if (e.under("cursor/slider/", &tail)) {
        if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
            char *end = nullptr;
            const float val = std::strtof(tail.substr(tk + 6).c_str(), &end);
            if (end && *end == '\0') commitCursorSlider(tail.substr(0, tk), val);
            return true;
        }
    }
    return false;
}

}  // namespace settings
