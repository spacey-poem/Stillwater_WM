#include "plugin.hpp"
#include "command_link.hpp"
#include "fan_curve.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace settings::plugins {
using namespace stillwater::ui::kit;

namespace {

constexpr float kPad = 16.f;
const Font kValueFont{20, 600};

std::string clockOf(double unixSeconds) {
    if (unixSeconds <= 0) return "--:--";
    const time_t t = time_t(unixSeconds);
    tm lt{};
    localtime_r(&t, &lt);
    char b[8];
    std::strftime(b, sizeof b, "%H:%M", &lt);
    return b;
}

struct InfoRow {
    std::string icon, title, description;
    float trailingW = 0;
    bool warning = false;
    std::string cmd, cmdId;
};

float descWidth(float w, const InfoRow &r) {
    return std::max(120.f, w - 2 * kPad - 36.f - (r.trailingW > 0 ? r.trailingW + 12.f : 0.f));
}

float infoRowHeight(Ui &ui, float w, const InfoRow &r) {
    const size_t n = r.description.empty() ? 0 : wrap(ui, r.description, type::bodySmall, descWidth(w, r), 6).size();
    const float cmdH = r.cmd.empty() ? 0.f : 4.f + commandLinkHeight();
    return std::max(64.f, 14.f + 20.f + n * 17.f + cmdH + 14.f);
}

Box drawInfoRow(Ui &ui, float x, float y, float w, const InfoRow &r) {
    const auto &P = ui.pal();
    const float h = infoRowHeight(ui, w, r);
    glyph(ui, r.icon, x + kPad + 10.f, y + 24.f, 20, r.warning ? P.errorColor : P.primary);
    const float tx = x + kPad + 36.f, tw = descWidth(w, r);
    label(ui, r.title, {tx, y + 12.f, tw, 22.f}, type::titleSmall, P.colorOnSurface);
    float endY = y + 34.f;
    if (!r.description.empty()) {
        endY = lines(ui, wrap(ui, r.description, type::bodySmall, tw, 6), tx, y + 34.f + 12.f, 17.f, type::bodySmall, P.colorOnSurfaceVariant);
    }
    if (!r.cmd.empty()) {
        commandLink(ui, r.cmdId, tx - 4.f, endY + 4.f, tw, r.cmd);
    }
    return {x + w - kPad - r.trailingW, y, r.trailingW, h};
}

void divider(Ui &ui, float x, float y, float w) {
    fill(ui, {x + kPad, y, w - 2 * kPad, 1}, 0, fade(ui.pal().outlineVariant, 0.35f));
}

std::string modeText(const FanState &f) {
    if (f.mode == "custom") return "Your steps below are running.";
    if (f.mode == "learn") return "Learning the fan model until " + clockOf(f.learnUntil) + ". The fan changes speed every few minutes.";
    if (f.mode == "manual") return "Held at a fixed duty by another program.";
    if (f.lockedOut && f.savedMode == "custom") return "Too hot: stock control took over. Your steps come back under 70 °C.";
    return "Stock control: thermald and the embedded controller. Loud on this machine, the fan rarely slows down.";
}

int maxWattsOf(const FanState &f) {
    return f.pl1Default > 0 ? int(std::lround(f.pl1Default)) : 15;
}

bool stepper(Ui &ui, const std::string &id, float x, float y, float w, const std::string &textStr, bool canDec, bool canInc, bool active) {
    const auto &P = ui.pal();
    constexpr float h = 32.f, btnW = 28.f;
    rect(ui, {x, y, w, h}, 16.f, active ? P.secondaryContainer : P.surfaceContainerHighest);
    iconButton(ui, id + "/dec", x + 2.f, y + 2.f, {.icon = "remove", .size = btnW, .iconSize = 16.f, .enabled = canDec});
    iconButton(ui, id + "/inc", x + w - btnW - 2.f, y + 2.f, {.icon = "add", .size = btnW, .iconSize = 16.f, .enabled = canInc});
    label(ui, textStr, {x + btnW, y, w - 2 * btnW, h}, type::labelMedium,
          active ? P.colorOnSecondaryContainer : P.colorOnSurface, Align::Center);
    return true;
}

} // namespace

