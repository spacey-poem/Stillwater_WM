#include "plugin.hpp"
#include "power_prefs.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace settings::plugins {
using namespace stillwater::ui::kit;

namespace {

// Packed inline SVG icon for the Power plugin (24x24 bolt).
constexpr const char *kPowerIconSvg =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="currentColor"><path d="M11 21h-1l1-7H7.5c-.58 0-.57-.32-.38-.66.19-.34.05-.08.07-.12C8.48 10.94 10.42 7.54 13 3h1l-1 7h3.5c.49 0 .56.33.47.51l-.07.15C12.96 17.55 11 21 11 21z"/></svg>)";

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

float measureSliderRow(const SliderRowSpec &s) {
    return s.subtitle.empty() ? 88.f : 104.f;
}

void drawSliderRow(Ui &ui, float x, float &y, float w, const SliderRowSpec &s, const TimersState *timers = nullptr) {
    const auto &P = ui.pal();
    const float h = measureSliderRow(s);
    const float pad = 16.f;

    const PillSpec valPill{.text = s.valueText, .variant = PillVariant::Tonal, .compact = true, .enabled = false, .flags = 0};
    const float valW = pillWidth(ui, valPill);
    float rightX = x + w - pad - valW;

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

    const float trackTop = y + (s.subtitle.empty() ? 36.f : 52.f);
    const float sbX = x + pad;
    const float sbW = std::max(120.f, w - 2.f * pad);
    seekBar(ui, "power/slider/" + s.id, {sbX, trackTop, sbW, 28}, {
        .range = s.range,
        .scaleUnit = s.scaleUnit,
        .scaleStep = s.scaleStep,
        .scaleShown = true,
        .scaleText = s.scaleText,
        .enabled = s.enabled,
    });
    y += h;
}

void drawSwitchRow(Ui &ui, const std::string &id, const std::string &title, const std::string &sub,
                   const std::string &icon, bool checked, float x, float &y, float w, bool enabled = true) {
    ListRowSpec spec;
    spec.icon = icon;
    spec.text = title;
    spec.supportingText = sub;
    spec.trailingWidth = kSwitchW;
    spec.enabled = enabled;
    const Box slot = listRow(ui, id, {x + 4, y + 4, w - 8, 56}, spec);
    toggleSwitch(ui, id + "/sw", slot.x, slot.cy() - kSwitchH / 2.f, checked, enabled, false);
    y += 64.f;
}

void drawProfileTabs(Ui &ui, float x, float y, float w, float h, const std::string &tab, const std::string &activeProfile) {
    const auto &P = ui.pal();
    struct TabDef { const char *id; const char *label; };
    static const TabDef tabs[3] = {
        {"power-saver", "Saver"},
        {"balanced", "Balanced"},
        {"performance", "Performance"},
    };
    const float tabW = w / 3.f;
    for (int i = 0; i < 3; ++i) {
        const bool sel = (tab == tabs[i].id);
        const bool isActive = (activeProfile == tabs[i].id);
        const Box tb{x + tabW * float(i), y, tabW, h};
        const std::string id = std::string("power/tab/") + tabs[i].id;
        stateLayer(ui, id, tb, 0, P.colorOnSurface, {.zoomHover = false, .selected = sel});
        const std::string textStr = std::string(tabs[i].label) + (isActive ? " ·" : "");
        label(ui, textStr, tb, type::titleSmall, sel ? P.primary : P.colorOnSurfaceVariant, Align::Center);
        if (sel) {
            const float indW = std::min(64.f, tabW - 24.f);
            fill(ui, {tb.x + (tabW - indW) / 2.f, y + h - 3.f, indW, 3.f}, 1.5f, P.primary);
        }
    }
}

float fitSegmentPadding(Ui &ui, const std::vector<Segment> &opts, float maxW) {
    for (float pad : {14.f, 10.f, 8.f, 6.f}) {
        if (segmentedWidth(ui, opts, pad) <= maxW) return pad;
    }
    return 6.f;
}

float evalSliderRatio(const SliderRange &r, float ratio) {
    float v = r.from + std::clamp(ratio, 0.f, 1.f) * (r.to - r.from);
    if (r.step > 0.f) v = r.from + std::round((v - r.from) / r.step) * r.step;
    return std::clamp(v, r.from, r.to);
}

} // namespace

