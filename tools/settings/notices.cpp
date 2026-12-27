#include "app.hpp"
#include "include/core/SkCanvas.h"
#include <algorithm>
namespace settings {
using namespace kit;

namespace {

void drawNoticeContent(Ui &ui, const NoticeItem &item, Box b, bool allowClose) {
    const auto &P = ui.pal();
    const auto &n = item.notice;
    const std::string sid = std::to_string(item.id);
    const char *icon = n.tag == "bt_scanning" ? "bluetooth_searching"
                     : n.kind == Notice::Error ? "error"
                     : n.kind == Notice::Success ? "check_circle"
                     : n.persistent ? "sync"
                     : "info";
    glyph(ui, icon, b.x + 24, b.cy(), 22, n.kind == Notice::Error ? P.errorColor : P.primary);

    float right = b.right() - (allowClose ? 44.f : 16.f);
    if (!n.action.empty()) {
        const PillSpec spec{.text = n.action, .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        const float w = pillWidth(ui, spec);
        right -= w + 8.f;
        pillButton(ui, "notice/action/" + sid, right, b.cy() - pillHeight(spec) / 2.f, spec);
    }
    label(ui, n.text, {b.x + 44, b.y, std::max(40.f, right - b.x - 52), b.h}, type::bodyMedium, P.colorOnSurface);
    if (allowClose) {
        iconButton(ui, "notice/close/" + sid, b.right() - 40, b.cy() - 18.f,
                   {.icon = "close", .size = 36, .zoomHover = true, .tip = "Dismiss"});
    }
}

}  // namespace

float App::noticeTrayHeight() const {
    return std::min(264.f, std::max(148.f, float(wl_.height) * 0.42f));
}

void App::notices() {
    if (notices_.empty() && notices_.mode() == NoticeMode::Stack) return;
    const Ui::Group told(ui_, "notices", kit::Role::Status, "Notices");
    const auto &P = ui_.pal();
    const float paneW = std::max(0.f, float(wl_.width) - contentLeft_);
    const float cardW = std::max(0.f, paneW - 24.f);
    const float offY = float(wl_.height) + 4.f;
    Ui::Scope clip(ui_, {contentLeft_, 0, paneW, float(wl_.height)});

    if (notices_.mode() != NoticeMode::Tray) {
        auto &items = notices_.items();
        int slot = notices_.activeStackCount() - 1;
        std::vector<size_t> drawOrder;
        drawOrder.reserve(items.size());
        for (size_t i = 0; i < items.size(); ++i)
            if (items[i].leaving) drawOrder.push_back(i);
        for (size_t i = 0; i < items.size(); ++i)
            if (!items[i].leaving) drawOrder.push_back(i);

        bool allOff = true;
        for (auto &item : items) {
            // Unentered items queued for CollapsingToTray wait off-screen until Tray opens.
            if (notices_.mode() == NoticeMode::CollapsingToTray && !item.entered) continue;
            const std::string sid = std::to_string(item.id);
            const std::string yKey = "notice/y/" + sid;
            if (!item.entered) {
                item.entered = true;
                ui_.snap(yKey, offY);
            }
            float targetY = offY;
            if (!item.leaving && !item.removed && notices_.mode() == NoticeMode::Stack) {
                targetY = float(wl_.height) - 64.f - float(slot) * 60.f;
                --slot;
            }
            item.y = ui_.ease(yKey, targetY, "emphasized", true);
            if (item.y < float(wl_.height) + 1.f) allOff = false;
        }

        for (const size_t idx : drawOrder) {
            const auto &item = items[idx];
            if (!item.entered || item.y >= float(wl_.height) + 1.f) continue;
            const Box b{contentLeft_ + 12.f, item.y, cardW, 52.f};
            floating(b, P.windowCard);
            drawNoticeContent(ui_, item, b, !item.notice.persistent);
        }

        if (notices_.mode() == NoticeMode::CollapsingToTray) {
            if (allOff) {
                notices_.onStackAllOffScreen();
                trayEntered_ = false;
                ui_.wake();
            }
        } else {
            notices_.trimRemovedStackCards(float(wl_.height) + 1.f);
        }
        return;
    }

    // ── Single scrolling container mode (overflowed non-droppable stack) ──
    const float trayH = noticeTrayHeight();
    const std::string tyKey = "notice/tray/y";
    if (!trayEntered_) {
        trayEntered_ = true;
        ui_.snap(tyKey, offY);
    }
    const float targetY = notices_.trayLeaving() ? offY : (float(wl_.height) - trayH - 12.f);
    trayY_ = ui_.ease(tyKey, targetY, "emphasized", true);
    if (notices_.trayLeaving() && trayY_ >= float(wl_.height) + 1.f) {
        notices_.onTrayOffScreen();
        trayEntered_ = false;
        trayScroll_ = 0.f;
        trayMaxScroll_ = 0.f;
        return;
    }
    if (trayY_ >= float(wl_.height) + 1.f) return;

    const Box tb{contentLeft_ + 12.f, trayY_, cardW, trayH};
    floating(tb, P.windowCard);

    // Header strip inside tray
    const float headH = 40.f;
    const auto &items = notices_.items();
    bool anyDismissible = false;
    for (const auto &it : items)
        if (!it.notice.persistent) anyDismissible = true;

    glyph(ui_, "notifications", tb.x + 22.f, tb.y + headH / 2.f, 18, P.primary);
    const std::string title = std::to_string(items.size()) + (items.size() == 1 ? " notification" : " notifications");
    label(ui_, title, {tb.x + 40.f, tb.y, std::max(80.f, tb.w - 160.f), headH}, type::titleSmall, P.colorOnSurface);

    if (anyDismissible) {
        const PillSpec clr{.text = "Clear dismissible", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        const float cw = pillWidth(ui_, clr);
        pillButton(ui_, "notice/tray/clear", tb.right() - 12.f - cw, tb.y + 4.f, clr);
    }
    fill(ui_, {tb.x + 12.f, tb.y + headH - 1.f, tb.w - 24.f, 1.f}, 0, fade(P.outlineVariant, 0.35f));

    // Scrollable body
    const float listTop = tb.y + headH;
    const float listH = std::max(1.f, tb.h - headH - 6.f);
    const float rowH = 48.f;
    const float totalH = float(items.size()) * rowH;
    trayMaxScroll_ = std::max(0.f, totalH - listH);
    trayScroll_ = std::clamp(trayScroll_, 0.f, trayMaxScroll_);

    ui_.hit("notice/tray/list", {tb.x, listTop, tb.w, listH}, 0, kWheel);
    {
        Ui::Scope listClip(ui_, {tb.x, listTop, tb.w, listH}, 0, -pixelOffset(ui_, trayScroll_));
        for (size_t i = 0; i < items.size(); ++i) {
            const float ry = listTop + float(i) * rowH;
            if (ry + rowH < listTop + trayScroll_ || ry > listTop + trayScroll_ + listH) continue;
            if (i > 0) fill(ui_, {tb.x + 16.f, ry, tb.w - 32.f, 1.f}, 0, fade(P.outlineVariant, 0.25f));
            drawNoticeContent(ui_, items[i], {tb.x, ry, tb.w - 8.f, rowH}, !items[i].notice.persistent);
        }
    }

    if (trayMaxScroll_ > 0.5f) {
        const float trackH = std::max(16.f, listH - 8.f);
        const float thumbH = std::max(24.f, trackH * listH / std::max(listH, totalH));
        const float thumbY = listTop + 4.f + (trackH - thumbH) * trayScroll_ / trayMaxScroll_;
        fill(ui_, {tb.right() - 7.f, thumbY, 4.f, thumbH}, 2.f, fade(P.colorOnSurfaceVariant, 0.55f));
    }
}

}
