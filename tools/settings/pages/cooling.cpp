// Settings > Cooling: myshell-fand through myshell-settingsd (DO fan ...).
// The port of the shell's UI/settings/CoolingPage.qml: live readings, the
// control mode, the fan and processor-limit steps (edited as a draft, then
// applied), the margin and lift options, and fan-model learning.
#include "app.hpp"
#include "command_link.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>

namespace settings {
using namespace kit;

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

// A SettingRow: icon, title and a wrapped description, room at the right for controls.
struct InfoRow {
    std::string icon, title, description;
    float trailingW = 0;
    bool warning = false;
    std::string cmd, cmdId;
};
float descWidth(float w, const InfoRow &r) { return std::max(120.f, w - 2 * kPad - 36.f - (r.trailingW > 0 ? r.trailingW + 12.f : 0.f)); }
float infoRowHeight(Ui &ui, float w, const InfoRow &r) {
    const size_t n = r.description.empty() ? 0 : wrap(ui, r.description, type::bodySmall, descWidth(w, r), 6).size();
    const float cmdH = r.cmd.empty() ? 0.f : 4.f + commandLinkHeight();
    return std::max(64.f, 14.f + 20.f + n * 17.f + cmdH + 14.f);
}
// Returns the trailing slot's box (vertically centred on the row).
Box drawInfoRow(Ui &ui, float x, float y, float w, const InfoRow &r) {
    const auto &P = ui.pal();
    const float h = infoRowHeight(ui, w, r);
    glyph(ui, r.icon, x + kPad + 10.f, y + 24.f, 20, r.warning ? P.errorColor : P.primary);
    const float tx = x + kPad + 36.f, tw = descWidth(w, r);
    label(ui, r.title, {tx, y + 12.f, tw, 22.f}, type::titleSmall, P.colorOnSurface);
    float endY = y + 34.f;
    if (!r.description.empty())
        endY = lines(ui, wrap(ui, r.description, type::bodySmall, tw, 6), tx, y + 34.f + 12.f, 17.f, type::bodySmall, P.colorOnSurfaceVariant);
    if (!r.cmd.empty())
        commandLink(ui, r.cmdId, tx - 4.f, endY + 4.f, tw, r.cmd);
    return {x + w - kPad - r.trailingW, y, r.trailingW, h};
}

void divider(Ui &ui, float x, float y, float w) { fill(ui, {x + kPad, y, w - 2 * kPad, 1}, 0, fade(ui.pal().outlineVariant, 0.35f)); }

std::string modeText(const FanState &f) {
    if (f.mode == "custom") return "Your steps below are running.";
    if (f.mode == "learn") return "Learning the fan model until " + clockOf(f.learnUntil) + ". The fan changes speed every few minutes.";
    if (f.mode == "manual") return "Held at a fixed duty by another program.";
    if (f.lockedOut && f.savedMode == "custom") return "Too hot: stock control took over. Your steps come back under 70 °C.";
    return "Stock control: thermald and the embedded controller. Loud on this machine, the fan rarely slows down.";
}

int maxWattsOf(const FanState &f) { return f.pl1Default > 0 ? int(std::lround(f.pl1Default)) : 15; }

}  // namespace

void App::coolingFollowSaved() {
    const auto &f = settingsd_.fan();
    if (f.curveJson == coolingSavedJson_) return;
    FanCurve saved;
    if (!parseFanCurve(f.curveJson, saved)) return;
    // Follow saves from elsewhere, unless there are edits (or the edits are what got saved).
    const bool fresh = coolingSavedJson_.empty();
    if (fresh || coolingDraft_ == coolingBase_ || coolingDraft_ == saved) coolingDraft_ = saved;
    coolingBase_ = saved;
    coolingSavedJson_ = f.curveJson;
}