class CoolingSettingsPlugin : public SettingsPlugin {
public:
    std::string id() const override { return "cooling"; }
    std::string version() const override { return "1.0.0"; }
    uint32_t requiredCaps() const override { return CapReadFan | CapWriteFan; }

    PluginPageSpec pageSpec() const override {
        return {
            .groupId = "power",
            .position = 10, // Second in the Power section (after Power, before Battery)
            .pageId = "cooling",
            .title = "Cooling",
            .subtitle = "Fan speed and processor limits",
            .iconName = "mode_fan",
            .sections = {
                {"cooling", "Cooling", "fan cooling noise quiet silent fanless rpm speed temperature thermal heat hot throttle cpu limit power cap pl1 watts sustained boost turbo thermald learn model cooling"},
            },
        };
    }

    void onPageEnter() override {
        nextLiveMs_ = 0;
    }

    void onPageLeave() override {
        nextLiveMs_ = 0;
        savedJson_.clear();
        if (host_ && !host_->isReadOnly()) {
            host_->fanDo("live off", "Fan readings");
        }
    }

    uint64_t nextTickMs() const override { return nextLiveMs_; }

    void tick(uint64_t nowMs) override {
        if (!host_ || nowMs < nextLiveMs_) return;
        host_->fanDo("live on", "Fan readings");
        nextLiveMs_ = nowMs + 1500;
    }

