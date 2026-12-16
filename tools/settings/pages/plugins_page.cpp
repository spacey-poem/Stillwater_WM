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

std::vector<std::string> discoverSoPlugins(const char *subdir) {
    std::vector<std::string> out;
    std::vector<std::filesystem::path> dirs;
    if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        dirs.push_back(std::filesystem::path(xdg) / "stillwater" / subdir);
    } else if (const char *home = std::getenv("HOME"); home && *home) {
        dirs.push_back(std::filesystem::path(home) / ".local" / "share" / "stillwater" / subdir);
    }
    dirs.push_back(std::filesystem::path("/usr/local/lib/stillwater") / subdir);
    dirs.push_back(std::filesystem::path("/usr/lib/stillwater") / subdir);
    for (const auto &d : dirs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(d, ec)) continue;
        for (const auto &e : std::filesystem::directory_iterator(d, ec)) {
            if (e.path().extension() == ".so") out.push_back(e.path().string());
        }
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
            "Place signed/owned .so plugins in ~/.local/share/stillwater/settings-plugins or /usr/local/lib/stillwater/settings-plugins",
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
    const auto filesSos = discoverSoPlugins("files-plugins");
    const size_t totalFilesRows = 1 + filesSos.size();
    card({x, y, w, float(totalFilesRows) * 56.f});
    row("plugins/files/vault", "Vault", "Built-in encrypted folder plugin (files-neo)", "lock", x, y, w, "Built-in");
    for (size_t i = 0; i < filesSos.size(); ++i) {
        fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        const std::filesystem::path p(filesSos[i]);
        row("plugins/files/ext/" + std::to_string(i), p.filename().string(), p.parent_path().string(), "extension", x, y, w, "External");
    }
    y += 16.f;

    auto drawSoGroup = [&](const std::string &secId, const std::string &secTitle,
                           const char *subdir, const char *emptySub, const char *icon) {
        section(secId, secTitle, x, y, w);
        const auto sos = discoverSoPlugins(subdir);
        if (sos.empty()) {
            card({x, y, w, 64.f});
            row(secId + "/none", "No plugins installed", emptySub, icon, x, y, w);
            y += 24.f;
        } else {
            card({x, y, w, float(sos.size()) * 56.f});
            for (size_t i = 0; i < sos.size(); ++i) {
                if (i > 0) fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
                const std::filesystem::path p(sos[i]);
                row(secId + "/ext/" + std::to_string(i), p.filename().string(), p.parent_path().string(), icon, x, y, w, "External");
            }
            y += 16.f;
        }
    };
    drawSoGroup("plugins/bar", "Bar widgets", "bar-widgets",
                "Install .so widgets into ~/.local/share/stillwater/bar-widgets", "widgets");
    drawSoGroup("plugins/desktop", "Desktop widgets", "desktop-widgets",
                "Install .so widgets into ~/.local/share/stillwater/desktop-widgets", "desktop_windows");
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
