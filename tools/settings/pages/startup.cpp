#include "app.hpp"

namespace settings {
using namespace kit;

void App::startup(float x, float &y, float w) {
    const auto &st = settingsd_.startup();
    section("startup", "Startup apps", x, y, w);

    if (!st.connected) {
        card({x, y, w, 72});
        listRow(ui_, "startup/offline", {x + 4, y + 4, w - 8, 64},
                {.icon = "cloud_off", .text = "The settings daemon is not running",
                 .supportingText = "Startup apps are managed by myshell-settingsd", .flags = kNoHover});
        y += 88;
        return;
    }

    const std::string subtitle = "Apps that start in the background when you log in. Changes apply at the next login.";
    label(ui_, subtitle, {x + 4, y, w - 8, 32}, type::bodyMedium, ui_.pal().colorOnSurfaceVariant);
    y += 40;

    if (st.entries.empty()) {
        card({x, y, w, 72});
        listRow(ui_, "startup/none", {x + 4, y + 4, w - 8, 64},
                {.icon = "rocket_launch", .text = "No startup apps",
                 .supportingText = "The list is hand-kept in the daemon", .flags = kNoHover});
        y += 88;
        return;
    }

    card({x, y, w, 64.f * float(st.entries.size()) + 8});
    float ry = y + 4;
    for (const auto &e : st.entries) {
        const std::string sub = e.available ? e.description : e.description + " Not installed.";
        listRow(ui_, "startup/row/" + e.id, {x + 4, ry, w - 8, 56}, {
            .icon = e.icon.empty() ? "apps" : e.icon,
            .text = e.title,
            .supportingText = sub,
            .zoomHover = true,
            .enabled = e.available,
            .trailingWidth = 64,
            .flags = kClick,
        });
        toggleSwitch(ui_, "startup/sw/" + e.id, x + w - 64, ry + 14, e.enabled, e.available, false);
        ry += 64;
    }
    y += 64.f * float(st.entries.size()) + 8 + 16;
}

}  // namespace settings