    void render(Ui &ui, float x, float &y, float w) override {
        if (!host_) return;
        const auto &P = ui.pal();
        const auto &f = host_->fan();
        const bool ro = host_->isReadOnly();
        if (nextLiveMs_ == 0) nextLiveMs_ = 1; // Trigger initial live poll on next tick

        host_->section("cooling", "Cooling", x, y, w);

        if (!f.connected || !f.available) {
            const InfoRow r{.icon = "error",
                            .title = !f.connected ? "Settings service isn't running" : "Fan service isn't running",
                            .description = !f.connected ? "myshell-settingsd is not reachable; this page needs it."
                                                        : "Install it once with system/fan/install.sh (asks for your password), then reopen this page.",
                            .warning = true};
            const float h = infoRowHeight(ui, w, r);
            host_->card({x, y, w, h});
            drawInfoRow(ui, x, y, w, r);
            y += h + 16.f;
            return;
        }
        followSaved(f);

        {
            const std::string intro = "Fan speed and processor power by temperature. Above " + std::to_string(int(std::lround(f.temperatureLimit))) +
                                      " °C the stock fan control always takes over until the processor is back under 70 °C.";
            const auto ls = wrap(ui, intro, type::bodyMedium, w - 8.f, 4);
            lines(ui, ls, x + 4.f, y + 14.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant);
            y += ls.size() * 20.f + 12.f;
        }

        // ── Live readings ──
        {
            const bool custom = f.mode == "custom";
            char v[4][48], n[4][64];
            std::snprintf(v[0], sizeof v[0], f.temperature >= 0 ? "%.0f °C" : "—", f.temperature);
            std::snprintf(n[0], sizeof n[0], "%s", !f.turboEnabled ? "turbo off · max 1.7 GHz" : ("limit " + std::to_string(int(std::lround(f.temperatureLimit))) + " °C").c_str());
            if (!f.tachOk) std::snprintf(v[1], sizeof v[1], "No reading");
            else if (f.rpm > 0) std::snprintf(v[1], sizeof v[1], "%.0f rpm", f.rpm);
            else std::snprintf(v[1], sizeof v[1], "Off");
            if (custom) std::snprintf(n[1], sizeof n[1], "aiming %.0f rpm · %.0f%%", f.targetRpm, f.duty);
            else if (f.mode == "auto") std::snprintf(n[1], sizeof n[1], "automatic");
            else std::snprintf(n[1], sizeof n[1], "%.0f%% duty", f.duty);
            std::snprintf(v[2], sizeof v[2], f.power >= 0 ? "%.1f W" : "—", f.power);
            std::snprintf(n[2], sizeof n[2], "%s", f.onAc ? "on charger" : "on battery");
            std::snprintf(v[3], sizeof v[3], f.pl1 > 0 ? "%.0f W" : "—", f.pl1);
            std::snprintf(n[3], sizeof n[3], "%s", f.cpuReleased ? "lifted: system busy"
                                                   : f.clampBursts ? "bursts clamped"
                                                   : f.pl1 >= f.pl1Default - 0.5 ? "no limit" : "short bursts still boost");
            static const char *icons[4] = {"thermometer", "mode_fan", "bolt", "speed"};
            static const char *titles[4] = {"Processor", "Fan", "Power", "Sustained limit"};
            const int cols = w > 560 ? 4 : 2, rows = 4 / cols;
            const float gap = 8.f, tileH = 76.f, tileW = (w - 24.f - gap * (cols - 1)) / cols;
            const float cardH = 24.f + rows * tileH + (rows - 1) * gap;
            host_->card({x, y, w, cardH});
            for (int i = 0; i < 4; ++i) {
                const float tx = x + 12.f + (i % cols) * (tileW + gap), ty = y + 12.f + (i / cols) * (tileH + gap);
                fill(ui, {tx, ty, tileW, tileH}, radiusSm, P.surfaceContainerHigh);
                glyph(ui, icons[i], tx + 12.f + 8.f, ty + 18.f, 16, P.colorOnSurfaceVariant);
                label(ui, titles[i], {tx + 34.f, ty + 10.f, tileW - 46.f, 16.f}, type::labelSmall, P.colorOnSurfaceVariant);
                label(ui, v[i], {tx + 12.f, ty + 28.f, tileW - 24.f, 26.f}, kValueFont, P.colorOnSurface);
                label(ui, n[i], {tx + 12.f, ty + 54.f, tileW - 24.f, 14.f}, type::labelSmall, P.colorOnSurfaceVariant);
            }
            y += cardH + 16.f;
        }

        // ── Control ──
        {
            const std::vector<Segment> opts = {{"auto", "Automatic", "", ""}, {"custom", "My steps", "", ""}};
            const float segW = segmentedWidth(ui, opts, 12.f);
            const InfoRow ctl{"tune", "Control", modeText(f), segW};
            std::vector<InfoRow> warns;
            if (!f.lastError.empty() || !f.cpuLimitError.empty()) {
                std::string d = f.lastError;
                if (!f.cpuLimitError.empty()) d += (d.empty() ? "" : " ") + std::string("Power limit: ") + f.cpuLimitError;
                warns.push_back({"warning", "Couldn't apply", d, 0, true});
            }
            if (!f.tachOk)
                warns.push_back({"warning", "Fan speed sensor isn't reporting",
                                 "The fan's tachometer reads 0 while the fan is driven. Your steps run on estimated duty instead of holding "
                                 "speeds. Automatic control suffers too: the controller chases a speed it can't see, so the fan surges. "
                                 "A full shut down (not restart) resets the embedded controller.", 0, true});
            if (f.mode == "custom" && f.thermald == "error")
                warns.push_back({"warning", "thermald is still running",
                                 "It overrides the fan every few seconds.", 0, true,
                                 "sudo systemctl stop thermald", "cooling/cmd/thermald"});
            float cardH = infoRowHeight(ui, w, ctl);
            for (const auto &r : warns) cardH += 1.f + infoRowHeight(ui, w, r);
            host_->card({x, y, w, cardH});
            const Box slot = drawInfoRow(ui, x, y, w, ctl);
            const std::string val = (f.mode == "custom" || (f.lockedOut && f.savedMode == "custom")) ? "custom" : "auto";
            segmented(ui, "cooling/mode", slot.x, slot.cy() - 18.f, opts, val, true, 12.f);
            y += slot.h;
            for (const auto &r : warns) {
                divider(ui, x, y, w);
                y += 1.f;
                drawInfoRow(ui, x, y, w, r);
                y += infoRowHeight(ui, w, r);
            }
            y += 16.f;
        }

        if (draft_.fan.empty() || draft_.cpu.empty()) {
            label(ui, "Waiting for the saved steps…", {x + 4, y, w - 8, 24}, type::bodySmall, P.colorOnSurfaceVariant);
            y += 40.f;
        } else {
            host_->section("cooling/fan", "Fan steps", x, y, w);
            drawSteps(ui, false, x, y, w);
            host_->section("cooling/cpu", "Processor limit steps", x, y, w);
            drawSteps(ui, true, x, y, w);

            const bool dirtyDraft = draft_ != base_;
            const InfoRow margin{"swap_vert", "Margin before stepping down",
                                 "How far under a step the processor must cool before the step is left. Larger is steadier.", 64.f};
            const InfoRow lift{"rocket_launch", "Lift the limit for heavy work",
                               "When programs keep waiting for the processor or memory under the limit for a minute (a long build), "
                               "drop the limit and let the fan steps handle the heat.", kSwitchW};
            const float marginH = infoRowHeight(ui, w, margin) + 40.f, liftH = infoRowHeight(ui, w, lift);
            const float applyH = ui.ease("cooling/applyBar", dirtyDraft ? 56.f : 0.f, "emphasized");
            host_->card({x, y, w, marginH + 1.f + liftH + applyH});
            const Box ms = drawInfoRow(ui, x, y, w, margin);
            {
                const std::string vt = std::to_string(draft_.hysteresis) + " °C";
                rect(ui, {ms.x, y + 12.f, ms.w, 24.f}, 12.f, P.secondaryContainer);
                label(ui, vt, {ms.x, y + 12.f, ms.w, 24.f}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);
                seekBar(ui, "cooling/slider/hysteresis", {x + kPad, y + ms.h - 4.f, w - 2 * kPad, 26.f}, {
                    .range = {1.f, 10.f, 1.f, float(draft_.hysteresis)},
                    .scaleUnit = " °C",
                    .scaleAlways = true,
                    .scaleMarks = {1.f, 2.f, 4.f, 6.f, 8.f, 10.f},
                    .enabled = !ro,
                });
            }
            y += marginH;
            divider(ui, x, y, w);
            y += 1.f;
            const Box ls = drawInfoRow(ui, x, y, w, lift);
            ui.hit("cooling/release", {x + 4.f, y + 4.f, w - 8.f, liftH - 8.f}, radiusSm, ro ? 0u : kClick);
            toggleSwitch(ui, "cooling/release/sw", ls.x, ls.cy() - kSwitchH / 2.f, draft_.release, !ro, false);
            y += liftH;
            if (applyH > 1.f) {
                Ui::Scope clip(ui, {x, y, w, applyH}, 0, 0);
                const float by = y + 12.f;
                const PillSpec apply{.text = "Apply", .variant = PillVariant::Filled, .zoomHover = true, .enabled = !ro};
                const PillSpec revert{.text = "Revert", .variant = PillVariant::Text, .zoomHover = true};
                const float aw = pillWidth(ui, apply), rw = pillWidth(ui, revert);
                const float ax = x + w - kPad - aw, rx = ax - 8.f - rw;
                label(ui, f.mode == "custom" ? "Unsaved changes. Apply to use them now." : "Unsaved changes. They run when you pick My steps.",
                      {x + kPad, by, rx - x - kPad - 8.f, 32.f}, type::bodySmall, P.colorOnSurfaceVariant);
                pillButton(ui, "cooling/revert", rx, by, revert);
                pillButton(ui, "cooling/apply", ax, by, apply);
            }
            y += applyH + 16.f;
        }

        // ── Learning ──
        host_->section("cooling/learn", "Learning", x, y, w);
        {
            const bool learning = f.mode == "learn";
            const std::vector<Segment> hours = {{"2", "2 h", "", ""}, {"4", "4 h", "", ""}, {"8", "8 h", "", ""}};
            const PillSpec btnSpec{.text = learning ? "Stop" : "Start", .variant = learning ? PillVariant::Tonal : PillVariant::Filled,
                                   .zoomHover = true, .enabled = !ro};
            const float segW = learning ? 0.f : segmentedWidth(ui, hours, 10.f);
            const float bw = pillWidth(ui, btnSpec);
            const InfoRow r{"model_training", learning ? "Learning" : "Teach the fan model",
                            learning ? "Until " + clockOf(f.learnUntil) + ". Steps the fan through fixed speeds, mostly slow ones, so the "
                                       "model can tell what each speed cools. Fine to keep working."
                                     : "Every mode logs temperatures. Learning also holds fixed fan speeds, which the model needs to judge "
                                       "slow and silent steps. Takes over from your steps while it runs.",
                            segW + (segW > 0 ? 8.f : 0.f) + bw};
            const float h = infoRowHeight(ui, w, r);
            host_->card({x, y, w, h});
            const Box slot = drawInfoRow(ui, x, y, w, r);
            if (!learning) segmented(ui, "cooling/learn/h", slot.x, slot.cy() - 18.f, hours, std::to_string(learnHours_), true, 10.f);
            pillButton(ui, learning ? "cooling/learn/stop" : "cooling/learn/start", slot.right() - bw, slot.cy() - 16.f, btnSpec);
            y += h + 16.f;
        }
    }

