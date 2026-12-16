#include "app.hpp"

#include <ctime>
#include <string>

namespace settings {
using namespace kit;

namespace {

std::string formatLastSeen(int64_t ts) {
    if (ts <= 0) return "";
    const int64_t diff = int64_t(std::time(nullptr)) - ts;
    if (diff < 60) return "Just now";
    if (diff < 3600) return std::to_string(diff / 60) + "m ago";
    if (diff < 86400) return std::to_string(diff / 3600) + "h ago";
    return std::to_string(diff / 86400) + "d ago";
}

}  // namespace

void App::trayPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    trayStore_.reloadIfChanged();
    section("tray", "Tray icons", x, y, w);

    const auto &recs = trayStore_.records();
    if (recs.empty()) {
        card({x, y, w, 64.f});
        y += 4.f;
        row("tray/none", "No tray icons encountered yet",
            "Apps that show a tray icon appear here, to show or hide it on the bar.",
            "notifications_active", x, y, w);
        y += 4.f + 16.f;
        return;
    }

    const float rowH = 68.f;
    card({x, y, w, float(recs.size()) * rowH});
    for (size_t i = 0; i < recs.size(); ++i) {
        const auto &r = recs[i];
        if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));

        std::string sub = r.hidden ? "Hidden from bar" : "Shown in bar";
        if (r.id != r.title) sub += " · " + r.id;
        if (const std::string ago = formatLastSeen(r.lastSeen); !ago.empty()) sub += " · " + ago;

        const PillSpec forgetBtn{.text = "Forget", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
        const float forgetW = pillWidth(ui_, forgetBtn) + 10.f;

        const Box slot = listRow(ui_, "tray/item/" + r.id, {x + 4, y + 4, w - 8, rowH - 8}, {
            .icon = "apps",
            .text = r.title.empty() ? r.id : r.title,
            .supportingText = sub,
            .trailingWidth = kSwitchW + forgetW,
            .flags = kNoHover,
        });
        pillButton(ui_, "tray/forget/" + r.id, slot.x, slot.cy() - pillHeight(forgetBtn) / 2.f, forgetBtn);
        toggleSwitch(ui_, "tray/toggle/" + r.id, slot.right() - kSwitchW, slot.cy() - kSwitchH / 2.f,
                     !r.hidden, !readOnly_, true);
        y += rowH;
    }
    y += 16.f;
}

bool App::trayEvent(const Event &e) {
    std::string tail;
    if (e.under("tray/toggle/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: tray visibility not changed."});
            return true;
        }
        const bool nextHidden = !trayStore_.isHidden(tail);
        if (trayStore_.setHidden(tail, nextHidden)) {
            notify({Notice::Success, nextHidden ? "Tray icon hidden from bar" : "Tray icon shown in bar"});
        }
        return true;
    }
    if (e.under("tray/forget/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: tray history not modified."});
            return true;
        }
        if (trayStore_.forget(tail)) {
            notify({Notice::Info, "Removed tray item from history"});
        }
        return true;
    }
    return false;
}

}  // namespace settings
