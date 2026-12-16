#include "app.hpp"

#include <cstdlib>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

namespace settings {
using namespace kit;

namespace {

constexpr float kCardPad = 16.f;

constexpr std::pair<int, const char *> kTimeouts[] = {
    {3, "3 s"}, {5, "5 s"}, {8, "8 s"}, {10, "10 s"}, {15, "15 s"}, {30, "30 s"},
};

constexpr int kMaxBanners[] = {1, 2, 3, 4, 5, 6};

std::string formatLastSeen(int64_t ts) {
    if (ts <= 0) return "";
    const int64_t diff = int64_t(std::time(nullptr)) - ts;
    if (diff < 60) return "Just now";
    if (diff < 3600) return std::to_string(diff / 60) + "m ago";
    if (diff < 86400) return std::to_string(diff / 3600) + "h ago";
    return std::to_string(diff / 86400) + "d ago";
}

}  // namespace

void App::notificationsPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    notifyStore_.reloadIfChanged();
    const auto &s = notifyStore_.settings();
    const auto &tm = settingsd_.timers();
    const bool canEdit = !readOnly_;

    auto drawDivider = [&](float yy) {
        fill(ui_, {x + kCardPad, yy, w - 2.f * kCardPad, 1.f}, 0, fade(P.outlineVariant, 0.55f));
    };

    section("notifications", "Notifications", x, y, w);
    {
        const TimerSlot dndSlot = timerSlot(tm, "doNotDisturb");
        const TimerSlot banSlot = timerSlot(tm, "notificationBanners");

        const PillSpec dndBtn{
            .text = dndSlot.active ? dndSlot.badgeText : "Timer",
            .icon = "schedule",
            .variant = dndSlot.active ? PillVariant::Tonal : PillVariant::Outlined,
            .compact = true,
            .zoomHover = true,
            .enabled = dndSlot.available,
        };
        const PillSpec banBtn{
            .text = banSlot.active ? banSlot.badgeText : "Timer",
            .icon = "schedule",
            .variant = banSlot.active ? PillVariant::Tonal : PillVariant::Outlined,
            .compact = true,
            .zoomHover = true,
            .enabled = banSlot.available,
        };

        std::vector<std::pair<std::string, ChipSpec>> timeoutChips;
        timeoutChips.reserve(std::size(kTimeouts));
        for (const auto &[sec, lbl] : kTimeouts) {
            timeoutChips.push_back({std::to_string(sec), ChipSpec{
                .text = lbl,
                .checkable = true,
                .selected = s.bannerTimeout == sec,
                .zoomHover = true,
                .enabled = canEdit && s.banners,
            }});
        }

        std::vector<std::pair<std::string, ChipSpec>> maxChips;
        maxChips.reserve(std::size(kMaxBanners));
        for (int n : kMaxBanners) {
            maxChips.push_back({std::to_string(n), ChipSpec{
                .text = std::to_string(n),
                .checkable = true,
                .selected = s.maxBanners == n,
                .zoomHover = true,
                .enabled = canEdit && s.banners,
            }});
        }

        const float timeoutH = chipRows(ui_, "notifications/timeout/", timeoutChips, x + kCardPad, 0.f, w - 2.f * kCardPad, false);
        const float maxH = chipRows(ui_, "notifications/max/", maxChips, x + kCardPad, 0.f, w - 2.f * kCardPad, false);
        const float timeoutBlockH = 44.f + timeoutH + 12.f;
        const float maxBlockH = 44.f + maxH + 12.f;
        const float cardH = 4.f + 64.f + 1.f + 64.f + 1.f + 64.f + 1.f + timeoutBlockH + 1.f + maxBlockH + 4.f;

        card({x, y, w, cardH});
        float cy = y + 4.f;

        const float dndTrail = kSwitchW + 10.f + pillWidth(ui_, dndBtn);
        const Box dndSlotBox = listRow(ui_, "notifications/dnd", {x + 4.f, cy, w - 8.f, 64.f}, {
            .icon = "do_not_disturb_on",
            .text = "Do not disturb",
            .supportingText = dndSlot.active ? dndSlot.note : "Silence pop-ups and sounds, except urgent notifications",
            .zoomHover = true,
            .enabled = canEdit,
            .trailingWidth = dndTrail,
        });
        pillButton(ui_, "timer/doNotDisturb", dndSlotBox.x, dndSlotBox.cy() - pillHeight(dndBtn) / 2.f, dndBtn);
        ui_.tip("timer/doNotDisturb", dndSlot.note);
        toggleSwitch(ui_, "notifications/dnd/sw", dndSlotBox.right() - kSwitchW, dndSlotBox.cy() - kSwitchH / 2.f, s.dnd, canEdit, false);
        cy += 64.f;

        drawDivider(cy);
        cy += 1.f;
        const float banTrail = kSwitchW + 10.f + pillWidth(ui_, banBtn);
        const Box banSlotBox = listRow(ui_, "notifications/banners", {x + 4.f, cy, w - 8.f, 64.f}, {
            .icon = "notifications",
            .text = "Notification pop-ups",
            .supportingText = banSlot.active ? banSlot.note : "Show pop-up cards when notifications arrive",
            .zoomHover = true,
            .enabled = canEdit,
            .trailingWidth = banTrail,
        });
        pillButton(ui_, "timer/notificationBanners", banSlotBox.x, banSlotBox.cy() - pillHeight(banBtn) / 2.f, banBtn);
        ui_.tip("timer/notificationBanners", banSlot.note);
        toggleSwitch(ui_, "notifications/banners/sw", banSlotBox.right() - kSwitchW, banSlotBox.cy() - kSwitchH / 2.f, s.banners, canEdit, false);
        cy += 64.f;

        drawDivider(cy);
        cy += 1.f;
        const Box urgBox = listRow(ui_, "notifications/keepUrgent", {x + 4.f, cy, w - 8.f, 64.f}, {
            .icon = "priority_high",
            .text = "Keep urgent pop-ups",
            .supportingText = "Critical notifications stay on screen until dismissed",
            .zoomHover = true,
            .enabled = canEdit && s.banners,
            .trailingWidth = kSwitchW,
        });
        toggleSwitch(ui_, "notifications/keepUrgent/sw", urgBox.x, urgBox.cy() - kSwitchH / 2.f, s.keepUrgent, canEdit && s.banners, false);
        cy += 64.f;

        drawDivider(cy);
        cy += 1.f;
        text(ui_, "Pop-up display time", x + kCardPad, cy + 26.f, type::bodyLarge, P.colorOnSurface);
        chipRows(ui_, "notifications/timeout/", timeoutChips, x + kCardPad, cy + 44.f, w - 2.f * kCardPad, true);
        cy += timeoutBlockH;

        drawDivider(cy);
        cy += 1.f;
        text(ui_, "Pop-ups at once", x + kCardPad, cy + 26.f, type::bodyLarge, P.colorOnSurface);
        chipRows(ui_, "notifications/max/", maxChips, x + kCardPad, cy + 44.f, w - 2.f * kCardPad, true);

        y += cardH + 16.f;
    }