bool App::coolingEvent(const Event &e) {
    std::string tail;
    if (!e.under("cooling/", &tail)) return false;
    if (tail == "cmd/thermald") { openTerminal("sudo systemctl stop thermald"); return true; }
    if (readOnly_) return true;
    const auto &f = settingsd_.fan();
    const int maxW = maxWattsOf(f);
    bool edited = false;
    if (tail == "mode/auto") settingsd_.fanDo("auto", "Fan");
    else if (tail == "mode/custom") {
        if (coolingDraft_ != coolingBase_ && !coolingDraft_.fan.empty()) settingsd_.fanDo("curve " + fanCurveJson(coolingDraft_), "Fan steps");
        settingsd_.fanDo("use-curve", "Fan");
    } else if (tail.rfind("learn/h/", 0) == 0) coolingLearnHours_ = std::clamp(std::atoi(tail.c_str() + 8), 1, 24);
    else if (tail == "learn/start") settingsd_.fanDo("learn " + std::to_string(coolingLearnHours_), "Fan learning");
    else if (tail == "learn/stop") settingsd_.fanDo("stop-learning", "Fan");
    else if (tail == "apply") settingsd_.fanDo("curve " + fanCurveJson(coolingDraft_), "Fan steps");
    else if (tail == "revert") coolingDraft_ = coolingBase_;
    else if (tail == "release" || tail == "release/sw") coolingDraft_.release = !coolingDraft_.release;
    else if (tail.rfind("slider/hysteresis/tick/", 0) == 0)
        coolingDraft_.hysteresis = std::clamp(int(std::lround(std::atof(tail.c_str() + 23))), 1, 10);
    else if (tail.rfind("fan/", 0) == 0 || tail.rfind("cpu/", 0) == 0) {
        // fan|cpu / add, or fan|cpu / <i> / temp|val / dec|inc, or fan|cpu / <i> / del
        const bool cpu = tail[0] == 'c';
        const std::string rest = tail.substr(4);
        if (rest == "add") edited = fanAddStep(coolingDraft_, cpu, maxW);
        else {
            const int i = std::atoi(rest.c_str());
            const std::string op = rest.substr(rest.find('/') + 1);
            if (op == "del") edited = fanRemoveStep(coolingDraft_, cpu, i);
            else if (op == "temp/dec") edited = fanStepTemp(coolingDraft_, cpu, i, -1);
            else if (op == "temp/inc") edited = fanStepTemp(coolingDraft_, cpu, i, +1);
            else if (op == "val/dec") edited = fanStepValue(coolingDraft_, cpu, i, -1, maxW);
            else if (op == "val/inc") edited = fanStepValue(coolingDraft_, cpu, i, +1, maxW);
        }
    } else return false;
    (void)edited;
    dirty_ = true;
    return true;
}