class PowerSettingsPlugin : public SettingsPlugin {
public:
    std::string id() const override { return "power"; }
    std::string version() const override { return "1.0.0"; }
    uint32_t requiredCaps() const override {
        return CapReadPower | CapWritePower | CapTimers | CapNotify | CapKbdBacklight | CapPowerProfile | CapIdleConfig;
    }

    PluginPageSpec pageSpec() const override {
        return {
            .groupId = "power",
            .position = 0, // First in the Power section (before Cooling & Battery)
            .pageId = "power",
            .title = "Power",
            .subtitle = "Power mode, idle, sleep and backlight",
            .iconName = "bolt",
            .iconSvg = kPowerIconSvg,
            .sections = {
                {"power", "Power mode", "power mode profile saver battery saver low power balanced performance power"},
                {"cpu", "Processor power", "processor cpu power limit pl1 pl2 burst turbo boost speed ceiling frequency watts pstate"},
                {"awake", "Stay awake", "stay awake keep awake caffeine screen on timer"},
                {"idle", "When idle", "idle dim screen brightness lock dpms off suspend sleep downloads transfer wait"},
                {"keyboard", "Keyboard backlight", "keyboard backlight brightness dim timeout turn off"},
            },
        };
    }

    void init(SettingsHost &host) override {
        SettingsPlugin::init(host);
        idleDraft_ = host.powerIdle();
        syncKbdDrafts(host.kbdBacklights());
    }

    void onPageEnter() override {
        if (!host_) return;
        idleDraft_ = host_->powerIdle();
        syncKbdDrafts(host_->kbdBacklights());
        pl1Draft_ = -1.0;
        maxPerfDraft_ = -1;
    }

