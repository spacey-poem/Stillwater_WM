#include "app.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

namespace settings {
using namespace kit;

namespace {

std::pair<double, double> cpuFreqBoundsGhz() {
    static const auto bounds = []() -> std::pair<double, double> {
        auto readKhz = [](const char *path) -> double {
            std::ifstream in(path);
            double khz = 0;
            return (in >> khz) && khz > 0 ? khz / 1000000.0 : 0.0;
        };
        const double mx = readKhz("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq");
        const double base = readKhz("/sys/devices/system/cpu/cpu0/cpufreq/base_frequency");
        return {mx > 0 ? mx : 4.4, base > 0 ? base : 1.7};
    }();
    return bounds;
}

std::string formatGhz(double ghz) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f GHz", ghz);
    return buf;
}

std::string profileDisplayName(const std::string &p) {
    if (p == "power-saver") return "Power saver";
    if (p == "performance") return "Performance";
    return "Balanced";
}

struct SliderRowSpec {
    std::string id;
    std::string title;
    std::string subtitle;
    SliderRange range;
    std::string scaleUnit;
    float scaleStep = 0;
    std::function<std::string(float)> scaleText;
    std::string valueText;
    std::string minLabel;
    std::string maxLabel;
    std::string timerKey;
    std::string resetId;
    bool enabled = true;
};

void drawDivider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + 16, y, w - 32, 1}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

float measureSliderRow(Ui &ui, const SliderRowSpec &s, float w) {
    const bool hasSub = !s.subtitle.empty();
    (void)ui;
    (void)w;
    return hasSub ? 104.f : 88.f;
}