void App::drawCoolingSteps(bool cpu, float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &f = settingsd_.fan();
    const auto &steps = coolingDraft_.list(cpu);
    const std::string base = cpu ? "cooling/cpu/" : "cooling/fan/";
    const int active = f.mode == "custom" ? (cpu ? f.cpuStep : f.fanStep) : -1;
    const int maxW = maxWattsOf(f);
    const InfoRow head = cpu
        ? InfoRow{"speed", "Sustained power by temperature",
                  "Caps long-running work (PL1, averaged over ~28 s) as the processor warms. Short bursts still boost. "
                  "Steps only go below the power mode's own limit (Settings › Power)."}
        : InfoRow{"mode_fan", "Fan speed by temperature",
                  "The fan holds each speed on its own tachometer. It speeds up as soon as a step is reached and slows "
                  "down after 20 s below it, minus the margin."};
    const float headH = infoRowHeight(ui_, w, head);
    const float rowH = 48.f;
    const bool canAdd = int(steps.size()) < kFanMaxSteps;
    const float cardH = headH + 1.f + steps.size() * rowH + (canAdd ? 48.f : 8.f);
    card({x, y, w, cardH});
    drawInfoRow(ui_, x, y, w, head);
    y += headH;
    divider(ui_, x, y, w);
    y += 1.f;

    // Each step: its range, the temperature it starts at, its speed or limit, remove.
    const float delX = x + w - kPad - 36.f;
    const float valW = 84.f, tempW = 64.f, btn = 32.f;
    const float valX = delX - 12.f - (btn + valW + btn);
    const float tempX = valX - 16.f - (btn + tempW + btn);
    auto stepper = [&](const std::string &id, float sx, float sy, float midW, const std::string &txt, bool canDec, bool canInc, bool strong) {
        iconButton(ui_, id + "/dec", sx, sy, {.icon = "remove", .size = btn, .zoomHover = true, .enabled = canDec});
        label(ui_, txt, {sx + btn, sy, midW, btn}, strong ? type::labelLarge : type::bodyMedium,
              strong ? P.colorOnSecondaryContainer : P.colorOnSurface, Align::Center);
        iconButton(ui_, id + "/inc", sx + btn + midW, sy, {.icon = "add", .size = btn, .zoomHover = true, .enabled = canInc});
    };
    for (int i = 0; i < int(steps.size()); ++i) {
        const bool on = i == active;
        const float ry = y + i * rowH;
        const float hl = ui_.ease(base + std::to_string(i) + "#active", on ? 1.f : 0.f, "standard");
        if (hl > 0.01f) fill(ui_, {x + 8.f, ry + 4.f, w - 16.f, rowH - 8.f}, radiusSm, fade(P.secondaryContainer, hl));
        const std::string id = base + std::to_string(i);
        const float by = ry + (rowH - btn) / 2;
        label(ui_, fanRangeText(steps, i), {x + kPad + 4.f, ry, std::max(60.f, tempX - x - kPad - 12.f), rowH},
              on ? type::labelLarge : type::bodyMedium, on ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant);
        FanCurve probe = coolingDraft_;
        if (i > 0) {
            const bool dec = fanStepTemp(probe = coolingDraft_, cpu, i, -1), inc = fanStepTemp(probe = coolingDraft_, cpu, i, +1);
            stepper(id + "/temp", tempX, by, tempW, std::to_string(steps[i].temp) + " °C", dec && !readOnly_, inc && !readOnly_, on);
        } else {
            label(ui_, "from 0 °C", {tempX + btn, by, tempW, btn}, type::bodySmall, P.colorOnSurfaceVariant, Align::Center);
        }
        const bool vdec = fanStepValue(probe = coolingDraft_, cpu, i, -1, maxW), vinc = fanStepValue(probe = coolingDraft_, cpu, i, +1, maxW);
        stepper(id + "/val", valX, by, valW, fanValueText(cpu, steps[i].value), vdec && !readOnly_, vinc && !readOnly_, on);
        iconButton(ui_, id + "/del", delX, ry + (rowH - 36.f) / 2, {.icon = "delete", .size = 36, .zoomHover = true,
                   .enabled = steps.size() > 1 && !readOnly_, .tip = "Remove step"});
    }
    y += steps.size() * rowH;
    if (canAdd) {
        pillButton(ui_, base + "add", x + kPad, y + 6.f,
                   {.text = "Add step", .icon = "add", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = !readOnly_});
        y += 48.f;
    } else {
        y += 8.f;
    }
    y += 16.f;
}