    section("notification_apps", "Apps", x, y, w);
    const auto &apps = notifyStore_.apps();
    if (apps.empty()) {
        card({x, y, w, 64.f});
        y += 4.f;
        row("notifications/apps/none", "No apps have sent notifications yet",
            "Apps that send a notification appear here so you can send them straight to the notifications popout without a pop-up.",
            "notifications", x, y, w);
        y += 4.f + 16.f;
        return;
    }

    const float rowH = 68.f;
    card({x, y, w, float(apps.size()) * rowH});
    for (size_t i = 0; i < apps.size(); ++i) {
        const auto &r = apps[i];
        if (i > 0) fill(ui_, {x + kCardPad, y, w - 2.f * kCardPad, 1.f}, 0, fade(P.outlineVariant, 0.35f));

        std::string sub = r.suppressPopup ? "Pop-ups off · popout widget only" : "Pop-ups on";
        if (r.id != r.name) sub += " · " + r.id;
        if (const std::string ago = formatLastSeen(r.lastSeen); !ago.empty()) sub += " · " + ago;

        const PillSpec forgetBtn{.text = "Forget", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true, .enabled = canEdit};
        const float forgetW = pillWidth(ui_, forgetBtn) + 10.f;

        const Box slot = listRow(ui_, "notifications/app/" + r.id, {x + 4.f, y + 4.f, w - 8.f, rowH - 8.f}, {
            .icon = "apps",
            .text = r.name.empty() ? r.id : r.name,
            .supportingText = sub,
            .trailingWidth = kSwitchW + forgetW,
            .flags = kNoHover,
        });
        pillButton(ui_, "notifications/app/forget/" + r.id, slot.x, slot.cy() - pillHeight(forgetBtn) / 2.f, forgetBtn);
        toggleSwitch(ui_, "notifications/app/toggle/" + r.id, slot.right() - kSwitchW, slot.cy() - kSwitchH / 2.f,
                     !r.suppressPopup, canEdit, true);
        y += rowH;
    }
    y += 16.f;
}

bool App::notificationsEvent(const Event &e) {
    auto roBlock = [&] {
        notify({Notice::Info, "Read-only mode: notification settings not changed."});
        return true;
    };

    if (e.is("notifications/dnd") || e.is("notifications/dnd/sw")) {
        if (readOnly_) return roBlock();
        notifyStore_.setDnd(!notifyStore_.settings().dnd);
        return true;
    }
    if (e.is("notifications/banners") || e.is("notifications/banners/sw")) {
        if (readOnly_) return roBlock();
        notifyStore_.setBanners(!notifyStore_.settings().banners);
        return true;
    }
    if (e.is("notifications/keepUrgent") || e.is("notifications/keepUrgent/sw")) {
        if (readOnly_) return roBlock();
        notifyStore_.setKeepUrgent(!notifyStore_.settings().keepUrgent);
        return true;
    }

    std::string tail;
    if (e.under("notifications/timeout/", &tail)) {
        if (readOnly_) return roBlock();
        notifyStore_.setBannerTimeout(std::atoi(tail.c_str()));
        return true;
    }
    if (e.under("notifications/max/", &tail)) {
        if (readOnly_) return roBlock();
        notifyStore_.setMaxBanners(std::atoi(tail.c_str()));
        return true;
    }
    if (e.under("notifications/app/toggle/", &tail)) {
        if (readOnly_) return roBlock();
        const bool nextSuppress = !notifyStore_.isPopupSuppressed(tail);
        if (notifyStore_.setPopupSuppressed(tail, nextSuppress)) {
            notify({Notice::Success, nextSuppress ? "Pop-ups off: notifications go directly to the popout widget"
                                                  : "Pop-ups enabled for app"});
        }
        return true;
    }
    if (e.under("notifications/app/forget/", &tail)) {
        if (readOnly_) return roBlock();
        if (notifyStore_.forgetApp(tail)) {
            notify({Notice::Info, "Removed app from notification history"});
        }
        return true;
    }
    return false;
}

}  // namespace settings