    void render(Ui &ui, float x, float &y, float w) override {
        if (!host_) return;
        const auto &p = ui.pal();
        const auto &b = host_->batteryInfo();
        if (pl1Draft_ < 0 && maxPerfDraft_ < 0) {
            // Keep idle/kbd drafts synced when not actively dragging
            if (!dragging_) {
                idleDraft_ = host_->powerIdle();
                syncKbdDrafts(host_->kbdBacklights());
            }
        }

        // ── Power mode ──
        host_->section("power", "Power mode", x, y, w);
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
        const float modePad = fitSegmentPadding(ui, profileOpts, w - 32.f);
        const float modeH = b.profile.empty() ? 64.f : 112.f;
        host_->card({x, y, w, modeH});
        listRow(ui, "power/status", {x + 4, y, w - 8, 56}, {
            .icon = "bolt",
            .text = "Power mode",
            .supportingText = modeSub,
            .flags = kNoHover,
        });
        y += 56.f;
        if (!b.profile.empty()) {
            segmented(ui, "profile", x + 16, y + 6, profileOpts, b.profile, true, modePad);
            y += 56.f;
        } else {
            y += 8.f;
        }
        y += 16.f;

        // ── Processor power ──
        if (b.fanAvailable) {
            host_->section("cpu", "Processor power", x, y, w);
            const std::string tab = effectiveTab();
            const double rawLimit = effectivePl1Limit(tab);
            const double pl1Val = pl1Draft_ >= 0 ? pl1Draft_ : (rawLimit > 0 ? rawLimit : double(b.pl1Default));
            const bool isCustomPl1 = rawLimit > 0 || pl1Draft_ >= 0;
            const int maxPerfVal = maxPerfDraft_ >= 0 ? maxPerfDraft_ : b.maxPerfPct;

            const SliderRowSpec pl1Row{
                .id = "pl1",
                .title = "Sustained power limit",
                .subtitle = "Steady limit for " + profileDisplayName(tab) + (tab == b.profile ? " (active)" : "") +
                            "; default " + std::to_string(b.pl1Default) + " W",
                .range = {4.f, float(std::max(8, b.pl1Max)), 1.f, float(pl1Val)},
                .scaleUnit = " W",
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
            const float pl1H = measureSliderRow(pl1Row);
            const float clampH = 64.f;
            const float pstateH = b.pstateAvailable ? (64.f + measureSliderRow(maxPerfRow)) : 0.f;
            host_->card({x, y, w, tabH + pl1H + clampH + pstateH});

            drawProfileTabs(ui, x, y, w, tabH, tab, b.profile);
            drawDivider(ui, x, y + tabH - 1, w);
            y += tabH;

            drawSliderRow(ui, x, y, w, pl1Row);
            drawDivider(ui, x, y, w);
            drawSwitchRow(ui, "fan/clamp", "Tame burst power spikes (PL2)",
                          "Cap short turbo bursts near " + std::to_string(b.pl2Default) + " W",
                          "speed", b.clampBursts, x, y, w);

            if (b.pstateAvailable) {
                drawDivider(ui, x, y, w);
                const std::string turboSub = b.turboEnabled
                    ? ("Boosts clock speed up to " + formatGhz(turboGhz) + " under load")
                    : ("Boost off — capped at " + formatGhz(baseGhz) + " base clock");
                drawSwitchRow(ui, "fan/turbo", "Turbo boost", turboSub, "bolt", b.turboEnabled, x, y, w);
                drawDivider(ui, x, y, w);
                drawSliderRow(ui, x, y, w, maxPerfRow);
            }
            y += 16.f;
        }

        // ── Stay awake ──
        {
            host_->section("awake", "Stay awake", x, y, w);
            const TimerSlot stay = timerSlot(host_->timers(), "stayAwake");
            const PillSpec btn{.text = stay.active ? stay.badgeText : "Keep awake...", .icon = "schedule",
                               .variant = stay.active ? PillVariant::Tonal : PillVariant::Outlined,
                               .compact = true, .zoomHover = true, .enabled = stay.available};
            const float bw = pillWidth(ui, btn);
            host_->card({x, y, w, 64});
            const Box slot = listRow(ui, "awake/row", {x + 4, y + 4, w - 8, 56}, {
                .icon = "lightbulb",
                .text = "Stay awake",
                .supportingText = stay.active ? stay.note : "Keep screen on temporarily without changing idle settings",
                .trailingWidth = bw,
                .flags = kNoHover,
            });
            pillButton(ui, "timer/stayAwake", slot.x, slot.cy() - pillHeight(btn) / 2.f, btn);
            ui.tip("timer/stayAwake", stay.note);
            y += 64.f + 16.f;
        }

        // ── When idle ──
        {
            host_->section("idle", "When idle", x, y, w);
            const std::string warn = idleConflictWarning(idleDraft_);
            if (!warn.empty()) {
                const auto linesWarn = wrap(ui, warn, type::bodySmall, w - 58.f, 2);
                const float warnH = std::max(40.f, 18.f + 16.f * float(linesWarn.size()));
                rect(ui, {x, y, w, warnH}, radiusMd, fade(p.errorColor, 0.14f), 1, fade(p.errorColor, 0.35f));
                glyph(ui, "warning", x + 24, y + warnH / 2.f, 18, p.errorColor);
                lines(ui, linesWarn, x + 44, y + (warnH - 16.f * float(linesWarn.size())) / 2.f + 12.f, 16, type::bodySmall, p.errorColor);
                y += warnH + 12.f;
            }

            const auto fmtDur = [](float v) { return formatDuration(int(std::lround(v))); };
            const std::vector<SliderRowSpec> idleSliders = {
                {"dim", "Dim the screen after", "", {0.f, 300.f, 10.f, float(idleDraft_.dimTimeout)}, "", 60.f, fmtDur,
                 formatDuration(idleDraft_.dimTimeout), "Never", "5 min", "dimTimeout", "", true},
                {"dimBright", "Dimmed brightness", "", {1.f, 50.f, 1.f, float(idleDraft_.dimBrightness)}, "%", 10.f, nullptr,
                 std::to_string(idleDraft_.dimBrightness) + "%", "1%", "50%", "", "", idleDraft_.dimTimeout > 0},
                {"lock", "Lock after", "", {0.f, 1800.f, 30.f, float(idleDraft_.lockTimeout)}, "", 300.f, fmtDur,
                 formatDuration(idleDraft_.lockTimeout), "Never", "30 min", "lockTimeout", "", true},
                {"dpms", "Turn screens off after", "", {0.f, 1800.f, 30.f, float(idleDraft_.dpmsTimeout)}, "", 300.f, fmtDur,
                 formatDuration(idleDraft_.dpmsTimeout), "Never", "30 min", "dpmsTimeout", "", true},
                {"suspend", "Suspend after", "", {0.f, 3600.f, 60.f, float(idleDraft_.suspendTimeout)}, "", 600.f, fmtDur,
                 formatDuration(idleDraft_.suspendTimeout), "Never", "1 h", "suspendTimeout", "", true},
            };
            float cardH = 64.f;
            for (const auto &s : idleSliders) cardH += measureSliderRow(s);
            host_->card({x, y, w, cardH});
            for (const auto &s : idleSliders) {
                drawSliderRow(ui, x, y, w, s, &host_->timers());
                drawDivider(ui, x, y, w);
            }
            drawSwitchRow(ui, "power/transferHold", "Wait for downloads",
                          "Delay suspend while active file transfers are running",
                          "downloading", host_->transferHold(), x, y, w);
            y += 16.f;
        }

        // ── Keyboard backlight ──
        const auto &kbds = host_->kbdBacklights();
        if (!kbds.empty()) {
            host_->section("keyboard", "Keyboard backlight", x, y, w);
            const auto fmtDur = [](float v) { return formatDuration(int(std::lround(v))); };
            bool hasExternal = false;
            int extCount = 0, builtinCount = 0;
            for (const auto &dev : kbds) {
                if (dev.external) { hasExternal = true; ++extCount; }
                else ++builtinCount;
            }
            int extIdx = 0, builtinIdx = 0;
            std::vector<SliderRowSpec> rows;
            rows.reserve(kbds.size() + 1);
            for (const auto &dev : kbds) {
                auto it = kbdDraftPercents_.find(dev.id);
                const int pct = it != kbdDraftPercents_.end() ? it->second : dev.percent;
                std::string label = dev.label;
                if (dev.external && extCount > 1) label += " " + std::to_string(++extIdx);
                else if (!dev.external && builtinCount > 1) label += " " + std::to_string(++builtinIdx);
                rows.push_back({
                    .id = "kbdBright:" + dev.id,
                    .title = label,
                    .range = {0.f, 100.f, 5.f, float(pct)},
                    .scaleUnit = "%",
                    .scaleStep = 25.f,
                    .valueText = std::to_string(pct) + "%",
                    .minLabel = "0%",
                    .maxLabel = "100%",
                });
            }
            rows.push_back({
                .id = "kbdDim",
                .title = "Turn off after",
                .range = {0.f, 120.f, 5.f, float(idleDraft_.kbdDimTimeout)},
                .scaleStep = 30.f,
                .scaleText = fmtDur,
                .valueText = formatDuration(idleDraft_.kbdDimTimeout),
                .minLabel = "Never",
                .maxLabel = "2 min",
                .timerKey = "kbdDimTimeout",
            });
            float cardH = hasExternal ? 64.f : 0.f;
            for (const auto &r : rows) cardH += measureSliderRow(r);
            host_->card({x, y, w, cardH});
            for (size_t i = 0; i < rows.size(); ++i) {
                if (i > 0) drawDivider(ui, x, y, w);
                drawSliderRow(ui, x, y, w, rows[i], i + 1 == rows.size() ? &host_->timers() : nullptr);
            }
            if (hasExternal) {
                drawDivider(ui, x, y, w);
                drawSwitchRow(ui, "power/extKbdScreenOff", "Keep external keyboard lit",
                              "Stay lit until screen off (dims for fullscreen video)",
                              "keyboard", idleDraft_.extKbdScreenOff, x, y, w);
            }
            y += 16.f;
        }
    }

    bool handleEvent(const Event &e) override {
        if (!host_) return false;
        std::string tail;
        if (e.under("profile/", &tail)) {
            host_->setPowerProfile(tail);
            return true;
        }
        if (e.under("power/tab/", &tail)) {
            powerTab_ = tail;
            return true;
        }
        if (e.is("fan/pl1/reset")) {
            host_->setFanProfileLimit(effectiveTab(), 0.0);
            return true;
        }
        if (e.is("fan/clamp")) {
            host_->setFanClampBursts(!host_->batteryInfo().clampBursts);
            return true;
        }
        if (e.is("fan/turbo")) {
            host_->setFanTurbo(!host_->batteryInfo().turboEnabled);
            return true;
        }
        if (e.is("power/transferHold")) {
            host_->setTransferHold(!host_->transferHold());
            return true;
        }
        if (e.is("power/extKbdScreenOff")) {
            if (host_->isReadOnly()) {
                host_->notify(false, "Read-only mode: no system setting was changed.");
                return true;
            }
            idleDraft_.extKbdScreenOff = !idleDraft_.extKbdScreenOff;
            if (!host_->savePowerIdle(idleDraft_)) {
                idleDraft_ = host_->powerIdle();
                host_->notify(true, "Could not save power.conf");
            }
            return true;
        }
        if (e.under("timer/", &tail)) {
            host_->openTimerDialog(tail);
            return true;
        }
        if (e.under("power/slider/", &tail)) {
            if (const size_t tk = tail.find("/tick/"); tk != std::string::npos) {
                char *end = nullptr;
                const float val = std::strtof(tail.substr(tk + 6).c_str(), &end);
                if (end && *end == '\0') {
                    return handleSliderCommit(tail.substr(0, tk), val);
                }
            }
        }
        return false;
    }

    bool handleSliderDrag(const std::string &sliderId, float ratio) override {
        if (!host_) return false;
        const std::string k = stripPrefix(sliderId);
        if (k.empty()) return false;
        dragging_ = true;
        const float v = evalSliderRatio(rangeFor(k), ratio);
        updateDraft(k, v);
        return true;
    }

    bool handleSliderCommit(const std::string &sliderId, float valueOrRatio) override {
        if (!host_) return false;
        const bool isDirect = sliderId.rfind("power/slider/", 0) != 0;
        const std::string k = isDirect ? sliderId : stripPrefix(sliderId);
        if (k.empty()) return false;
        dragging_ = false;
        const float v = isDirect ? valueOrRatio : evalSliderRatio(rangeFor(k), valueOrRatio);
        updateDraft(k, v);
        if (host_->isReadOnly()) {
            pl1Draft_ = -1.0;
            maxPerfDraft_ = -1;
            idleDraft_ = host_->powerIdle();
            syncKbdDrafts(host_->kbdBacklights());
            host_->notify(false, "Read-only mode: no system setting was changed.");
            return true;
        }
        if (k == "pl1") {
            const double w = std::round(std::clamp(double(v), 4.0, double(std::max(8, host_->batteryInfo().pl1Max))));
            pl1Draft_ = -1.0;
            host_->setFanProfileLimit(effectiveTab(), w);
        } else if (k == "maxperf") {
            const int pct = std::clamp(int(std::lround(v)), 30, 100);
            maxPerfDraft_ = -1;
            host_->setFanMaxPerfPct(pct);
        } else if (const std::string devId = kbdIdFromSlider(k); !devId.empty()) {
            const int pct = std::clamp(int(std::lround(v)), 0, 100);
            kbdDraftPercents_[devId] = pct;
            if (!host_->setKbdBacklightPercent(pct, devId)) {
                host_->notify(true, "Could not run kbd-backlight");
            }
        } else {
            if (!host_->savePowerIdle(idleDraft_)) {
                idleDraft_ = host_->powerIdle();
                host_->notify(true, "Could not save power.conf");
            }
        }
        return true;
    }

private:
    static std::string stripPrefix(const std::string &id) {
        constexpr const char *kPrefix = "power/slider/";
        if (id.rfind(kPrefix, 0) != 0) return {};
        return id.substr(13);
    }

    std::string effectiveTab() const {
        if (powerTab_ == "power-saver" || powerTab_ == "balanced" || powerTab_ == "performance") return powerTab_;
        const auto &prof = host_->batteryInfo().profile;
        if (prof == "power-saver" || prof == "balanced" || prof == "performance") return prof;
        return "balanced";
    }

    double effectivePl1Limit(const std::string &profile) const {
        const auto &b = host_->batteryInfo();
        if (profile == "power-saver") return b.limitPowerSaver;
        if (profile == "performance") return b.limitPerformance;
        return b.limitBalanced;
    }

    SliderRange rangeFor(const std::string &k) const {
        const auto &b = host_->batteryInfo();
        if (k == "pl1") {
            const float cur = pl1Draft_ >= 0 ? float(pl1Draft_)
                                             : float(effectivePl1Limit(effectiveTab()) > 0
                                                         ? effectivePl1Limit(effectiveTab())
                                                         : b.pl1Default);
            return {4.f, float(std::max(8, b.pl1Max)), 1.f, cur};
        }
        if (k == "maxperf") {
            const float cur = maxPerfDraft_ >= 0 ? float(maxPerfDraft_) : float(b.maxPerfPct);
            return {30.f, 100.f, 5.f, cur};
        }
        if (k == "dim") return {0.f, 300.f, 10.f, float(idleDraft_.dimTimeout)};
        if (k == "dimBright") return {1.f, 50.f, 1.f, float(idleDraft_.dimBrightness)};
        if (k == "lock") return {0.f, 1800.f, 30.f, float(idleDraft_.lockTimeout)};
        if (k == "dpms") return {0.f, 1800.f, 30.f, float(idleDraft_.dpmsTimeout)};
        if (k == "suspend") return {0.f, 3600.f, 60.f, float(idleDraft_.suspendTimeout)};
        if (!kbdIdFromSlider(k).empty()) {
            const std::string devId = kbdIdFromSlider(k);
            auto it = kbdDraftPercents_.find(devId);
            return {0.f, 100.f, 5.f, float(it != kbdDraftPercents_.end() ? it->second : 0)};
        }
        if (k == "kbdDim") return {0.f, 120.f, 5.f, float(idleDraft_.kbdDimTimeout)};
        return {0.f, 100.f, 1.f, 0.f};
    }

    void updateDraft(const std::string &k, float value) {
        const int iv = int(std::lround(value));
        if (k == "pl1") pl1Draft_ = std::round(value);
        else if (k == "maxperf") maxPerfDraft_ = std::clamp(iv, 30, 100);
        else if (k == "dim") idleDraft_.dimTimeout = std::clamp(iv, 0, 300);
        else if (k == "dimBright") idleDraft_.dimBrightness = std::clamp(iv, 1, 50);
        else if (k == "lock") idleDraft_.lockTimeout = std::clamp(iv, 0, 1800);
        else if (k == "dpms") idleDraft_.dpmsTimeout = std::clamp(iv, 0, 1800);
        else if (k == "suspend") idleDraft_.suspendTimeout = std::clamp(iv, 0, 3600);
        else if (const std::string devId = kbdIdFromSlider(k); !devId.empty())
            kbdDraftPercents_[devId] = std::clamp(iv, 0, 100);
        else if (k == "kbdDim") idleDraft_.kbdDimTimeout = std::clamp(iv, 0, 120);
    }

    static std::string kbdIdFromSlider(const std::string &k) {
        constexpr const char *kPrefix = "kbdBright:";
        return k.rfind(kPrefix, 0) == 0 ? k.substr(10) : std::string{};
    }

    void syncKbdDrafts(const std::vector<stillwater::util::KbdBacklightDevice> &devs) {
        std::map<std::string, int> next;
        for (const auto &d : devs) next[d.id] = d.percent;
        kbdDraftPercents_ = std::move(next);
    }

    std::string powerTab_;
    double pl1Draft_ = -1.0;
    int maxPerfDraft_ = -1;
    PowerIdleConfig idleDraft_;
    std::map<std::string, int> kbdDraftPercents_;
    bool dragging_ = false;
};

float fitSegmentPadding(Ui &ui, const std::vector<Segment> &opts, float maxW) {
    for (float pad : {14.f, 10.f, 8.f, 6.f}) {
        if (segmentedWidth(ui, opts, pad) <= maxW) return pad;
    }
    return 6.f;
}

float evalSliderRatio(const SliderRange &r, float ratio) {
    float v = r.from + std::clamp(ratio, 0.f, 1.f) * (r.to - r.from);
    if (r.step > 0.f) v = r.from + std::round((v - r.from) / r.step) * r.step;
    return std::clamp(v, r.from, r.to);
}

} // namespace settings::plugins

STILLWATER_SETTINGS_PLUGIN(settings::plugins::PowerSettingsPlugin)