void App::cooling(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &f = settingsd_.fan();
    section("cooling", "Cooling", x, y, w);

    if (!f.connected || !f.available) {
        const InfoRow r{.icon = "error",
                        .title = !f.connected ? "Settings service isn't running" : "Fan service isn't running",
                        .description = !f.connected ? "myshell-settingsd is not reachable; this page needs it."
                                                    : "Install it once with system/fan/install.sh (asks for your password), then reopen this page.",
                        .warning = true};
        const float h = infoRowHeight(ui_, w, r);
        card({x, y, w, h});
        drawInfoRow(ui_, x, y, w, r);
        y += h + 16.f;
        return;
    }
    coolingFollowSaved();

    {
        const std::string intro = "Fan speed and processor power by temperature. Above " + std::to_string(int(std::lround(f.temperatureLimit))) +
                                  " °C the stock fan control always takes over until the processor is back under 70 °C.";
        const auto ls = wrap(ui_, intro, type::bodyMedium, w - 8.f, 4);
        lines(ui_, ls, x + 4.f, y + 14.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant);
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
        card({x, y, w, cardH});
        for (int i = 0; i < 4; ++i) {
            const float tx = x + 12.f + (i % cols) * (tileW + gap), ty = y + 12.f + (i / cols) * (tileH + gap);
            fill(ui_, {tx, ty, tileW, tileH}, radiusSm, P.surfaceContainerHigh);
            glyph(ui_, icons[i], tx + 12.f + 8.f, ty + 18.f, 16, P.colorOnSurfaceVariant);
            label(ui_, titles[i], {tx + 34.f, ty + 10.f, tileW - 46.f, 16.f}, type::labelSmall, P.colorOnSurfaceVariant);
            label(ui_, v[i], {tx + 12.f, ty + 28.f, tileW - 24.f, 26.f}, kValueFont, P.colorOnSurface);
            label(ui_, n[i], {tx + 12.f, ty + 54.f, tileW - 24.f, 14.f}, type::labelSmall, P.colorOnSurfaceVariant);
        }
        y += cardH + 16.f;
    }

    // ── Control ──
    {
        const std::vector<Segment> opts = {{"auto", "Automatic", "", ""}, {"custom", "My steps", "", ""}};
        const float segW = segmentedWidth(ui_, opts, 12.f);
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
        float cardH = infoRowHeight(ui_, w, ctl);
        for (const auto &r : warns) cardH += 1.f + infoRowHeight(ui_, w, r);
        card({x, y, w, cardH});
        const Box slot = drawInfoRow(ui_, x, y, w, ctl);
        const std::string val = (f.mode == "custom" || (f.lockedOut && f.savedMode == "custom")) ? "custom" : "auto";
        segmented(ui_, "cooling/mode", slot.x, slot.cy() - 18.f, opts, val, true, 12.f);
        y += slot.h;
        for (const auto &r : warns) {
            divider(ui_, x, y, w);
            y += 1.f;
            drawInfoRow(ui_, x, y, w, r);
            y += infoRowHeight(ui_, w, r);
        }
        y += 16.f;
    }

    if (coolingDraft_.fan.empty() || coolingDraft_.cpu.empty()) {
        label(ui_, "Waiting for the saved steps…", {x + 4, y, w - 8, 24}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 40.f;
    } else {
        section("cooling/fan", "Fan steps", x, y, w);
        drawCoolingSteps(false, x, y, w);
        section("cooling/cpu", "Processor limit steps", x, y, w);
        drawCoolingSteps(true, x, y, w);

        // ── Margin, lift, apply ──
        const bool dirtyDraft = coolingDraft_ != coolingBase_;
        const InfoRow margin{"swap_vert", "Margin before stepping down",
                             "How far under a step the processor must cool before the step is left. Larger is steadier.", 64.f};
        const InfoRow lift{"rocket_launch", "Lift the limit for heavy work",
                           "When programs keep waiting for the processor or memory under the limit for a minute (a long build), "
                           "drop the limit and let the fan steps handle the heat.", kSwitchW};
        const float marginH = infoRowHeight(ui_, w, margin) + 40.f, liftH = infoRowHeight(ui_, w, lift);
        const float applyH = ui_.ease("cooling/applyBar", dirtyDraft ? 56.f : 0.f, "emphasized");
        card({x, y, w, marginH + 1.f + liftH + applyH});
        const Box ms = drawInfoRow(ui_, x, y, w, margin);
        {
            const std::string vt = std::to_string(coolingDraft_.hysteresis) + " °C";
            rect(ui_, {ms.x, y + 12.f, ms.w, 24.f}, 12.f, P.secondaryContainer);
            label(ui_, vt, {ms.x, y + 12.f, ms.w, 24.f}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);
            seekBar(ui_, "cooling/slider/hysteresis", {x + kPad, y + ms.h - 4.f, w - 2 * kPad, 26.f}, {
                .range = {1.f, 10.f, 1.f, float(coolingDraft_.hysteresis)},
                .scaleUnit = " °C",
                .scaleAlways = true,
                .scaleMarks = {1.f, 2.f, 4.f, 6.f, 8.f, 10.f},
                .enabled = !readOnly_,
            });
        }
        y += marginH;
        divider(ui_, x, y, w);
        y += 1.f;
        const Box ls = drawInfoRow(ui_, x, y, w, lift);
        ui_.hit("cooling/release", {x + 4.f, y + 4.f, w - 8.f, liftH - 8.f}, radiusSm, readOnly_ ? 0u : kClick);
        toggleSwitch(ui_, "cooling/release/sw", ls.x, ls.cy() - kSwitchH / 2.f, coolingDraft_.release, !readOnly_, false);
        y += liftH;
        if (applyH > 1.f) {
            Ui::Scope clip(ui_, {x, y, w, applyH}, 0, 0);
            const float by = y + 12.f;
            const PillSpec apply{.text = "Apply", .variant = PillVariant::Filled, .zoomHover = true, .enabled = !readOnly_};
            const PillSpec revert{.text = "Revert", .variant = PillVariant::Text, .zoomHover = true};
            const float aw = pillWidth(ui_, apply), rw = pillWidth(ui_, revert);
            const float ax = x + w - kPad - aw, rx = ax - 8.f - rw;
            label(ui_, f.mode == "custom" ? "Unsaved changes. Apply to use them now." : "Unsaved changes. They run when you pick My steps.",
                  {x + kPad, by, rx - x - kPad - 8.f, 32.f}, type::bodySmall, P.colorOnSurfaceVariant);
            pillButton(ui_, "cooling/revert", rx, by, revert);
            pillButton(ui_, "cooling/apply", ax, by, apply);
        }
        y += applyH + 16.f;
    }

    // ── Learning ──
    section("cooling/learn", "Learning", x, y, w);
    {
        const bool learning = f.mode == "learn";
        const std::vector<Segment> hours = {{"2", "2 h", "", ""}, {"4", "4 h", "", ""}, {"8", "8 h", "", ""}};
        const PillSpec btnSpec{.text = learning ? "Stop" : "Start", .variant = learning ? PillVariant::Tonal : PillVariant::Filled,
                               .zoomHover = true, .enabled = !readOnly_};
        const float segW = learning ? 0.f : segmentedWidth(ui_, hours, 10.f);
        const float bw = pillWidth(ui_, btnSpec);
        const InfoRow r{"model_training", learning ? "Learning" : "Teach the fan model",
                        learning ? "Until " + clockOf(f.learnUntil) + ". Steps the fan through fixed speeds, mostly slow ones, so the "
                                   "model can tell what each speed cools. Fine to keep working."
                                 : "Every mode logs temperatures. Learning also holds fixed fan speeds, which the model needs to judge "
                                   "slow and silent steps. Takes over from your steps while it runs.",
                        segW + (segW > 0 ? 8.f : 0.f) + bw};
        const float h = infoRowHeight(ui_, w, r);
        card({x, y, w, h});
        const Box slot = drawInfoRow(ui_, x, y, w, r);
        if (!learning) segmented(ui_, "cooling/learn/h", slot.x, slot.cy() - 18.f, hours, std::to_string(coolingLearnHours_), true, 10.f);
        pillButton(ui_, learning ? "cooling/learn/stop" : "cooling/learn/start", slot.right() - bw, slot.cy() - 16.f, btnSpec);
        y += h + 16.f;
    }
}

}  // namespace settings
