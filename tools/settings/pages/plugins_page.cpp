#include "app.hpp"

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace settings {
using namespace kit;

namespace {

std::string capsSummary(uint32_t caps) {
    if (caps == CapNone) return "None";
    std::vector<std::string> names;
    if (caps & (CapReadPower | CapWritePower)) names.push_back("Power");
    if (caps & (CapReadFan | CapWriteFan)) names.push_back("Cooling/Fan");
    if (caps & CapTimers) names.push_back("Timers");
    if (caps & CapKbdBacklight) names.push_back("Keyboard backlight");
    if (caps & CapPowerProfile) names.push_back("Power profile");
    if (caps & CapIdleConfig) names.push_back("Idle");
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) out += ", ";
        out += names[i];
    }
    return out;
}

} // namespace

void App::pluginsPage(float x, float &y, float w) {
    if (!pkgDetail_.empty()) { pkgDetailPage(x, y, w); return; }  // pages/packages.cpp
    pkgList(x, y, w);
    const auto &P = ui_.pal();
    section("plugins", "Settings plugins", x, y, w);

    const auto &recs = plugins_.records();
    if (recs.empty()) {
        card({x, y, w, 84.f});
        row("plugins/none", "No settings plugins loaded",
            "Stillwater's own extra pages (Power, Cooling) aren't installed",
            "extension", x, y, w);
        y += 44.f;
    } else {
        const float rowH = 72.f;
        card({x, y, w, float(recs.size()) * rowH});
        for (size_t i = 0; i < recs.size(); ++i) {
            const auto &r = recs[i];
            if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            const std::string sub = r.loaded
                ? ("v" + r.version + " · Group: " + r.groupId + " (pos " + std::to_string(r.position) + ") · Caps: " + capsSummary(r.requiredCaps))
                : (r.statusReason + (r.path.empty() ? "" : " · " + r.path));
            const PillSpec openBtn{.text = "Open", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
            const float openW = r.loaded ? pillWidth(ui_, openBtn) + 8.f : 0.f;
            const Box slot = listRow(ui_, "plugins/item/" + r.id, {x + 4, y + 4, w - 8, rowH - 8}, {
                .icon = r.loaded ? "extension" : (r.disabled ? "block" : "warning"),
                .text = r.title,
                .supportingText = sub,
                .trailingWidth = kSwitchW + openW,
                .flags = kNoHover,
            });
            if (r.loaded) {
                pillButton(ui_, "plugins/open/" + r.pageId, slot.x, slot.cy() - pillHeight(openBtn) / 2.f, openBtn);
            }
            const bool enabled = !r.disabled && r.loaded;
            toggleSwitch(ui_, "plugins/toggle/" + r.id, slot.right() - kSwitchW, slot.cy() - kSwitchH / 2.f,
                         enabled, !readOnly_, true);
            y += rowH;
        }
        y += 16.f;
    }

    section("plugins/files", "Files manager plugins", x, y, w);
    card({x, y, w, 56.f});
    row("plugins/files/vault", "Vault", "Built-in encrypted folder plugin (files-neo)", "lock", x, y, w, "Built-in");
    y += 16.f;

}

bool App::pluginsEvent(const Event &e) {
    std::string tail;
    if (e.under("plugins/open/", &tail)) {
        navigate(tail);
        return true;
    }
    if (e.under("plugins/toggle/", &tail)) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: plugin state not changed."});
            return true;
        }
        const bool currentlyDisabled = PluginRegistry::isPluginDisabled(tail);
        if (PluginRegistry::setPluginDisabled(tail, !currentlyDisabled)) {
            notify({Notice::Success, std::string(currentlyDisabled ? "Enabled " : "Disabled ") + tail + " (restart Settings to apply)"});
        } else {
            notify({Notice::Error, "Could not update settings-plugins.disabled"});
        }
        return true;
    }
    return false;
}

} // namespace settings