    bool handleEvent(const Event &e) override {
        if (!host_) return false;
        std::string tail;
        if (!e.under("cooling/", &tail)) return false;
        if (tail == "cmd/thermald") { host_->openTerminal("sudo systemctl stop thermald"); return true; }
        if (host_->isReadOnly()) return true;
        if (tail == "mode/auto") host_->fanDo("auto", "Fan");
        else if (tail == "mode/custom") {
            if (draft_ != base_ && !draft_.fan.empty()) host_->fanDo("curve " + fanCurveJson(draft_), "Fan steps");
            host_->fanDo("use-curve", "Fan");
        } else if (tail.rfind("learn/h/", 0) == 0) learnHours_ = std::clamp(std::atoi(tail.c_str() + 8), 1, 24);
        else if (tail == "learn/start") host_->fanDo("learn " + std::to_string(learnHours_), "Fan learning");
        else if (tail == "learn/stop") host_->fanDo("stop-learning", "Fan");
        else if (tail == "apply") host_->fanDo("curve " + fanCurveJson(draft_), "Fan steps");
        else if (tail == "revert") draft_ = base_;
        else if (tail == "release" || tail == "release/sw") draft_.release = !draft_.release;
        else if (tail.rfind("slider/hysteresis/tick/", 0) == 0)
            draft_.hysteresis = std::clamp(int(std::lround(std::atof(tail.c_str() + 23))), 1, 10);
        else if (tail.rfind("fan/", 0) == 0 || tail.rfind("cpu/", 0) == 0) {
            const bool cpu = tail[0] == 'c';
            const std::string rest = tail.substr(4);
            const int maxW = maxWattsOf(host_->fan());
            if (rest == "add") fanAddStep(draft_, cpu, maxW);
            else {
                const int i = std::atoi(rest.c_str());
                const std::string op = rest.substr(rest.find('/') + 1);
                if (op == "del") fanRemoveStep(draft_, cpu, i);
                else if (op == "temp/dec") fanStepTemp(draft_, cpu, i, -1);
                else if (op == "temp/inc") fanStepTemp(draft_, cpu, i, +1);
                else if (op == "val/dec") fanStepValue(draft_, cpu, i, -1, maxW);
                else if (op == "val/inc") fanStepValue(draft_, cpu, i, +1, maxW);
            }
        } else return false;
        host_->wake();
        return true;
    }