void drawSliderRow(Ui &ui, float x, float &y, float w, const SliderRowSpec &s, const TimersState *timers = nullptr) {
    const auto &P = ui.pal();
    const float h = measureSliderRow(ui, s, w);
    const float pad = 16.f;

    // Top header: title (+ optional subtitle) on left; optional timer / reset + value pill on right.
    const PillSpec valPill{.text = s.valueText, .variant = PillVariant::Tonal, .compact = true, .enabled = false, .flags = 0};
    const float valW = pillWidth(ui, valPill);
    float rightX = x + w - pad - valW;

    // Value pill at top-right (mirrors SliderRow.qml secondaryContainer badge).
    rect(ui, {rightX, y + 12, valW, 24}, 12, s.enabled ? P.secondaryContainer : fade(P.surfaceContainerHighest, 0.7f));
    label(ui, s.valueText, {rightX, y + 12, valW, 24}, type::labelSmall,
          s.enabled ? P.colorOnSecondaryContainer : fade(P.colorOnSurface, 0.45f), Align::Center);

    if (!s.resetId.empty()) {
        const PillSpec rst{.text = "Reset", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        const float rw = pillWidth(ui, rst);
        rightX -= rw + 6.f;
        pillButton(ui, s.resetId, rightX, y + 8, rst);
    }

    if (!s.timerKey.empty() && timers) {
        const TimerSlot slot = timerSlot(*timers, s.timerKey);
        const PillSpec tSpec{
            .text = slot.active ? slot.badgeText : "Timer",
            .icon = "schedule",
            .variant = slot.active ? PillVariant::Tonal : PillVariant::Outlined,
            .compact = true,
            .zoomHover = true,
            .enabled = slot.available,
        };
        const float tw = pillWidth(ui, tSpec);
        rightX -= tw + 6.f;
        pillButton(ui, "timer/" + s.timerKey, rightX, y + 8, tSpec);
        ui.tip("timer/" + s.timerKey, slot.note);
    }

    const float titleMaxW = std::max(80.f, rightX - (x + pad) - 8.f);
    label(ui, s.title, {x + pad, y + 12, titleMaxW, 22}, type::titleSmall,
          s.enabled ? P.colorOnSurface : fade(P.colorOnSurface, 0.45f));
    if (!s.subtitle.empty()) {
        label(ui, s.subtitle, {x + pad, y + 32, titleMaxW, 18}, type::bodySmall,
              s.enabled ? P.colorOnSurfaceVariant : fade(P.colorOnSurface, 0.38f));
    }

    // Track with values written cleanly below it (avoids redundant side min/max labels).
    const float trackTop = y + (s.subtitle.empty() ? 36.f : 52.f);
    const float sbX = x + pad;
    const float sbW = std::max(120.f, w - 2.f * pad);
    seekBar(ui, "power/slider/" + s.id, {sbX, trackTop, sbW, 28}, {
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

void drawProfileTabs(Ui &ui, float x, float y, float w, float h,
                     const std::string &selectedTab, const std::string &activeProfile) {
    const auto &P = ui.pal();
    struct TabItem { const char *id; const char *label; const char *icon; };
    static constexpr TabItem kTabs[] = {
        {"power-saver", "Power saver", "eco"},
        {"balanced", "Balanced", "balance"},
        {"performance", "Performance", "rocket_launch"},
    };
    const float tabW = w / 3.f;
    int selIdx = 1;
    for (int i = 0; i < 3; ++i)
        if (selectedTab == kTabs[i].id) selIdx = i;

    const float indX = ui.ease("power/tab#x", x + float(selIdx) * tabW + 20.f, "standard", true);
    const float indW = std::max(40.f, tabW - 40.f);

    for (int i = 0; i < 3; ++i) {
        const Box tb{x + float(i) * tabW, y, tabW, h};
        const std::string hitId = std::string("power/tab/") + kTabs[i].id;
        const bool sel = i == selIdx;
        const bool isActiveMode = activeProfile == kTabs[i].id;
        stateLayer(ui, hitId, tb, radiusSm, P.colorOnSurface, {.zoomHover = true});
        const auto fg = sel ? P.primary : P.colorOnSurfaceVariant;
        const std::string txt = isActiveMode ? (std::string(kTabs[i].label) + " •") : std::string(kTabs[i].label);
        const Font f = sel ? type::titleSmall : type::bodyMedium;
        const float tw = textWidth(ui, txt, f);
        const float groupW = 18.f + 6.f + tw;
        const float sx = tb.cx() - groupW / 2.f;
        glyph(ui, kTabs[i].icon, sx + 9.f, tb.cy(), 18, fg, sel ? 1.f : 0.f);
        text(ui, txt, sx + 24.f, midBaseline(ui, f, tb.y, tb.h), f, fg);
    }
    fill(ui, {indX, y + h - 3.f, indW, 3.f}, 1.5f, P.primary);
}

void drawSwitchRow(Ui &ui, const std::string &id, const std::string &title, const std::string &subtitle,
                   const std::string &icon, bool checked, float x, float &y, float w) {
    const ListRowSpec spec{
        .icon = icon,
        .text = title,
        .supportingText = subtitle,
        .trailingWidth = kSwitchW,
        .flags = kClick,
    };
    const float h = listRowHeight(spec) + 8.f;
    const Box slot = listRow(ui, id, {x + 4, y + 4, w - 8, h - 8}, spec);
    toggleSwitch(ui, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, checked, true, false);
    y += h;
}

float fitSegmentPadding(Ui &ui, const std::vector<Segment> &opts, float maxW) {
    for (float pad : {14.f, 10.f, 8.f, 6.f}) {
        if (segmentedWidth(ui, opts, pad) <= maxW) return pad;
    }
    return 6.f;
}

}  // namespace

std::string App::effectivePowerTab() const {
    if (powerTab_ == "power-saver" || powerTab_ == "balanced" || powerTab_ == "performance") return powerTab_;
    if (status_.battery.profile == "power-saver" || status_.battery.profile == "balanced" || status_.battery.profile == "performance")
        return status_.battery.profile;
    return "balanced";
}

double App::effectivePl1Limit(const std::string &profile) const {
    if (profile == "power-saver") return status_.battery.limitPowerSaver;
    if (profile == "performance") return status_.battery.limitPerformance;
    return status_.battery.limitBalanced;
}

SliderRange App::powerSliderRange(const std::string &k) const {
    const auto &b = status_.battery;
    if (k == "pl1") {
        const float cur = powerPl1Draft_ >= 0 ? float(powerPl1Draft_)
                                              : float(effectivePl1Limit(effectivePowerTab()) > 0
                                                          ? effectivePl1Limit(effectivePowerTab())
                                                          : b.pl1Default);
        return {4.f, float(std::max(8, b.pl1Max)), 1.f, cur};
    }
    if (k == "maxperf") {
        const float cur = powerMaxPerfDraft_ >= 0 ? float(powerMaxPerfDraft_) : float(b.maxPerfPct);
        return {30.f, 100.f, 5.f, cur};
    }
    if (k == "dim") return {0.f, 300.f, 10.f, float(powerIdle_.dimTimeout)};
    if (k == "dimBright") return {1.f, 50.f, 1.f, float(powerIdle_.dimBrightness)};
    if (k == "lock") return {0.f, 1800.f, 30.f, float(powerIdle_.lockTimeout)};
    if (k == "dpms") return {0.f, 1800.f, 30.f, float(powerIdle_.dpmsTimeout)};
    if (k == "suspend") return {0.f, 3600.f, 60.f, float(powerIdle_.suspendTimeout)};
    if (k == "kbdBright") return {0.f, 100.f, 5.f, float(kbdBacklight_.percent)};
    if (k == "kbdDim") return {0.f, 120.f, 5.f, float(powerIdle_.kbdDimTimeout)};
    return {0.f, 100.f, 1.f, 0.f};
}

void App::updatePowerSliderDraft(const std::string &k, float value) {
    const int iv = int(std::lround(value));
    if (k == "pl1") powerPl1Draft_ = std::round(value);
    else if (k == "maxperf") powerMaxPerfDraft_ = std::clamp(iv, 30, 100);
    else if (k == "dim") powerIdle_.dimTimeout = std::clamp(iv, 0, 300);
    else if (k == "dimBright") powerIdle_.dimBrightness = std::clamp(iv, 1, 50);
    else if (k == "lock") powerIdle_.lockTimeout = std::clamp(iv, 0, 1800);
    else if (k == "dpms") powerIdle_.dpmsTimeout = std::clamp(iv, 0, 1800);
    else if (k == "suspend") powerIdle_.suspendTimeout = std::clamp(iv, 0, 3600);
    else if (k == "kbdBright") kbdBacklight_.percent = std::clamp(iv, 0, 100);
    else if (k == "kbdDim") powerIdle_.kbdDimTimeout = std::clamp(iv, 0, 120);
}

void App::commitPowerSlider(const std::string &k, float value) {
    updatePowerSliderDraft(k, value);
    if (readOnly_) {
        powerPl1Draft_ = -1;
        powerMaxPerfDraft_ = -1;
        powerIdle_ = powerIdleSaved_;
        kbdBacklight_.percent = kbdSavedPercent_;
        notify({Notice::Info, "Read-only mode: no system setting was changed."});
        return;
    }
    if (k == "pl1") {
        const double v = std::round(std::clamp(double(value), 4.0, double(std::max(8, status_.battery.pl1Max))));
        powerPl1Draft_ = -1;
        send({Command::FanProfileLimit, effectivePowerTab(), {}, v});
    } else if (k == "maxperf") {
        const int v = std::clamp(int(std::lround(value)), 30, 100);
        powerMaxPerfDraft_ = -1;
        send({Command::FanMaxPerfPct, {}, {}, double(v)});
    } else if (k == "kbdBright") {
        const int v = std::clamp(int(std::lround(value)), 0, 100);
        kbdSavedPercent_ = v;
        if (!setKbdBacklightPercent(v)) notify({Notice::Error, "Could not run kbd-backlight"});
    } else {
        if (writePowerConf(powerIdle_)) {
            powerIdleSaved_ = powerIdle_;
        } else {
            powerIdle_ = powerIdleSaved_;
            notify({Notice::Error, "Could not save power.conf"});
        }
    }
}

void App::power(float x, float &y, float w) {
    const auto &p = ui_.pal();
    const auto &b = status_.battery;

    // ── Power mode ──
    section("power", "Power mode", x, y, w);
    std::string modeSub = "Balance battery life and performance";
    if (b.profile.empty()) modeSub = "Power-profiles-daemon is unavailable";
    else if (!b.profileDegraded.empty()) modeSub = "Reduced performance: " + b.profileDegraded;
    else if (b.profileHolds > 0)
        modeSub = b.profileHoldReason.empty() ? "Profile held by an active application" : ("Held: " + b.profileHoldReason);

    const std::vector<Segment> profileOpts = {
        {"power-saver", "Power saver", "eco", "Power saver"},
        {"balanced", "Balanced", "balance", "Balanced"},
        {"performance", "Performance", "rocket_launch", "Performance"},
    };
    const float modePad = fitSegmentPadding(ui_, profileOpts, w - 32.f);
    const float modeH = b.profile.empty() ? 64.f : 112.f;
    card({x, y, w, modeH});
    row("power/status", "Power mode", modeSub, "bolt", x, y, w);
    if (!b.profile.empty()) {
        segmented(ui_, "profile", x + 16, y + 6, profileOpts, b.profile, true, modePad);
        y += 56.f;
    } else {
        y += 8.f;
    }
    y += 16.f;

    // ── Processor power (FanControl, per-profile tab for PL1) ──
    if (b.fanAvailable) {
        section("cpu", "Processor power", x, y, w);
        const std::string tab = effectivePowerTab();
        const double rawLimit = effectivePl1Limit(tab);
        const double pl1Val = powerPl1Draft_ >= 0 ? powerPl1Draft_ : (rawLimit > 0 ? rawLimit : double(b.pl1Default));
        const bool isCustomPl1 = rawLimit > 0 || powerPl1Draft_ >= 0;
        const int maxPerfVal = powerMaxPerfDraft_ >= 0 ? powerMaxPerfDraft_ : b.maxPerfPct;

        const SliderRowSpec pl1Row{
            .id = "pl1",
            .title = "Sustained power limit",
            .subtitle = "Steady limit for " + profileDisplayName(tab) + (tab == b.profile ? " (active)" : "") +
                        "; default " + std::to_string(b.pl1Default) + " W",
            .range = {4.f, float(std::max(8, b.pl1Max)), 1.f, float(pl1Val)},
            .scaleUnit = " W",
            .scaleStep = 0,
            .valueText = isCustomPl1 ? (std::to_string(int(std::lround(pl1Val))) + " W")
                                     : ("Default (" + std::to_string(b.pl1Default) + " W)"),
            .minLabel = "4 W",
            .maxLabel = std::to_string(b.pl1Max) + " W",
            .resetId = isCustomPl1 ? "fan/pl1/reset" : "",
        };
        const auto [turboGhz, baseGhz] = cpuFreqBoundsGhz();
        const double capGhz = (b.turboEnabled ? turboGhz : baseGhz) * (double(maxPerfVal) / 100.0);
        const SliderRowSpec maxPerfRow{
            .id = "maxperf",
            .title = "Speed ceiling",
            .subtitle = "Maximum processor P-state frequency; lowers peak voltage",
            .range = {30.f, 100.f, 5.f, float(maxPerfVal)},
            .scaleUnit = "%",
            .scaleStep = 10.f,
            .valueText = std::to_string(maxPerfVal) + "% · max " + formatGhz(capGhz),
            .minLabel = "30%",
            .maxLabel = "100%",
        };

        const float tabH = 48.f;
        const float pl1H = measureSliderRow(ui_, pl1Row, w);
        const float clampH = 64.f;
        const float pstateH = b.pstateAvailable ? (64.f + measureSliderRow(ui_, maxPerfRow, w)) : 0.f;
        card({x, y, w, tabH + pl1H + clampH + pstateH});

        drawProfileTabs(ui_, x, y, w, tabH, tab, b.profile);
        drawDivider(ui_, x, y + tabH - 1, w);
        y += tabH;

        drawSliderRow(ui_, x, y, w, pl1Row);
        drawDivider(ui_, x, y, w);
        drawSwitchRow(ui_, "fan/clamp", "Tame burst power spikes (PL2)",
                      "Cap short turbo bursts near " + std::to_string(b.pl2Default) + " W",
                      "speed", b.clampBursts, x, y, w);

        if (b.pstateAvailable) {
            drawDivider(ui_, x, y, w);
            const std::string turboSub = b.turboEnabled
                ? ("Boosts clock speed up to " + formatGhz(turboGhz) + " under load")
                : ("Boost off — capped at " + formatGhz(baseGhz) + " base clock");
            drawSwitchRow(ui_, "fan/turbo", "Turbo boost",
                          turboSub,
                          "bolt", b.turboEnabled, x, y, w);
            drawDivider(ui_, x, y, w);
            drawSliderRow(ui_, x, y, w, maxPerfRow);
        }
        y += 16.f;
    }

    // ── Stay awake (a settings timer on stayAwake) ──
    {
        section("awake", "Stay awake", x, y, w);
        const TimerSlot stay = timerSlot(settingsd_.timers(), "stayAwake");
        const PillSpec btn{.text = stay.active ? stay.badgeText : "Keep awake...", .icon = "schedule",
                           .variant = stay.active ? PillVariant::Tonal : PillVariant::Outlined,
                           .compact = true, .zoomHover = true, .enabled = stay.available};
        const float bw = pillWidth(ui_, btn);
        card({x, y, w, 64});
        const ListRowSpec awakeRow{
            .icon = "lightbulb",
            .text = "Stay awake",
            .supportingText = stay.active ? stay.note : "Keep screen on temporarily without changing idle settings",
            .trailingWidth = bw,
            .flags = kNoHover,
        };
        const Box slot = listRow(ui_, "awake/row", {x + 4, y + 4, w - 8, 56}, awakeRow);
        pillButton(ui_, "timer/stayAwake", slot.x, slot.cy() - pillHeight(btn) / 2.f, btn);
        ui_.tip("timer/stayAwake", stay.note);
        y += 64.f + 16.f;
    }

    // ── When idle ──
    {
        section("idle", "When idle", x, y, w);
        const std::string warn = idleConflictWarning(powerIdle_);
        if (!warn.empty()) {
            const auto linesWarn = wrap(ui_, warn, type::bodySmall, w - 58.f, 2);
            const float warnH = std::max(40.f, 18.f + 16.f * float(linesWarn.size()));
            rect(ui_, {x, y, w, warnH}, radiusMd, fade(p.errorColor, 0.14f), 1, fade(p.errorColor, 0.35f));
            glyph(ui_, "warning", x + 24, y + warnH / 2.f, 18, p.errorColor);
            lines(ui_, linesWarn, x + 44, y + (warnH - 16.f * float(linesWarn.size())) / 2.f + 12.f, 16, type::bodySmall, p.errorColor);
            y += warnH + 12.f;
        }

        const auto fmtDur = [](float v) { return formatDuration(int(std::lround(v))); };
        const std::vector<SliderRowSpec> idleSliders = {
            {"dim", "Dim the screen after", "", {0.f, 300.f, 10.f, float(powerIdle_.dimTimeout)}, "", 60.f, fmtDur,
             formatDuration(powerIdle_.dimTimeout), "Never", "5 min", "dimTimeout", "", true},
            {"dimBright", "Dimmed brightness", "", {1.f, 50.f, 1.f, float(powerIdle_.dimBrightness)}, "%", 10.f, nullptr,
             std::to_string(powerIdle_.dimBrightness) + "%", "1%", "50%", "", "", powerIdle_.dimTimeout > 0},
            {"lock", "Lock after", "", {0.f, 1800.f, 30.f, float(powerIdle_.lockTimeout)}, "", 300.f, fmtDur,
             formatDuration(powerIdle_.lockTimeout), "Never", "30 min", "lockTimeout", "", true},
            {"dpms", "Turn screens off after", "", {0.f, 1800.f, 30.f, float(powerIdle_.dpmsTimeout)}, "", 300.f, fmtDur,
             formatDuration(powerIdle_.dpmsTimeout), "Never", "30 min", "dpmsTimeout", "", true},
            {"suspend", "Suspend after", "", {0.f, 3600.f, 60.f, float(powerIdle_.suspendTimeout)}, "", 600.f, fmtDur,
             formatDuration(powerIdle_.suspendTimeout), "Never", "1 h", "suspendTimeout", "", true},
        };
        float cardH = 64.f;  // Wait for downloads switch row
        for (const auto &s : idleSliders) cardH += measureSliderRow(ui_, s, w);
        card({x, y, w, cardH});
        for (const auto &s : idleSliders) {
            drawSliderRow(ui_, x, y, w, s, &settingsd_.timers());
            drawDivider(ui_, x, y, w);
        }
        drawSwitchRow(ui_, "power/transferHold", "Wait for downloads",
                      "Delay suspend while active file transfers are running",
                      "downloading", transferHold_, x, y, w);
        y += 16.f;
    }

    // ── Keyboard backlight ──
    if (kbdBacklight_.available) {
        section("keyboard", "Keyboard backlight", x, y, w);
        const auto fmtDur = [](float v) { return formatDuration(int(std::lround(v))); };
        const SliderRowSpec bright{
            .id = "kbdBright",
            .title = "Brightness",
            .range = {0.f, 100.f, 5.f, float(kbdBacklight_.percent)},
            .scaleUnit = "%",
            .scaleStep = 25.f,
            .valueText = std::to_string(kbdBacklight_.percent) + "%",
            .minLabel = "0%",
            .maxLabel = "100%",
        };
        const SliderRowSpec dimAfter{
            .id = "kbdDim",
            .title = "Turn off after",
            .range = {0.f, 120.f, 5.f, float(powerIdle_.kbdDimTimeout)},
            .scaleStep = 30.f,
            .scaleText = fmtDur,
            .valueText = formatDuration(powerIdle_.kbdDimTimeout),
            .minLabel = "Never",
            .maxLabel = "2 min",
            .timerKey = "kbdDimTimeout",
        };
        card({x, y, w, measureSliderRow(ui_, bright, w) + measureSliderRow(ui_, dimAfter, w)});
        drawSliderRow(ui_, x, y, w, bright);
        drawDivider(ui_, x, y, w);
        drawSliderRow(ui_, x, y, w, dimAfter, &settingsd_.timers());
        y += 16.f;
    }
}

}  // namespace settings
