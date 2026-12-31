#include "app.hpp"
#include "pages/desktop_preview.hpp"
#include "util/i18n.hpp"
#include "util/tile_capacity.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace settings {
using namespace kit;

namespace {

void drawDivider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + 16, y, w - 32, 1}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

struct DisplaySliderSpec {
    std::string id;
    std::string title;
    std::string subtitle;
    std::string icon;
    SliderRange range;
    std::string scaleUnit;
    float scaleStep = 0;
    std::function<std::string(float)> scaleText;
    std::vector<float> scaleMarks;
    std::string valueText;
    bool enabled = true;
};

float measureDisplaySlider(const DisplaySliderSpec &s) {
    return s.subtitle.empty() ? 86.f : 102.f;
}

void drawDisplaySlider(Ui &ui, float x, float &y, float w, const DisplaySliderSpec &s) {
    const auto &P = ui.pal();
    const float h = measureDisplaySlider(s);
    const float pad = 16.f;
    const PillSpec vp{.text = s.valueText, .compact = true, .enabled = false, .flags = 0};
    const float vw = pillWidth(ui, vp);
    const float rightX = x + w - pad - vw;

    rect(ui, {rightX, y + 12, vw, 24}, 12, s.enabled ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
    label(ui, s.valueText, {rightX, y + 12, vw, 24}, type::labelSmall,
          s.enabled ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);

    float titleLeft = x + pad;
    if (!s.icon.empty()) {
        glyph(ui, s.icon, titleLeft + 10.f, y + 22.f, 20, s.enabled ? P.primary : fade(P.colorOnSurface, 0.38f));
        titleLeft += 28.f;
    }

    const float titleW = std::max(80.f, rightX - titleLeft - 8.f);
    label(ui, s.title, {titleLeft, y + 12, titleW, 22}, type::titleSmall,
          s.enabled ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
    if (!s.subtitle.empty()) {
        label(ui, s.subtitle, {titleLeft, y + 32, titleW, 18}, type::bodySmall,
              s.enabled ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
    }

    const float trackTop = y + (s.subtitle.empty() ? 36.f : 52.f);
    seekBar(ui, "display/slider/" + s.id, {x + pad, trackTop, std::max(120.f, w - 2.f * pad), 26.f}, {
        .range = s.range,
        .scaleUnit = s.scaleUnit,
        .scaleStep = s.scaleStep,
        .scaleShown = true,
        .scaleAlways = true,
        .scaleText = s.scaleText,
        .scaleMarks = s.scaleMarks,
        .enabled = s.enabled,
    });
    y += h;
}

void drawDisplaySwitch(Ui &ui, const std::string &id, const std::string &title, const std::string &subtitle,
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

std::string formatGamma(int gammaPct) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.2f", float(gammaPct) / 100.f);
    return buf;
}

std::string formatRefreshHz(int refreshMhz) {
    if (refreshMhz <= 0) return {};
    const int hz = int(std::lround(double(refreshMhz) / 1000.0));
    return std::to_string(hz) + " Hz";
}

std::string formatTransformLabel(const std::string &t) {
    if (t == "90") return "90°";
    if (t == "180") return "180°";
    if (t == "270") return "270°";
    return "Landscape";
}

std::string formatModeChipText(const MonitorMode &mode, bool showHz) {
    std::string s = std::to_string(mode.width) + " × " + std::to_string(mode.height);
    if (showHz && mode.refreshMhz > 0) {
        s += " · " + formatRefreshHz(mode.refreshMhz);
    }
    return s;
}

}  // namespace

void App::display(float x, float &y, float w) {
    const auto &p = ui_.pal();

    // ── Section 1: Display / Monitors & Scale ──
    section("display", stillwater::i18n::tr("settings.section.display.display", "Display"), x, y, w);
    displayArrangement(x, y, w);

    // Monitors card: list of available monitors, orientation, and resolution.
    {
        const MonitorInfo *activeMon = nullptr;
        for (const auto &m : monitors_) {
            if (m.name == selectedMonitor_) {
                activeMon = &m;
                break;
            }
        }
        if (!activeMon && !monitors_.empty()) activeMon = &monitors_.front();

        if (!activeMon) {
            const PillSpec refSpec{
                .text = stillwater::i18n::tr("common.refresh", "Refresh"),
                .icon = "refresh",
                .variant = PillVariant::Tonal,
                .zoomHover = true,
            };
            const float rw = pillWidth(ui_, refSpec);
            card({x, y, w, 64.f});
            listRow(ui_, "display/monitors/empty", {x + 4, y + 4, w - rw - 24.f, 56.f}, {
                .icon = "monitor",
                .text = stillwater::i18n::tr("settings.display.monitors", "Monitors"),
                .supportingText = stillwater::i18n::tr("settings.display.noMonitors", "No monitors reported by the compositor."),
                .flags = kNoHover,
            });
            pillButton(ui_, "display/monitors/refresh", x + w - 16.f - rw, y + 16.f, refSpec);
            y += 64.f + 16.f;
        } else {
            const std::vector<Segment> orientOpts = {
                {"normal", stillwater::i18n::tr("settings.display.landscape", "Landscape"), "", ""},
                {"90", "90°", "", ""},
                {"180", "180°", "", ""},
                {"270", "270°", "", ""},
            };
            const float orientW = segmentedWidth(ui_, orientOpts, 12.f);
            const float orientRowH = 60.f;

            // Pre-compute wrapping chip rows for the active monitor's modes.
            const float innerW = std::max(120.f, w - 32.f);
            struct ChipEntry {
                std::string id;
                ChipSpec spec;
                float cw = 0.f;
            };
            std::vector<std::vector<ChipEntry>> chipRows(1);
            float curRowW = 0.f;
            for (const auto &mode : activeMon->modes) {
                int sameResCount = 0;
                for (const auto &other : activeMon->modes) {
                    if (other.width == mode.width && other.height == mode.height) ++sameResCount;
                }
                const bool selected = (mode.width == activeMon->width && mode.height == activeMon->height &&
                                       (activeMon->refreshMhz <= 0 || mode.refreshMhz == activeMon->refreshMhz));
                ChipSpec cs{
                    .text = formatModeChipText(mode, sameResCount > 1 || activeMon->modes.size() <= 4),
                    .checkable = true,
                    .selected = selected,
                    .zoomHover = true,
                };
                const float cw = chipWidth(ui_, cs);
                if (!chipRows.back().empty() && curRowW + 8.f + cw > innerW) {
                    chipRows.emplace_back();
                    curRowW = 0.f;
                }
                const std::string cid = "display/res/" + std::to_string(mode.width) + "x" +
                                        std::to_string(mode.height) + "@" + std::to_string(mode.refreshMhz);
                chipRows.back().push_back({cid, std::move(cs), cw});
                curRowW += (curRowW > 0.f ? 8.f : 0.f) + cw;
            }
            const bool hasModes = !activeMon->modes.empty();
            const float resHeaderH = 38.f;
            const float resChipsH = hasModes ? (float(chipRows.size()) * 40.f + 8.f) : 28.f;
            const float resRowH = resHeaderH + resChipsH;

            const float monRowH = 64.f;
            const float monitorsListH = float(monitors_.size()) * monRowH;
            // Variable refresh: what was chosen, and under it what the monitor makes of it.
            const bool vrrCan = activeMon->vrrSupport == "yes" || activeMon->vrrSupport == "switch";
            const std::vector<Segment> vrrOpts = {{"off", "Off", "", ""}, {"games", "In games", "", ""}, {"always", "Always", "", ""}};
            const float vrrW = vrrCan ? segmentedWidth(ui_, vrrOpts, 12.f) : 0.f;
            const std::string vrrNote = !vrrCan                 ? "This monitor doesn't report that it can vary its refresh rate."
                                        : activeMon->vrrRefused ? "The monitor refused it. It stays at " + formatRefreshHz(activeMon->refreshMhz) + "."
                                        : activeMon->vrr == "off" ? "Shows each frame when it is ready, up to " + formatRefreshHz(activeMon->refreshMhz) + ". Experimental."
                                        : activeMon->vrrSupport == "switch" ? "The screen may go dark for a moment as it turns on or off."
                                        : activeMon->vrrOn                  ? "On now, up to " + formatRefreshHz(activeMon->refreshMhz) + "."
                                                                            : "Turns on while a game is in full screen.";
            const float vrrRowH = 68.f;
            // Tearing: in games only, whatever is chosen.
            const std::vector<Segment> tearOpts = {{"never", "Never", "", ""}, {"asked", "If the game asks", "", ""}, {"games", "In games", "", ""}};
            const float tearW = activeMon->tearingSupport ? segmentedWidth(ui_, tearOpts, 12.f) : 0.f;
            const std::string tearNote = !activeMon->tearingSupport    ? "This monitor's graphics driver can't show a frame before the last one is done."
                                         : activeMon->tearing == "never" ? "Every frame is shown whole."
                                         : activeMon->tearingOn          ? "On now."
                                                                         : "Less delay in games, but a cut can show in the picture.";
            const float totalH = monitorsListH + 1.f + orientRowH + 1.f + vrrRowH + 1.f + vrrRowH + 1.f + resRowH;

            card({x, y, w, totalH});

            const bool hasReal = std::any_of(monitors_.begin(), monitors_.end(), [](const MonitorInfo &x) { return !x.isVirtual; });
            const PillSpec remSpec{.text = "Remove", .icon = "delete", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
            const float remW = pillWidth(ui_, remSpec);
            for (size_t i = 0; i < monitors_.size(); ++i) {
                const auto &m = monitors_[i];
                const bool isSel = (m.name == activeMon->name);
                const bool isStandIn = m.isVirtual && m.name == "stand-in" && !hasReal;
                const bool canRemove = m.isVirtual && !isStandIn;
                std::string title = m.name;
                if (!m.model.empty() && m.model != m.name) title += " (" + m.model + ")";
                std::string sub = std::to_string(m.width) + " × " + std::to_string(m.height);
                if (const std::string hz = formatRefreshHz(m.refreshMhz); !hz.empty()) sub += " · " + hz;
                sub += " · " + formatTransformLabel(m.transform);
                if (isStandIn) sub += " · Automatic stand-in";
                else if (m.isVirtual) sub += " · Virtual";

                listRow(ui_, "display/monitor/" + m.name, {x + 4, y + 4, w - 8, monRowH - 8}, {
                    .icon = m.isVirtual ? "cast" : "monitor",
                    .text = title,
                    .supportingText = sub,
                    .selected = isSel && monitors_.size() > 1,
                    .checked = isSel && monitors_.size() > 1,
                    .zoomHover = monitors_.size() > 1,
                    .trailingWidth = canRemove ? remW + 16.f : 0.f,
                    .flags = monitors_.size() > 1 ? kClick : kNoHover,
                });
                if (canRemove) {
                    pillButton(ui_, "display/removeVirtual/" + m.name, x + w - 16.f - remW, y + 16.f, remSpec);
                }
                y += monRowH;
            }

            drawDivider(ui_, x, y, w);
            label(ui_, "Orientation", {x + 16.f, y + 18.f, std::max(80.f, w - orientW - 40.f), 24.f},
                  type::titleSmall, p.colorOnSurface);
            if (rotation_.turns && activeMon->name == rotation_.panel)
                label(ui_, rotation_.locked ? "Locked as it is" : "Turns with the device", {x + w - 16.f - orientW, y + 18.f, orientW, 24.f}, type::bodyMedium, p.colorOnSurfaceVariant, Align::Right);
            else
                segmented(ui_, "display/orient", x + w - 16.f - orientW, y + 12.f, orientOpts,
                          activeMon->transform, true, 12.f);
            y += orientRowH;

            drawDivider(ui_, x, y, w);
            const float vrrTextW = std::max(80.f, w - 32.f - (vrrCan ? vrrW + 16.f : 0.f));
            label(ui_, "Variable refresh rate", {x + 16.f, y + 12.f, vrrTextW, 24.f}, type::titleSmall, p.colorOnSurface);
            label(ui_, vrrNote, {x + 16.f, y + 36.f, vrrTextW, 20.f}, type::bodySmall, p.colorOnSurfaceVariant);
            if (vrrCan) segmented(ui_, "display/vrr", x + w - 16.f - vrrW, y + 16.f, vrrOpts, activeMon->vrr, true, 12.f);
            y += vrrRowH;

            drawDivider(ui_, x, y, w);
            const float tearTextW = std::max(80.f, w - 32.f - (tearW > 0.f ? tearW + 16.f : 0.f));
            label(ui_, "Tearing", {x + 16.f, y + 12.f, tearTextW, 24.f}, type::titleSmall, p.colorOnSurface);
            label(ui_, tearNote, {x + 16.f, y + 36.f, tearTextW, 20.f}, type::bodySmall, p.colorOnSurfaceVariant);
            if (tearW > 0.f) segmented(ui_, "display/tearing", x + w - 16.f - tearW, y + 16.f, tearOpts, activeMon->tearing, true, 12.f);
            y += vrrRowH;

            drawDivider(ui_, x, y, w);
            label(ui_, "Resolution", {x + 16.f, y + 12.f, w - 32.f, 24.f}, type::titleSmall, p.colorOnSurface);
            y += resHeaderH;
            if (!hasModes) {
                label(ui_, "No resolutions reported for this monitor.", {x + 16.f, y, w - 32.f, 20.f},
                      type::bodySmall, p.colorOnSurfaceVariant);
                y += resChipsH;
            } else {
                for (const auto &r : chipRows) {
                    float cx = x + 16.f;
                    for (const auto &entry : r) {
                        chip(ui_, entry.id, cx, y, entry.spec);
                        cx += entry.cw + 8.f;
                    }
                    y += 40.f;
                }
                y += 8.f;
            }
            y += 16.f;
        }
    }

    // Virtual screens card: create offscreen displays for streaming or multi-monitor / unplug testing.
    {
        const size_t virtualCount = static_cast<size_t>(
            std::count_if(monitors_.begin(), monitors_.end(), [](const MonitorInfo &m) { return m.isVirtual; }));
        const bool canAdd = virtualCount < 8;
        const std::vector<Segment> hzOpts = {{"60000", "60 Hz", "", ""}, {"120000", "120 Hz", "", ""}};
        const float hzW = segmentedWidth(ui_, hzOpts, 12.f);
        const PillSpec addSpec{
            .text = "Add screen",
            .icon = "add",
            .variant = PillVariant::Tonal,
            .zoomHover = true,
            .enabled = canAdd,
        };
        const float addW = pillWidth(ui_, addSpec);
        const std::pair<const char *, const char *> presets[] = {
            {"1920x1080", "1920 × 1080"},
            {"1600x900", "1600 × 900"},
            {"1280x720", "1280 × 720"},
            {"2560x1440", "2560 × 1440"},
        };
        const float cardH = 64.f + 1.f + 56.f;
        card({x, y, w, cardH});
        const std::string sub = canAdd ? "Add an extra screen with no physical monitor, for streaming or testing."
                                       : "Maximum of 8 virtual screens reached. Remove one above to add another.";
        label(ui_, "Virtual screens", {x + 16.f, y + 12.f, std::max(80.f, w - addW - 48.f), 22.f},
              type::titleSmall, p.colorOnSurface);
        label(ui_, sub, {x + 16.f, y + 34.f, std::max(80.f, w - addW - 48.f), 20.f},
              type::bodySmall, p.colorOnSurfaceVariant);
        pillButton(ui_, "display/addVirtual", x + w - 16.f - addW, y + 16.f, addSpec);
        y += 64.f;
        drawDivider(ui_, x, y, w);
        float cx = x + 16.f;
        for (const auto &[key, text] : presets) {
            const ChipSpec cs{
                .text = text,
                .checkable = true,
                .selected = virtualPreset_ == key,
                .zoomHover = true,
                .enabled = canAdd,
            };
            const float cw = chipWidth(ui_, cs);
            if (cx + cw > x + w - 16.f - hzW - 12.f) break;
            chip(ui_, std::string("display/virtualPreset/") + key, cx, y + 12.f, cs);
            cx += cw + 8.f;
        }
        segmented(ui_, "display/virtualHz", x + w - 16.f - hzW, y + 12.f, hzOpts,
                  std::to_string(virtualRefreshMhz_), canAdd, 12.f);
        y += 56.f + 16.f;
    }

    rotationCard(x, y, w);

    // Scale card (per-monitor when monitors are reported, else global fallback).
    const MonitorInfo *activeMon = activeMonitor();
    {
        const float curScale = activeMon ? std::clamp(float(activeMon->scale), 1.0f, 2.0f) : displayCfg_.scale;
        const int scalePct = int(std::lround(curScale * 100.f));
        const DisplaySliderSpec scaleSlider{
            .id = "scale",
            .title = activeMon ? ("Scale (" + activeMon->name + ")") : "Scale",
            .icon = "zoom_in",
            .range = {1.0f, 2.0f, 0.05f, curScale},
            .scaleUnit = "%",
            .scaleText = [](float v) { return std::to_string(int(std::lround(v * 100.f))) + "%"; },
            .scaleMarks = {1.00f, 1.25f, 1.33f, 1.50f, 1.75f, 2.00f},
            .valueText = std::to_string(scalePct) + "%",
            .enabled = true,
        };
        card({x, y, w, measureDisplaySlider(scaleSlider)});
        drawDisplaySlider(ui_, x, y, w, scaleSlider);
        y += 16.f;
    }

    // ── Color group (per-monitor when supported) ──
    label(ui_, activeMon ? ("Color · " + activeMon->name) : "Color", {x + 4, y, w - 8, 28}, type::titleMedium, p.primary);
    y += 36.f;

    if (activeMon && !activeMon->colorSupported) {
        card({x, y, w, 64.f});
        listRow(ui_, "display/color/unsupported", {x + 4, y + 4, w - 8, 56.f}, {
            .icon = "nightlight",
            .text = "Color adjustment",
            .supportingText = "Hardware color LUT is not supported on this monitor.",
            .flags = kNoHover,
        });
        y += 64.f + 16.f;
    } else {
        const int curTemp = activeMon ? activeMon->colorTemperatureK : displayCfg_.colorTemperatureK;
        const int curContrast = activeMon ? activeMon->contrastPct : displayCfg_.contrastPct;
        const int curGamma = activeMon ? activeMon->gammaPct : displayCfg_.gammaPct;
        const bool curInvert = activeMon ? activeMon->invertColors : displayCfg_.invertColors;
        // Saturation needs the monitor's colour matrix (DRM CTM): hidden where there's none.
        const bool showSaturation = activeMon && activeMon->saturationSupported;
        const int curSaturation = showSaturation ? activeMon->saturationPct : 100;

        const std::string warmthVal = curTemp >= 6500 ? "Off" : (std::to_string(curTemp) + " K");
        const float warmthSliderVal = float(std::clamp(6500 - curTemp, 0, 5000));

        std::vector<DisplaySliderSpec> colorSliders = {
            {
                .id = "warmth",
                .title = "Warmth",
                .subtitle = "Cuts blue light. Fully left is neutral.",
                .icon = "nightlight",
                .range = {0.f, 5000.f, 100.f, warmthSliderVal},
                .scaleStep = 1000.f,
                .scaleText = [](float v) { return v == 0.f ? "Off" : (std::to_string(6500 - int(std::lround(v))) + " K"); },
                .valueText = warmthVal,
            },
            {
                .id = "contrast",
                .title = "Contrast",
                .icon = "contrast",
                .range = {50.f, 150.f, 5.f, float(curContrast)},
                .scaleUnit = "%",
                .scaleStep = 25.f,
                .valueText = std::to_string(curContrast) + "%",
            },
            {
                .id = "gamma",
                .title = "Gamma",
                .subtitle = "Above 1.00 lifts shadows; below deepens them.",
                .icon = "exposure",
                .range = {50.f, 200.f, 5.f, float(curGamma)},
                .scaleStep = 25.f,
                .scaleText = [](float v) {
                    char b[16];
                    std::snprintf(b, sizeof(b), "%.2f", v / 100.f);
                    return std::string(b);
                },
                .valueText = formatGamma(curGamma),
            },
        };
        if (showSaturation)
            colorSliders.push_back({
                .id = "saturation",
                .title = "Saturation",
                .subtitle = "0% is grayscale; above 100% makes colors more vivid.",
                .icon = "palette",
                .range = {0.f, 200.f, 5.f, float(curSaturation)},
                .scaleUnit = "%",
                .scaleStep = 50.f,
                .valueText = std::to_string(curSaturation) + "%",
            });

        const float invertRowH = 56.f;
        const float resetRowH = 56.f;
        float totalH = 0.f;
        for (const auto &s : colorSliders) totalH += measureDisplaySlider(s) + 1.f;
        totalH += invertRowH + 1.f + resetRowH;

        card({x, y, w, totalH});

        for (size_t i = 0; i < colorSliders.size(); ++i) {
            if (i > 0) drawDivider(ui_, x, y, w);
            drawDisplaySlider(ui_, x, y, w, colorSliders[i]);
        }

        drawDivider(ui_, x, y, w);
        drawDisplaySwitch(ui_, "display/invertColors", "Invert colors", "", "invert_colors",
                          curInvert, true, x, y, w);

        drawDivider(ui_, x, y, w);
        const bool canReset = (curTemp != 6500 || curContrast != 100 || curGamma != 100 || curInvert || curSaturation != 100);
        const PillSpec rstSpec{
            .text = "Reset",
            .icon = "restart_alt",
            .variant = PillVariant::Tonal,
            .zoomHover = true,
            .enabled = canReset,
        };
        const float rw = pillWidth(ui_, rstSpec);
        label(ui_, "Reset color", {x + 16.f, y + 16.f, w - rw - 44.f, 24.f}, type::titleSmall,
              canReset ? p.colorOnSurface : fade(p.colorOnSurface, 0.45f));
        pillButton(ui_, "display/resetColor", x + w - 16.f - rw, y + 12.f, rstSpec);
        y += resetRowH;
        y += 16.f;
    }

    // ── Paper grain group ──
    label(ui_, "Paper grain", {x + 4, y, w - 8, 28}, type::titleMedium, p.primary);
    y += 36.f;

    // Paper grain card: Enable switch, Strength slider, Grain size, Texture (the core keeps grain off
    // fullscreen and PiP windows itself, so there's no "hide in fullscreen" switch)
    {
        const bool grainOn = displayCfg_.paperGrainEnabled;
        const float toggleRowH = 64.f;

        const DisplaySliderSpec strSlider{
            .id = "grainStrength",
            .title = "Strength",
            .icon = "opacity",
            .range = {5.f, 100.f, 5.f, float(displayCfg_.paperGrainStrengthPct)},
            .scaleUnit = "%",
            .scaleStep = 25.f,
            .valueText = std::to_string(displayCfg_.paperGrainStrengthPct) + "%",
            .enabled = grainOn,
        };

        const std::vector<Segment> sizeOpts = {
            {"1", "Fine", "", ""}, {"2", "Medium", "", ""}, {"3", "Coarse", "", ""},
        };
        const float sizeW = segmentedWidth(ui_, sizeOpts, 14.f);
        const float sizeRowH = 56.f;

        const std::vector<Segment> texOpts = {
            {"0", "None", "", ""}, {"35", "Light", "", ""}, {"65", "Medium", "", ""}, {"100", "Heavy", "", ""},
        };
        const float texW = segmentedWidth(ui_, texOpts, 12.f);
        const float texRowH = 64.f;

        const float cardH = toggleRowH + 1.f + measureDisplaySlider(strSlider) + 1.f +
                            sizeRowH + 1.f + texRowH;

        card({x, y, w, cardH});

        drawDisplaySwitch(ui_, "display/grainEnabled", "Paper grain",
                          "A light grain over the desktop that softens large flat areas of color.",
                          "grain", grainOn, true, x, y, w);

        drawDivider(ui_, x, y, w);
        drawDisplaySlider(ui_, x, y, w, strSlider);

        drawDivider(ui_, x, y, w);
        label(ui_, "Grain size", {x + 16.f, y + 16.f, w - sizeW - 40.f, 24.f}, type::titleSmall,
              grainOn ? p.colorOnSurface : fade(p.colorOnSurface, 0.45f));
        segmented(ui_, "display/grainSize", x + w - 16.f - sizeW, y + 12.f, sizeOpts,
                  std::to_string(displayCfg_.paperGrainSizePx), grainOn, 14.f);
        y += sizeRowH;

        drawDivider(ui_, x, y, w);
        label(ui_, "Paper texture", {x + 16.f, y + 12.f, w - texW - 40.f, 20.f}, type::titleSmall,
              grainOn ? p.colorOnSurface : fade(p.colorOnSurface, 0.45f));
        label(ui_, "Mottling and fibers mixed into the grain.", {x + 16.f, y + 32.f, w - texW - 40.f, 18.f},
              type::bodySmall, grainOn ? p.colorOnSurfaceVariant : fade(p.colorOnSurfaceVariant, 0.45f));
        segmented(ui_, "display/grainTexture", x + w - 16.f - texW, y + 16.f, texOpts,
                  std::to_string(displayCfg_.paperGrainTexturePct), grainOn, 12.f);
        y += texRowH + 16.f;
    }

    // ── Section 2: Brightness / Backlight (anchor for #backlight) ──
    section("backlight", "Brightness", x, y, w);
    displayBrightness(x, y, w);
}

// One slider per monitor, the same for the built-in panel (its backlight)
// and an external monitor (DDC/CI): the compositor drives both
// (glue/brightness_glue.cpp). The main monitor first: the brightness keys
// and the OSD are its. Below the panel's slider, adaptive brightness.
void App::displayBrightness(float x, float &y, float w) {
    const auto &p = ui_.pal();
    if (brightness_.empty()) {
        card({x, y, w, 64.f});
        listRow(ui_, "display/brightness/none", {x + 4, y + 4, w - 8, 56.f}, {
            .icon = "brightness_medium",
            .text = "Brightness",
            .supportingText = "The compositor reports no monitors.",
            .flags = kNoHover,
        });
        y += 64.f + 16.f;
        return;
    }
    auto infoOf = [&](const std::string &name) -> const MonitorInfo * {
        for (const auto &m : monitors_)
            if (m.name == name) return &m;
        return nullptr;
    };
    auto titleOf = [&](const MonitorBrightnessInfo &b) {
        if (b.internal) return std::string("Built-in display");
        const MonitorInfo *m = infoOf(b.name);
        if (m && !m->model.empty() && m->model != m->name) return m->model;
        return b.name;
    };
    const bool several = brightness_.size() > 1;
    std::vector<DisplaySliderSpec> sliders;
    std::vector<const MonitorBrightnessInfo *> rows;  // without a slider: probing, unsupported
    std::vector<bool> isSlider;
    for (const auto &b : brightness_) {
        const MonitorInfo *m = infoOf(b.name);
        const bool main = m ? m->primary : &b == &brightness_.front();
        std::string sub = b.name;
        if (several && main) sub += " · main: the brightness keys";
        if (b.internal && adaptiveBrightness_ == 1) sub += " · adaptive";
        if (b.ready()) {
            sliders.push_back({
                .id = "bright/" + b.name,
                .title = titleOf(b),
                .subtitle = sub,
                .icon = b.internal ? "laptop" : "monitor",
                .range = {1.f, 100.f, 1.f, float(std::clamp(b.percent, 1, 100))},
                .scaleUnit = "%",
                .scaleStep = 25.f,
                .valueText = std::to_string(std::clamp(b.percent, 1, 100)) + "%",
            });
            isSlider.push_back(true);
        } else {
            isSlider.push_back(false);
        }
        rows.push_back(&b);
    }
    const bool panel = std::any_of(brightness_.begin(), brightness_.end(), [](const MonitorBrightnessInfo &b) { return b.internal && b.ready(); });
    const bool showAdaptive = panel && adaptiveBrightness_ >= 0;
    const bool anyMissing = std::any_of(brightness_.begin(), brightness_.end(), [](const MonitorBrightnessInfo &b) { return !b.ready(); });
    const float rowH = 64.f, switchH = 64.f;  // drawDisplaySwitch's height with a subtitle

    float totalH = 0.f;
    size_t si = 0;
    for (size_t i = 0; i < rows.size(); ++i) totalH += (i ? 1.f : 0.f) + (isSlider[i] ? measureDisplaySlider(sliders[si++]) : rowH);
    if (showAdaptive) totalH += 1.f + switchH;
    card({x, y, w, totalH});

    si = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const MonitorBrightnessInfo &b = *rows[i];
        if (i) drawDivider(ui_, x, y, w);
        if (isSlider[i]) {
            drawDisplaySlider(ui_, x, y, w, sliders[si++]);
            if (b.internal && showAdaptive) {  // the panel's own: right under its slider
                drawDivider(ui_, x, y, w);
                drawDisplaySwitch(ui_, "display/adaptiveBrightness", "Adaptive brightness",
                                  "The built-in display brightens for dark content, bright content held back",
                                  "brightness_auto", adaptiveBrightness_ == 1, true, x, y, w);
            }
            continue;
        }
        const bool probing = b.state == "probing";
        std::string why = probing ? "Asking the monitor…" : b.note.empty() ? "Can't be set from here" : b.note;
        if (!probing && !b.internal) why = "Use the monitor's own buttons · " + why;
        listRow(ui_, "display/brightness/" + b.name, {x + 4, y + 4, w - 8, rowH - 8}, {
            .icon = b.internal ? "laptop" : "monitor",
            .text = titleOf(b) + " · " + b.name,
            .supportingText = why,
            .enabled = false,
            .flags = kNoHover,
        });
        y += rowH;
    }
    y += 16.f;
    if (anyMissing) {
        const PillSpec refSpec{.text = "Ask again", .icon = "refresh", .variant = PillVariant::Tonal, .zoomHover = true};
        const float rw = pillWidth(ui_, refSpec);
        label(ui_, "Monitors answer over DDC/CI: on in the monitor's own menu.", {x + 4.f, y + 8.f, w - rw - 24.f, 20.f},
              type::bodySmall, p.colorOnSurfaceVariant);
        pillButton(ui_, "display/brightness/refresh", x + w - rw, y, refSpec);
        y += 48.f;
    }
}


// ── The monitors' arrangement (more than one monitor) ──
// Each monitor a box in the layout, drawn to fit the card: dragged, it
// follows the pointer; released, it snaps against the nearest edge of
// another (never overlapping) and the compositor takes the layout
// (SET_MONITOR_POSITION, relative to the main monitor's top-left). Below:
// the selected monitor's "Make main" and, for an extra monitor, how many
// windows its one desktop tiles.
namespace {
struct LayoutBox {
    int x, y, w, h;
};
bool overlaps(const LayoutBox &a, const LayoutBox &b) {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}
// `r` placed touching one of `others` (the nearest such spot to where it
// was let go), its edges snapped to theirs when close; unchanged if no
// others.
LayoutBox snapAgainst(LayoutBox r, const std::vector<LayoutBox> &others) {
    if (others.empty()) return r;
    const int snap = std::max(24, std::min(r.w, r.h) / 12);
    auto near = [&](int v, std::initializer_list<int> to) {
        for (int t : to)
            if (std::abs(v - t) <= snap) return t;
        return v;
    };
    LayoutBox best = r;
    long bestD = -1;
    for (const auto &o : others) {
        const int yLo = o.y - r.h + 1, yHi = o.y + o.h - 1, xLo = o.x - r.w + 1, xHi = o.x + o.w - 1;
        const int ySnap = near(std::clamp(r.y, yLo, yHi), {o.y, o.y + o.h - r.h, o.y + (o.h - r.h) / 2});
        const int xSnap = near(std::clamp(r.x, xLo, xHi), {o.x, o.x + o.w - r.w, o.x + (o.w - r.w) / 2});
        const LayoutBox cands[4] = {
            {o.x - r.w, ySnap, r.w, r.h},  // left of it
            {o.x + o.w, ySnap, r.w, r.h},  // right
            {xSnap, o.y - r.h, r.w, r.h},  // above
            {xSnap, o.y + o.h, r.w, r.h},  // below
        };
        for (const auto &c : cands) {
            if (std::any_of(others.begin(), others.end(), [&](const LayoutBox &b) { return overlaps(c, b); })) continue;
            const long dx = c.x - r.x, dy = c.y - r.y, d = dx * dx + dy * dy;
            if (bestD < 0 || d < bestD) bestD = d, best = c;
        }
    }
    return best;
}
constexpr float kNumberRowH = 100.f;  // the numbered workspace's row: its words, then the choice under them
constexpr float kWindowsRowH = 100.f;  // the windows-per-workspace row, the same way, over its preview
constexpr float kPreviewMostH = 220.f, kPreviewNoteH = 32.f;
LayoutBox boxOf(const MonitorInfo &m) {
    return {m.x, m.y, std::max(1, m.logicalWidth > 0 ? m.logicalWidth : m.width), std::max(1, m.logicalHeight > 0 ? m.logicalHeight : m.height)};
}
// Its desktop in miniature, under the choice: the monitor's shape in the row's width.
struct PreviewSize { float w, h; };
PreviewSize previewSize(const MonitorInfo &m, float w) {
    const LayoutBox b = boxOf(m);
    const float k = std::min((w - 32.f) / float(b.w), kPreviewMostH / float(b.h));
    return {std::round(b.w * k), std::round(b.h * k)};
}
// Where it tiles: as the interface layer says, else guessed (its margins, and a bar's room on the main one).
TileArea tileAreaOf(const MonitorInfo &m) {
    const LayoutBox b = boxOf(m);
    if (m.tiles.w > 0 && m.tiles.x + m.tiles.w <= b.w && m.tiles.y + m.tiles.h <= b.h) return m.tiles;
    return {5, 5, std::max(1, b.w - 10 - (m.primary ? 54 : 0)), std::max(1, b.h - 10)};
}
}  // namespace

float App::displayWindowsHeight(const MonitorInfo &m, float w) { return kWindowsRowH + previewSize(m, w).h + kPreviewNoteH; }

// "Windows on this monitor": Auto (as many 640x480 logical cells as fit, the
// interface layer's roles/capacity.cpp) or fewer; kept by the core under the
// monitor's connector name. Under it, that many windows on its desktop.
void App::displayWindowsRow(const MonitorInfo &m, float x, float &y, float w) {
    const auto &p = ui_.pal();
    const TileArea area = tileAreaOf(m);
    const auto cap = stillwater::tiles::capacity(area.w, area.h, 10);
    const int most = cap.total();
    std::vector<Segment> opts = {{"0", "Auto", "", ""}};
    for (int n = 1; n <= most; ++n) opts.push_back({std::to_string(n), std::to_string(n), "", ""});
    label(ui_, m.primary ? "Windows per workspace" : "Windows on this monitor", {x + 16.f, y + 12.f, 220.f, 22.f}, type::titleSmall, p.colorOnSurface);
    const int chosen = m.maxWindows > 0 ? std::min(m.maxWindows, most) : 0;
    char fits[96];
    std::snprintf(fits, sizeof fits, "%s%d × %d fit at this size and scale%s", m.tiles.w > 0 ? "" : "About ", cap.cols, cap.rows,
                  chosen ? "" : ": as many as fit");
    label(ui_, fits, {x + 236.f, y + 12.f, w - 252.f, 22.f}, type::bodySmall, p.colorOnSurfaceVariant, Align::Right);
    float pad = 12.f;
    while (pad > 4.f && segmentedWidth(ui_, opts, pad) > w - 32.f) pad -= 2.f;
    segmented(ui_, "display/maxWindows", x + 16.f, y + 46.f, opts, std::to_string(chosen), true, pad);
    // A number pointed at shows before it's chosen.
    int shown = chosen ? chosen : most;
    for (int n = 0; n <= most; ++n)
        if (ui_.hovered("display/maxWindows/" + std::to_string(n))) shown = n ? n : most;
    const LayoutBox screen = boxOf(m);
    const PreviewSize ps = previewSize(m, w);
    const bool dark = appearCfg_.isDarkMode;
    const std::string &wall = dark && !appearCfg_.darkWallpaperPath.empty() ? appearCfg_.darkWallpaperPath : appearCfg_.wallpaperPath;
    const DesktopPreview d{.screenW = screen.w, .screenH = screen.h, .area = area, .windows = shown,
                           .barPieces = shellLayout_ == "sidebar" && sideStyle_ == "islands"};
    drawDesktopPreview(ui_, "display/preview/" + m.name, {x + std::round((w - ps.w) / 2), y + kWindowsRowH - 4.f, ps.w, ps.h}, d,
                       resolvedAppearanceScheme(appearCfg_, dark), dark, getWallpaperThumb(wall, 640, 360));
    label(ui_, shown == 1 && m.primary ? "Each window opens on a workspace of its own" : "Numbered in the order they open; drag them to rearrange",
          {x + 16.f, y + kWindowsRowH + ps.h + 2.f, w - 32.f, 20.f}, type::bodySmall, p.colorOnSurfaceVariant, Align::Center);
    y += displayWindowsHeight(m, w);
}

void App::displayArrangement(float x, float &y, float w) {
    if (monitors_.size() == 1) {
        // One monitor: no arrangement, only its windows.
        const float top = y, h = displayWindowsHeight(monitors_[0], w) + 8.f;
        card({x, y, w, h});
        float ry = y + 4.f;
        displayWindowsRow(monitors_[0], x, ry, w);
        y = top + h + 16.f;
        return;
    }
    if (monitors_.size() < 2) return;
    const auto &p = ui_.pal();
    const float areaH = 220.f, pad = 20.f;
    const MonitorInfo *sel = activeMonitor();
    const bool selExtra = sel && !sel->primary;
    const float controlsH = sel ? 64.f + displayWindowsHeight(*sel, w) + (selExtra ? kNumberRowH : 0.f) : 0.f;
    card({x, y, w, 52.f + areaH + controlsH});
    label(ui_, "Arrangement", {x + 16.f, y + 14.f, w - 32.f, 24.f}, type::titleSmall, p.colorOnSurface);
    label(ui_, "Drag a monitor to where it stands", {x + 16.f, y + 14.f, w - 32.f, 24.f}, type::bodySmall, p.colorOnSurfaceVariant, Align::Right);
    y += 52.f;
    // The layout's bounds as it stands (not where a dragged monitor is now:
    // the fit holds still under the pointer), fitted to the area.
    std::vector<LayoutBox> boxes;
    for (const auto &m : monitors_) boxes.push_back(boxOf(m));
    int x0 = boxes[0].x, y0 = boxes[0].y, x1 = x0 + boxes[0].w, y1 = y0 + boxes[0].h;
    for (const auto &b : boxes) x0 = std::min(x0, b.x), y0 = std::min(y0, b.y), x1 = std::max(x1, b.x + b.w), y1 = std::max(y1, b.y + b.h);
    for (size_t i = 0; i < monitors_.size(); ++i)
        if (monitors_[i].name == arrangeDrag_ && arrangeMoved_) boxes[i].x = arrangeX_, boxes[i].y = arrangeY_;
    // Room around it to drag into (a quarter of the layout each way).
    const float slackX = (x1 - x0) * 0.25f, slackY = (y1 - y0) * 0.25f;
    const float lw = (x1 - x0) + 2 * slackX, lh = (y1 - y0) + 2 * slackY;
    const float k = std::min((w - 2 * pad) / lw, (areaH - 2 * pad) / lh);
    const float ox = x + (w - lw * k) / 2 - (x0 - slackX) * k, oy = y + (areaH - lh * k) / 2 - (y0 - slackY) * k;
    const SkPoint ptr = ui_.pointer();
    for (size_t i = 0; i < monitors_.size(); ++i) {
        const MonitorInfo &m = monitors_[i];
        const std::string id = "display/arrange/" + m.name;
        LayoutBox b = boxes[i];
        Box r{ox + b.x * k, oy + b.y * k, b.w * k, b.h * k};
        if (ui_.pressed(id)) {
            if (arrangeDrag_ != m.name) {
                arrangeDrag_ = m.name;
                arrangeGrabX_ = ptr.x() - r.x;
                arrangeGrabY_ = ptr.y() - r.y;
                arrangeMoved_ = false;
            }
            if (ui_.dragging(id)) {
                arrangeMoved_ = true;
                arrangeX_ = static_cast<int>(std::lround((ptr.x() - arrangeGrabX_ - ox) / k));
                arrangeY_ = static_cast<int>(std::lround((ptr.y() - arrangeGrabY_ - oy) / k));
                r.x = ox + arrangeX_ * k;
                r.y = oy + arrangeY_ * k;
            }
        }
        const bool isSel = sel && sel->name == m.name;
        const bool hot = ui_.hovered(id) || ui_.pressed(id);
        ui_.hit(id, r, 8.f, kDrag);
        const auto body = m.primary ? p.primaryContainer : p.surfaceContainerHighest;
        fill(ui_, r, 8.f, hot ? fade(body, 1.f) : fade(body, 0.92f));
        if (isSel) stroke(ui_, r.inset(1, 1), 7.f, 2.f, p.primary);
        else stroke(ui_, r.inset(0.5f, 0.5f), 7.5f, 1.f, p.outlineVariant);
        const auto ink = m.primary ? p.colorOnPrimaryContainer : p.colorOnSurface;
        label(ui_, m.name, {r.x + 6.f, r.y + r.h / 2 - 18.f, r.w - 12.f, 20.f}, type::labelLarge, ink, Align::Center);
        label(ui_, m.primary ? "Main" : std::to_string(m.width) + " × " + std::to_string(m.height), {r.x + 6.f, r.y + r.h / 2 + 2.f, r.w - 12.f, 18.f},
              type::bodySmall, fade(ink, 0.8f), Align::Center);
    }
    y += areaH;
    if (!sel) return;
    drawDivider(ui_, x, y, w);
    if (!sel->primary) {
        const PillSpec mainSpec{.text = "Make main", .icon = "monitor", .variant = PillVariant::Tonal, .zoomHover = true};
        const float mw = pillWidth(ui_, mainSpec);
        label(ui_, sel->name + " shows one desktop of its own", {x + 16.f, y + 20.f, w - mw - 48.f, 24.f}, type::bodyMedium, p.colorOnSurfaceVariant);
        pillButton(ui_, "display/makeMain", x + w - 16.f - mw, y + 16.f, mainSpec);
        y += 64.f;
        drawDivider(ui_, x, y, w);
        displayWindowsRow(*sel, x, y, w);
        drawDivider(ui_, x, y, w);
        // The number it is: Super+N goes there, as to a numbered workspace.
        std::vector<Segment> nums = {{"0", "None", "", ""}};
        for (int n = 1; n <= 10; ++n)
            nums.push_back({std::to_string(n), std::to_string(n), "", "Super+" + std::to_string(n % 10)});
        label(ui_, "Numbered workspace", {x + 16.f, y + 12.f, 180.f, 22.f}, type::titleSmall, p.colorOnSurface);
        label(ui_, sel->workspace ? "Super+" + std::to_string(sel->workspace % 10) + " goes to this monitor" : std::string("Its Super+number key goes to this monitor"),
              {x + 196.f, y + 12.f, w - 212.f, 22.f}, type::bodySmall, p.colorOnSurfaceVariant, Align::Right);
        float pad = 12.f;
        while (pad > 4.f && segmentedWidth(ui_, nums, pad) > w - 32.f) pad -= 2.f;
        segmented(ui_, "display/workspace", x + 16.f, y + 46.f, nums, std::to_string(sel->workspace), true, pad);
        y += kNumberRowH;
    } else {
        label(ui_, sel->name + " is the main monitor: the workspaces, the bars and the overview", {x + 16.f, y + 20.f, w - 32.f, 24.f},
              type::bodyMedium, p.colorOnSurfaceVariant);
        y += 64.f;
        drawDivider(ui_, x, y, w);
        displayWindowsRow(*sel, x, y, w);
    }
    y += 16.f;
}

// A monitor let go in the arrangement: snapped against the others and sent.
// Dragging the main one moves the others instead (it stays at 0,0).
void App::commitArrangement() {
    const std::string name = arrangeDrag_;
    const bool moved = arrangeMoved_;
    arrangeDrag_.clear();
    arrangeMoved_ = false;
    if (name.empty()) return;
    selectedMonitor_ = name;
    if (!moved) return;  // a click: just selected
    const MonitorInfo *dragged = nullptr;
    std::vector<LayoutBox> others;
    for (const auto &m : monitors_) {
        if (m.name == name) dragged = &m;
        else others.push_back(boxOf(m));
    }
    if (!dragged) return;
    LayoutBox r = boxOf(*dragged);
    r.x = arrangeX_, r.y = arrangeY_;
    const LayoutBox at = snapAgainst(r, others);
    if (dragged->primary) {
        for (const auto &m : monitors_)
            if (!m.primary) sendWmMonitorPosition(m.name, m.x - at.x, m.y - at.y);
    } else {
        sendWmMonitorPosition(name, at.x, at.y);
    }
    monitors_ = fetchWmMonitors();
}

}  // namespace settings