    bool handleSliderDrag(const std::string &sliderId, float ratio) override {
        if (sliderId != "cooling/slider/hysteresis") return false;
        draft_.hysteresis = std::clamp(int(std::lround(1.f + ratio * 9.f)), 1, 10);
        return true;
    }

    bool handleSliderCommit(const std::string &sliderId, float ratio) override {
        return handleSliderDrag(sliderId, ratio);
    }

private:
    void followSaved(const FanState &f) {
        if (f.curveJson == savedJson_) return;
        FanCurve saved;
        if (!parseFanCurve(f.curveJson, saved)) return;
        const bool fresh = savedJson_.empty();
        if (fresh || draft_ == base_ || draft_ == saved) draft_ = saved;
        base_ = saved;
        savedJson_ = f.curveJson;
    }

    void drawSteps(Ui &ui, bool cpu, float x, float &y, float w) {
        const auto &P = ui.pal();
        const auto &f = host_->fan();
        const bool ro = host_->isReadOnly();
        const int maxW = maxWattsOf(f);
        const auto &steps = cpu ? draft_.cpu : draft_.fan;
        const std::string base = cpu ? "cooling/cpu/" : "cooling/fan/";
        const int active = f.mode == "custom" ? (cpu ? f.cpuStep : f.fanStep) : -1;
        const float rowH = 52.f, addH = 52.f;
        const float cardH = float(steps.size()) * rowH + addH;
        host_->card({x, y, w, cardH});
        for (size_t i = 0; i < steps.size(); ++i) {
            const float ry = y + float(i) * rowH;
            if (i > 0) divider(ui, x, ry, w);
            const bool on = int(i) == active;
            const float hl = ui.ease(base + std::to_string(i) + "#active", on ? 1.f : 0.f, "standard");
            if (hl > 0.01f) fill(ui, {x + 2.f, ry + 2.f, w - 4.f, rowH - 4.f}, radiusSm, fade(P.primary, 0.08f * hl));
            const float by = ry + 10.f, tempW = 104.f, valW = 112.f, delW = 32.f, gap = 6.f;
            const float delX = x + w - kPad - delW, valX = delX - gap - valW, tempX = valX - gap - tempW;
            const std::string id = base + std::to_string(i);
            const bool dec = i == 0 || steps[i].temp - 1 > steps[i - 1].temp;
            const bool inc = i + 1 == steps.size() ? steps[i].temp < 100 : steps[i].temp + 1 < steps[i + 1].temp;
            if (i == 0 && !cpu) {
                rect(ui, {tempX, by, tempW, 32.f}, 16.f, P.surfaceContainerHigh);
                label(ui, "Always", {tempX, by, tempW, 32.f}, type::labelMedium, P.colorOnSurfaceVariant, Align::Center);
            } else {
                stepper(ui, id + "/temp", tempX, by, tempW, std::to_string(steps[i].temp) + " °C", dec && !ro, inc && !ro, on);
            }
            const bool vdec = cpu ? steps[i].value > 5 : steps[i].value > 0;
            const bool vinc = cpu ? steps[i].value < maxW : steps[i].value < 100;
            stepper(ui, id + "/val", valX, by, valW, fanValueText(cpu, steps[i].value), vdec && !ro, vinc && !ro, on);
            iconButton(ui, id + "/del", delX, by, {.icon = "close", .size = 32.f, .iconSize = 18.f,
                                                   .enabled = steps.size() > 1 && !ro, .tip = "Remove step"});
            label(ui, fanRangeText(steps, int(i)), {x + kPad, ry, tempX - x - kPad - 8.f, rowH}, type::bodyMedium,
                  on ? P.primary : P.colorOnSurface);
        }
        const float ay = y + float(steps.size()) * rowH;
        divider(ui, x, ay, w);
        pillButton(ui, base + "add", x + kPad, ay + 10.f,
                   {.text = "Add step", .icon = "add", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = !ro});
        y += cardH + 16.f;
    }

    FanCurve draft_, base_;
    std::string savedJson_;
    int learnHours_ = 4;
    uint64_t nextLiveMs_ = 0;
};

} // namespace settings::plugins

STILLWATER_SETTINGS_PLUGIN(settings::plugins::CoolingSettingsPlugin)
