// Settings > Battery: UPower's figures (level, time, charge limit) and the
// Scaphandre split from myshell-settingsd's energy service: tracking, the
// drain right now, the history chart and apps (the shell's BatteryPage.qml
// and components/EnergyHistoryChart.qml).
#include "app.hpp"
#include "command_link.hpp"

#include "ui/draw_util.hpp"
#include "util/icons.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkPath.h>
#include <include/core/SkRRect.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace settings {
using namespace kit;
using stillwater::ui::Rgba;
using stillwater::ui::sk;
namespace {

std::string number(double value, const char *unit) { char b[80]; std::snprintf(b, sizeof(b), "%.1f %s", value, unit); return b; }
std::string duration(int64_t s) { if (s <= 0) return "Estimate unavailable"; return std::to_string(s / 3600) + " h " + std::to_string((s / 60) % 60) + " min"; }

std::string fmtW(double v) {
    char b[32];
    if (v < 0.1) std::snprintf(b, sizeof b, "%d mW", int(std::lround(v * 1000)));
    else std::snprintf(b, sizeof b, v < 10 ? "%.2f W" : "%.1f W", v);
    return b;
}
std::string fmtWh(double v) {
    char b[32];
    if (v < 0.1) std::snprintf(b, sizeof b, "%d mWh", int(std::lround(v * 1000)));
    else std::snprintf(b, sizeof b, v < 10 ? "%.2f Wh" : "%.1f Wh", v);
    return b;
}
std::string fmtHours(double h) {
    if (h <= 0) return "—";
    const int total = int(std::lround(h * 60)), hh = total / 60, mm = total % 60;
    if (hh == 0) return std::to_string(mm) + " min";
    return mm == 0 ? std::to_string(hh) + " h" : std::to_string(hh) + " h " + std::to_string(mm) + " min";
}
std::string clockOf(double ms) {
    const time_t t = time_t(ms / 1000);
    tm lt{};
    localtime_r(&t, &lt);
    char b[8];
    std::strftime(b, sizeof b, "%H:%M", &lt);
    return b;
}

struct RangeSpec { const char *id, *label; int hours, bin; };
constexpr RangeSpec kRanges[] = {{"6h", "6 h", 6, 5}, {"24h", "24 h", 24, 15}, {"3d", "3 days", 72, 60}};
const RangeSpec &rangeOf(const std::string &id) {
    for (const auto &r : kRanges) if (id == r.id) return r;
    return kRanges[1];
}

// The four series, bottom of the stack first; the colour slot follows this order everywhere.
constexpr const char *kSeriesKeys[4] = {"apps", "unattributed", "screen", "devices"};
double binValue(const EnergyBin &b, int s) {
    switch (s) {
        case 0: return b.apps;
        case 1: return b.unattributed;
        case 2: return b.screen;
        default: return b.devices;
    }
}
std::string seriesLabel(int s, bool screenSplit) {
    switch (s) {
        case 0: return "Apps";
        case 1: return "Unattributed CPU & GPU";
        case 2: return "Screen";
        default: return screenSplit ? "System & devices" : "Screen & devices";
    }
}

const char *bucketIcon(const std::string &key) {
    if (key == "_cpu_idle") return "memory";
    if (key == "_screen") return "brightness_medium";
    if (key == "_devices") return "devices";
    if (key == "_kernel") return "terminal";
    return "apps";
}
int bucketSlot(const std::string &key) {
    if (key == "_cpu_idle") return 1;
    if (key == "_screen") return 2;
    if (key == "_devices") return 3;
    return 0;
}

// A wrapped paragraph; returns its height.
float paragraph(Ui &ui, const std::string &s, float x, float y, float w, Font f, Rgba c, float lh, int maxLines = 6) {
    const auto ls = wrap(ui, s, f, w, maxLines);
    lines(ui, ls, x, y + lh * 0.75f, lh, f, c);
    return ls.size() * lh;
}
float paragraphHeight(Ui &ui, const std::string &s, float w, Font f, float lh, int maxLines = 6) {
    return wrap(ui, s, f, w, maxLines).size() * lh;
}

// The Estimate's manual values, in "DO energy manual" order: regulator, screen per %, panel, baseline.
struct ManualSpec {
    const char *key, *icon, *title, *desc;
    float from, to, step;
    std::vector<float> marks;
};
const ManualSpec kManual[4] = {
    {"regulator", "bolt", "Regulator loss", "", 1.0f, 1.8f, 0.01f, {1.0f, 1.2f, 1.4f, 1.6f, 1.8f}},
    {"screen", "brightness_medium", "Backlight per brightness percent", "", 0.f, 0.08f, 0.0005f, {0.f, 0.02f, 0.04f, 0.06f, 0.08f}},
    {"panel", "desktop_windows", "Panel", "Panel and backlight both at 0 keep the screen inside \"Screen & devices\".", 0.f, 4.f, 0.05f,
     {0.f, 1.f, 2.f, 3.f, 4.f}},
    {"baseline", "devices", "Baseline", "", 0.f, 8.f, 0.05f, {0.f, 2.f, 4.f, 6.f, 8.f}},
};
std::string manualText(int i, double v) {
    char b[32];
    if (i == 0) std::snprintf(b, sizeof b, "× %.2f", v);
    else if (i == 1) std::snprintf(b, sizeof b, "%.1f mW/%%", v * 1000);
    else std::snprintf(b, sizeof b, "%.2f W", v);
    return b;
}
void sendManual(SettingsdClient &c, const double v[4]) {
    char args[160];
    std::snprintf(args, sizeof args, "manual %.4f %.5f %.4f %.4f", v[0], v[1], v[2], v[3]);
    c.energyDo(args, "Manual values");
}

}  // namespace

void App::dragEnergySlider(const std::string &key, const Event &e, bool commit) {
    if (readOnly_) return;
    const auto &m = settingsd_.energy().model;
    if (energyDragKey_ != key) {  // a new drag starts from the daemon's values
        energyManualDraft_[0] = m.manualRegulator;
        energyManualDraft_[1] = m.manualScreenPerPercent;
        energyManualDraft_[2] = m.manualPanel;
        energyManualDraft_[3] = m.manualBaseline;
        energyDragKey_ = key;
    }
    for (int i = 0; i < 4; ++i) {
        if (key != kManual[i].key) continue;
        const auto &sp = kManual[i];
        energyManualDraft_[i] = sliderValue(e, {sp.from, sp.to, sp.step, float(energyManualDraft_[i])});
    }
    if (commit) sendManual(settingsd_, energyManualDraft_);
    dirty_ = true;
}

void App::batteryEstimate(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &em = settingsd_.energy();
    const auto &m = em.model;
    if (!em.connected) return;
    const float pad = 16.f;
    const bool manual = m.mode == "manual";

    section("estimate", "Estimate", x, y, w);
    y += 4.f + paragraph(ui_, "Battery ≈ regulator × CPU package + (panel + backlight × brightness while the screen is lit) + baseline. "
                              "In Learn mode these are fitted from each minute on battery against the battery gauge; Manual uses "
                              "the values you set." + (m.configPath.empty() ? std::string() : " Saved in " + m.configPath + "."),
                         x + 4.f, y, w - 8.f, type::bodySmall, P.colorOnSurfaceVariant, 17.f, 8) + 12.f;

    // A SettingRow: icon, title, wrapped description; `trailW` kept free at the right.
    auto rowH = [&](const std::string &desc, float trailW) {
        const float tw = w - 2 * pad - 36.f - (trailW > 0 ? trailW + 12.f : 0.f);
        return std::max(56.f, 34.f + (desc.empty() ? 0.f : paragraphHeight(ui_, desc, tw, type::bodySmall, 17.f)) + 12.f);
    };
    auto drawRow = [&](float ry, const char *icon, const std::string &title, const std::string &desc, float trailW) {
        const float tw = w - 2 * pad - 36.f - (trailW > 0 ? trailW + 12.f : 0.f);
        glyph(ui_, icon, x + pad + 10.f, ry + 24.f, 20, P.primary);
        label(ui_, title, {x + pad + 36.f, ry + 12.f, tw, 22.f}, type::titleSmall, P.colorOnSurface);
        if (!desc.empty()) paragraph(ui_, desc, x + pad + 36.f, ry + 34.f, tw, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
    };

    // Rows, measured first: the card goes behind them.
    const std::vector<Segment> modes = {{"learn", "Learn", "", ""}, {"manual", "Manual", "", ""}};
    const float modeW = segmentedWidth(ui_, modes, 12.f);
    char calib[160];
    if (manual) std::snprintf(calib, sizeof calib, "Using the values below.");
    else if (m.samples > 0) std::snprintf(calib, sizeof calib, "%d minutes learned · typical error %s", m.samples, fmtW(m.rmsError).c_str());
    else std::snprintf(calib, sizeof calib, "Starts from the hand-measured values and refines them as you use the machine unplugged.");
    struct Learned { const char *icon, *title; std::string desc, value; };
    std::vector<Learned> learned;
    if (!manual) {
        char b[4][64];
        std::snprintf(b[0], sizeof b[0], "× %.2f ± %.2f", m.learnedRegulator, m.regulatorSd);
        std::snprintf(b[1], sizeof b[1], "%s ± %s", fmtW(m.learnedPanel).c_str(), fmtW(m.panelSd).c_str());
        std::snprintf(b[2], sizeof b[2], "%.1f mW/%% ± %.1f", m.learnedScreenPerPercent * 1000, m.screenSd * 1000);
        std::snprintf(b[3], sizeof b[3], "%s ± %s", fmtW(m.learnedBaseline).c_str(), fmtW(m.baselineSd).c_str());
        learned = {
            {"bolt", "Regulator loss", "Battery watts per CPU-package watt.", b[0]},
            {"desktop_windows", "Panel", m.screenModelled ? "What the lit screen costs before any backlight."
                                                           : "Not pinned down yet. It needs a few minutes with the screen blanked while on battery.", b[1]},
            {"brightness_medium", "Backlight", "Cost per brightness percent. Sharpens as brightness varies on battery.", b[2]},
            {"devices", "Baseline", "Everything the CPU counters can't see that stays on with the screen off: Wi-Fi, SSD, embedded controller.", b[3]},
        };
    }
    const Font num = type::bodyMedium.px(13).tnum();
    float valueW = 0;
    for (const auto &l : learned) valueW = std::max(valueW, textWidth(ui_, l.value, num));
    const PillSpec useSpec{.text = "Use learned", .variant = PillVariant::Tonal, .zoomHover = true, .enabled = !readOnly_};
    const PillSpec resetSpec{.text = "Reset", .icon = "restart_alt", .variant = PillVariant::Outlined, .zoomHover = true, .enabled = !readOnly_};
    const float useW = pillWidth(ui_, useSpec), resetW = pillWidth(ui_, resetSpec), btnsW = useW + 8.f + resetW;
    const std::string actionsDesc = "Freeze the current fit as the manual values, or throw it away and start again from the hand-measured ones.";
    // Manual order on screen follows the QML: regulator, panel, backlight, baseline.
    const int manualOrder[4] = {0, 2, 1, 3};

    float cardH = rowH(calib, modeW);
    for (const auto &l : learned) cardH += 1.f + rowH(l.desc, valueW);
    if (manual) for (int k : manualOrder) cardH += 1.f + rowH(kManual[k].desc, 80.f) + 40.f;
    cardH += 1.f + rowH(actionsDesc, btnsW);
    card({x, y, w, cardH});

    float ry = y;
    {
        const float h = rowH(calib, modeW);
        drawRow(ry, "model_training", "Calibration", calib, modeW);
        segmented(ui_, "battery/energy/mode", x + w - pad - modeW, ry + h / 2 - 18.f, modes, manual ? "manual" : "learn", true, 12.f);
        ry += h;
    }
    auto divider = [&] { fill(ui_, {x + pad, ry, w - 2 * pad, 1}, 0, fade(P.outlineVariant, 0.35f)); ry += 1.f; };
    for (const auto &l : learned) {
        divider();
        const float h = rowH(l.desc, valueW);
        drawRow(ry, l.icon, l.title, l.desc, valueW);
        label(ui_, l.value, {x + w - pad - valueW, ry, valueW, h}, num, P.colorOnSurface, Align::Right);
        ry += h;
    }
    if (manual) {
        const double daemon[4] = {m.manualRegulator, m.manualScreenPerPercent, m.manualPanel, m.manualBaseline};
        for (int k : manualOrder) {
            divider();
            const auto &sp = kManual[k];
            const bool dragging = energyDragKey_ == sp.key;
            const double v = dragging ? energyManualDraft_[k] : daemon[k];
            const std::string vt = manualText(k, v);
            const float vw = std::max(64.f, textWidth(ui_, vt, type::labelSmall) + 20.f);
            const float h = rowH(sp.desc, vw);
            drawRow(ry, sp.icon, sp.title, sp.desc, vw);
            rect(ui_, {x + w - pad - vw, ry + 12.f, vw, 24.f}, 12.f, P.secondaryContainer);
            label(ui_, vt, {x + w - pad - vw, ry + 12.f, vw, 24.f}, type::labelSmall, P.colorOnSecondaryContainer, Align::Center);
            seekBar(ui_, std::string("battery/energy/slider/") + sp.key, {x + pad, ry + h - 4.f, w - 2 * pad, 26.f}, {
                .range = {sp.from, sp.to, sp.step, float(v)},
                .scaleAlways = true,
                .scaleText = [k](float t) { return manualText(k, t); },
                .scaleMarks = sp.marks,
                .enabled = !readOnly_,
            });
            ry += h + 40.f;
        }
    }
    divider();
    {
        const float h = rowH(actionsDesc, btnsW);
        drawRow(ry, "tune", "Learned values", actionsDesc, btnsW);
        pillButton(ui_, "battery/energy/adopt", x + w - pad - btnsW, ry + h / 2 - 16.f, useSpec);
        pillButton(ui_, "battery/energy/reset-learning", x + w - pad - resetW, ry + h / 2 - 16.f, resetSpec);
        ry += h;
    }
    y = ry + 16.f;
}

void App::requestBatteryHistory() {
    const auto &r = rangeOf(batteryRange_);
    // Every minute while the page shows (a new logged minute); soon again if the daemon isn't there yet.
    nextEnergyHistory_ = stillwater::svc::monoMs() + (settingsd_.requestEnergyHistory(r.hours, r.bin) ? 60000 : 2000);
}

bool App::batteryEvent(const Event &e) {
    if (e.is("cmd/scaphandre")) {
        openTerminal("sudo systemctl start scaphandre");
        return true;
    }
    std::string tail;
    if (!e.under("battery/energy/", &tail)) return false;
    if (tail.rfind("range/", 0) == 0) {
        batteryRange_ = rangeOf(tail.substr(6)).id;
        requestBatteryHistory();
    } else if (tail.rfind("view/", 0) == 0) {
        batteryAppsView_ = tail.substr(5) == "now" ? "now" : "session";
    } else if (tail == "mode/learn" || tail == "mode/manual") {
        if (!readOnly_) settingsd_.energyDo(tail == "mode/learn" ? "mode learn" : "mode manual", "Calibration");
    } else if (tail == "adopt") {
        if (!readOnly_) settingsd_.energyDo("adopt", "Use learned");
    } else if (tail == "reset-learning") {
        if (!readOnly_) settingsd_.energyDo("reset-learning", "Reset learning");
    } else if (tail.rfind("slider/", 0) == 0 && tail.find("/tick/") != std::string::npos) {
        const size_t tk = tail.find("/tick/");
        const std::string key = tail.substr(7, tk - 7);
        const double v = std::atof(tail.c_str() + tk + 6);
        const auto &m = settingsd_.energy().model;
        double vals[4] = {m.manualRegulator, m.manualScreenPerPercent, m.manualPanel, m.manualBaseline};
        for (int i = 0; i < 4; ++i) if (key == kManual[i].key) vals[i] = v;
        if (!readOnly_) sendManual(settingsd_, vals);
    } else if (tail == "tracking" || tail == "tracking/sw") {
        if (!readOnly_) settingsd_.energyDo(settingsd_.energy().trackingEnabled ? "tracking off" : "tracking on", "Per-app tracking");
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

void App::energyHistoryChart(Box b, int binMinutes) {
    const auto &P = ui_.pal();
    const auto &bins = settingsd_.energyHistory();
    const float plotLeft = b.x + 44.f, plotRight = b.right() - 8.f, plotTop = b.y + 10.f, plotBottom = b.bottom() - 24.f;
    const float barStep = bins.empty() ? 0.f : (plotRight - plotLeft) / float(bins.size());

    bool hasData = false, screenSplit = false;
    double m = 0;
    for (const auto &bin : bins) {
        if (bin.minutes > 0) hasData = true;
        if (bin.screen > 0.001) screenSplit = true;
        double t = 0;
        for (int s = 0; s < 4; ++s) t += std::max(0.0, binValue(bin, s));
        m = std::max(m, t);
    }
    // The axis top rounded up to 1, 2, 2.5 or 5 × a power of ten, so gridlines land on readable values.
    double axisMax = 10;
    if (m > 0) {
        const double p = std::pow(10.0, std::floor(std::log10(m)));
        axisMax = 10 * p;
        for (double k : {1.0, 2.0, 2.5, 5.0, 10.0}) if (k * p >= m) { axisMax = k * p; break; }
    }
    auto yFor = [&](double v) { return float(plotBottom - v / axisMax * (plotBottom - plotTop)); };

    // Recessive grid: three hairlines and their labels.
    const Font axisF = type::labelSmall.tnum();
    for (int i = 0; i < 3; ++i) {
        const double v = axisMax * i / 2;
        const float gy = std::round(yFor(v));
        fill(ui_, {plotLeft, gy, plotRight - plotLeft, 1}, 0, fade(P.outlineVariant, i == 0 ? 0.9f : 0.5f));
        char lbl[24];
        if (v == 0) std::snprintf(lbl, sizeof lbl, "0");
        else if (std::fmod(v, 1.0) == 0) std::snprintf(lbl, sizeof lbl, "%.0f W", v);
        else std::snprintf(lbl, sizeof lbl, "%.1f W", v);
        label(ui_, lbl, {b.x, gy - 8.f, plotLeft - b.x - 8.f, 16.f}, axisF, P.colorOnSurfaceVariant, Align::Right);
    }

    // Hover: the bin under the pointer, a crosshair band and a tooltip with every value.
    const bool over = ui_.hit("battery/energy/chart", b, 0, kTrack);
    int hoverIndex = -1;
    if (over && barStep > 0) {
        hoverIndex = int(std::floor((ui_.pointer().fX - plotLeft) / barStep));
        if (hoverIndex < 0 || hoverIndex >= int(bins.size())) hoverIndex = -1;
    }
    if (hoverIndex >= 0)
        fill(ui_, {plotLeft + hoverIndex * barStep, plotTop, barStep, plotBottom - plotTop}, 0, fade(P.colorOnSurface, 0.06f));

    // Stacked bars: a surface gap under every segment but the first, the top one rounded.
    SkCanvas *c = ui_.canvas();
    const float gap = barStep >= 5 ? 2.f : 1.f, bw = std::max(1.f, barStep - gap);
    for (size_t i = 0; i < bins.size(); ++i) {
        const auto &bin = bins[i];
        if (bin.minutes <= 0) continue;
        const float bx = plotLeft + i * barStep + gap / 2;
        int top = -1;
        for (int s = 0; s < 4; ++s) if (binValue(bin, s) > 0) top = s;
        double base = 0;
        for (int s = 0; s <= top; ++s) {
            const double v = std::max(0.0, binValue(bin, s));
            if (v <= 0) continue;
            const float y0 = yFor(base), y1 = yFor(base + v);
            base += v;
            const float h = y0 - y1 - (s > 0 ? gap : 0.f);
            if (h <= 0.5f) continue;
            const float r = s == top ? std::min({4.f, bw / 2, h}) : 0.f;
            SkPaint paint;
            paint.setAntiAlias(true);
            paint.setColor4f(sk(P.chartSeries[s]));
            const SkVector radii[4] = {{r, r}, {r, r}, {0, 0}, {0, 0}};  // top-left, top-right rounded
            SkRRect rr;
            rr.setRectRadii(SkRect::MakeXYWH(bx, y1, bw, h), radii);
            c->drawRRect(rr, paint);
        }
    }

    // Time labels: about five across, on bin boundaries.
    if (!bins.empty()) {
        float prevRight = -1e9f;
        for (int k = 0; k < 5; ++k) {
            const int bi = int(std::lround(k * (bins.size() - 1) / 4.0));
            const std::string t = clockOf(bins[size_t(bi)].t);
            const float tw = textWidth(ui_, t, axisF);
            const float tx = std::max(plotLeft, std::min(plotRight - tw, plotLeft + (bi + 0.5f) * barStep - tw / 2));
            if (tx < prevRight + 6.f) continue;
            prevRight = tx + tw;
            label(ui_, t, {tx, plotBottom + 6.f, tw, 16.f}, axisF, P.colorOnSurfaceVariant);
        }
    }

    if (!hasData) {
        const float pw = b.w - 80.f;
        const std::string msg = "No battery history in this range yet. It builds up minute by minute while the machine runs unplugged.";
        const float ph = paragraphHeight(ui_, msg, pw, type::bodyMedium, 19.f, 3);
        const auto ls = wrap(ui_, msg, type::bodyMedium, pw, 3);
        lines(ui_, ls, b.cx(), b.cy() - ph / 2 + 14.f, 19.f, type::bodyMedium, P.colorOnSurfaceVariant, Align::Center);
    }

    // The tooltip, top of the stack first (the bars' visual order).
    const float tipK = ui_.ease("battery/energy/chart#tip", hoverIndex >= 0 && bins[size_t(hoverIndex)].minutes > 0 ? 1.f : 0.f, "quick");
    static int lastTip = -1;
    if (hoverIndex >= 0 && bins[size_t(hoverIndex)].minutes > 0) lastTip = hoverIndex;
    if (tipK > 0.01f && lastTip >= 0 && lastTip < int(bins.size())) {
        const auto &bin = bins[size_t(lastTip)];
        const Font headF = type::labelMedium.tnum(), rowF = type::bodySmall.tnum();
        std::vector<std::pair<int, std::string>> rows;  // slot (-1: battery), text
        rows.push_back({-1, "Battery " + fmtW(bin.battery)});
        for (int s = 3; s >= 0; --s) rows.push_back({s, seriesLabel(s, screenSplit) + "  " + fmtW(binValue(bin, s))});
        const std::string head = clockOf(bin.t) + "–" + clockOf(bin.t + binMinutes * 60000.0);
        float tw = textWidth(ui_, head, headF);
        for (const auto &[slot, t] : rows) tw = std::max(tw, textWidth(ui_, t, rowF) + (slot >= 0 ? 14.f : 0.f));
        const float tipW = tw + 20.f, tipH = 16.f + 18.f + rows.size() * 17.f;
        const float anchorX = plotLeft + (lastTip + 0.5f) * barStep;
        const float tx = anchorX + 12.f + tipW > b.right() ? anchorX - 12.f - tipW : anchorX + 12.f;
        const float ty = plotTop;
        rect(ui_, {tx, ty, tipW, tipH}, 10.f, fade(P.surfaceContainerHighest, tipK), 1.f, fade(P.outlineVariant, tipK));
        label(ui_, head, {tx + 10.f, ty + 8.f, tw, 18.f}, headF, fade(P.colorOnSurface, tipK));
        float ry = ty + 8.f + 18.f;
        for (const auto &[slot, t] : rows) {
            float lx = tx + 10.f;
            if (slot >= 0) {
                fill(ui_, {lx, ry + 4.5f, 8.f, 8.f}, 2.f, fade(P.chartSeries[slot], tipK));
                lx += 14.f;
            }
            label(ui_, t, {lx, ry, tw, 17.f}, rowF, fade(slot < 0 ? P.colorOnSurface : P.colorOnSurfaceVariant, tipK));
            ry += 17.f;
        }
    }
}

void App::batteryEnergy(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &em = settingsd_.energy();
    const float pad = 16.f;

    section("usage", "Where it goes", x, y, w);
    y += 4.f + paragraph(ui_, "Totals come from the battery gauge; the split per app comes from the CPU and GPU energy counters "
                              "(Scaphandre) and each app's CPU and GPU time.",
                         x + 4.f, y, w - 8.f, type::bodySmall, P.colorOnSurfaceVariant, 17.f) + 12.f;

    if (!em.connected) {
        card({x, y, w, 64});
        row("battery/energy/offline", "Settings service isn't running", "myshell-settingsd provides the per-app figures.", "error", x, y, w);
        y += 8.f + 24.f;
        return;
    }

    // ── Tracking ──
    {
        const std::string desc = em.trackingEnabled && em.powerSaver
            ? "Paused while the power mode is Power saver; resumes when you leave it."
            : em.trackingEnabled
                ? "Splits the drain between apps, the screen and devices. Asks Scaphandre every 5 seconds, which costs about 3% of one CPU core."
                : "Off: only the battery gauge is read. Runtime and the totals since unplugging still update; the split per app and the history stop.";
        const float tw = w - 2 * pad - 36.f - kSwitchW - 12.f;
        const float h = std::max(64.f, 34.f + paragraphHeight(ui_, desc, tw, type::bodySmall, 17.f) + 14.f);
        card({x, y, w, h});
        ui_.hit("battery/energy/tracking", {x + 4.f, y + 4.f, w - 8.f, h - 8.f}, radiusSm, readOnly_ ? 0u : kClick);
        glyph(ui_, "monitoring", x + pad + 10.f, y + 24.f, 20, P.primary);
        label(ui_, "Per-app tracking", {x + pad + 36.f, y + 12.f, tw, 22.f}, type::titleSmall, P.colorOnSurface);
        paragraph(ui_, desc, x + pad + 36.f, y + 34.f, tw, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
        toggleSwitch(ui_, "battery/energy/tracking/sw", x + w - pad - kSwitchW, y + h / 2 - kSwitchH / 2, em.trackingEnabled, !readOnly_, false);
        y += h + 12.f;
    }
    if (em.trackingActive && !em.available) {
        const std::string desc = em.status + ". The battery total still updates.";
        const float tw = w - 2 * pad - 36.f;
        const float pH = paragraphHeight(ui_, desc, tw, type::bodySmall, 17.f);
        const float h = std::max(84.f, 34.f + pH + 6.f + commandLinkHeight() + 12.f);
        card({x, y, w, h});
        glyph(ui_, "error", x + pad + 10.f, y + 24.f, 20, P.errorColor);
        label(ui_, "Per-app figures unavailable", {x + pad + 36.f, y + 12.f, tw, 22.f}, type::titleSmall, P.colorOnSurface);
        paragraph(ui_, desc, x + pad + 36.f, y + 34.f, tw, type::bodySmall, P.colorOnSurfaceVariant, 17.f);
        commandLink(ui_, "cmd/scaphandre", x + pad + 32.f, y + 34.f + pH + 4.f, tw, "sudo systemctl start scaphandre");
        y += h + 12.f;
    }

    // ── Now ──
    {
        const double nowV[4] = {em.appsWatts, em.unattributedCpuWatts, em.screenWatts, em.devicesWatts};
        const double nowTotal = nowV[0] + nowV[1] + nowV[2] + nowV[3];
        const std::string big = em.onBattery ? fmtHours(em.remainingHours) + " left" : (status_.battery.charging ? "Charging" : "On AC power");
        std::string sub;
        if (!em.onBattery) {
            sub = "Battery figures appear once you unplug.";
            if (em.trackingActive) sub += " Apps below are what they'd cost on battery right now.";
        } else {
            sub = fmtW(em.batteryWatts) + " now" + (em.screenOn ? "" : " (screen off)");
            if (em.averageWatts > 0) sub += " · " + fmtW(em.averageWatts) + " average over " + fmtHours(em.sessionHours);
            if (em.projectedHours > 0) sub += " · about " + fmtHours(em.projectedHours) + " on a full charge";
        }
        const float iw = w - 36.f;
        const float subH = paragraphHeight(ui_, sub, iw, type::bodyMedium.px(13), 18.f);
        int legendRows = 0;
        for (int s = 0; s < 4; ++s) if (s != 2 || em.screenModelled) ++legendRows;
        const float barH = nowTotal > 0 ? 10.f + 12.f + 12.f + legendRows * 24.f : 0.f;
        const float h = 18.f + 38.f + 6.f + subH + barH + 18.f;
        card({x, y, w, h});
        float cy = y + 18.f;
        label(ui_, big, {x + 18.f, cy, iw, 38.f}, Font{30, 600}, P.colorOnSurface);
        cy += 38.f + 6.f;
        paragraph(ui_, sub, x + 18.f, cy, iw, type::bodyMedium.px(13), P.colorOnSurfaceVariant, 18.f);
        cy += subH;
        if (nowTotal > 0) {
            // Part-to-whole of the drain right now, then a legend with the numbers as text.
            cy += 10.f;
            int segments = 0;
            for (double v : nowV) if (v > 0) ++segments;
            const float avail = iw - 2.f * std::max(0, segments - 1);
            float bx = x + 18.f;
            for (int s = 0; s < 4; ++s) {
                if (nowV[s] <= 0) continue;
                const float target = std::max(2.f, avail * float(nowV[s] / nowTotal));
                const float sw = ui_.ease("battery/energy/now#" + std::to_string(s), target, "standard");
                fill(ui_, {bx, cy, sw, 12.f}, 4.f, P.chartSeries[s]);
                bx += sw + 2.f;
            }
            cy += 12.f + 12.f;
            const Font num = type::bodyMedium.px(13).tnum();
            for (int s = 0; s < 4; ++s) {
                if (s == 2 && !em.screenModelled) continue;
                fill(ui_, {x + 18.f, cy + 7.f, 10.f, 10.f}, 3.f, P.chartSeries[s]);
                label(ui_, seriesLabel(s, em.screenModelled), {x + 36.f, cy, iw - 160.f, 24.f}, type::bodyMedium.px(13), P.colorOnSurface);
                char pct[16];
                std::snprintf(pct, sizeof pct, "%d%%", int(std::lround(100 * nowV[s] / std::max(nowTotal, 1e-9))));
                label(ui_, pct, {x + w - 18.f - 44.f, cy, 44.f, 24.f}, num, P.colorOnSurfaceVariant, Align::Right);
                label(ui_, fmtW(nowV[s]), {x + w - 18.f - 44.f - 12.f - 80.f, cy, 80.f, 24.f}, num, P.colorOnSurface, Align::Right);
                cy += 24.f;
            }
        }
        y += h + 16.f;
    }

    // ── History ──
    section("history", "History", x, y, w);
    {
        const auto &range = rangeOf(batteryRange_);
        bool screenSplit = false;
        for (const auto &bin : settingsd_.energyHistory()) if (bin.screen > 0.001) { screenSplit = true; break; }
        std::vector<Segment> opts;
        for (const auto &r : kRanges) opts.push_back({r.id, r.label, "", ""});
        const float segW = segmentedWidth(ui_, opts, 12.f);
        const float chartH = 200.f, legendH = 22.f;
        const float h = 16.f + 36.f + 10.f + chartH + 10.f + legendH + 16.f;
        card({x, y, w, h});
        label(ui_, "Battery drain on battery power", {x + 16.f, y + 16.f, w - 32.f - segW - 12.f, 36.f}, type::bodyMedium, P.colorOnSurface);
        segmented(ui_, "battery/energy/range", x + w - 16.f - segW, y + 16.f, opts, range.id, true, 12.f);
        energyHistoryChart({x + 16.f, y + 16.f + 36.f + 10.f, w - 32.f, chartH}, range.bin);
        float lx = x + 16.f;
        const float ly = y + 16.f + 36.f + 10.f + chartH + 10.f;
        for (int s = 0; s < 4; ++s) {
            if (s == 2 && !screenSplit) continue;
            const std::string t = s == 3 && screenSplit ? "System & devices" : seriesLabel(s, em.screenModelled);
            fill(ui_, {lx, ly + 6.f, 10.f, 10.f}, 3.f, P.chartSeries[s]);
            label(ui_, t, {lx + 16.f, ly, 220.f, legendH}, type::bodySmall, P.colorOnSurfaceVariant);
            lx += 16.f + textWidth(ui_, t, type::bodySmall) + 16.f;
        }
        y += h + 16.f;
    }

    // ── Apps ──
    {
        const bool session = batteryAppsView_ == "session";
        const std::vector<Segment> views = {{"session", "Since unplugged", "", ""}, {"now", "Right now", "", ""}};
        const float segW = segmentedWidth(ui_, views, 12.f);
        section("apps", "Apps", x, y, w);
        segmented(ui_, "battery/energy/view", x + w - segW, y - 40.f, views, batteryAppsView_, true, 12.f);
        y += 4.f;

        // Rows that would read "0 mWh" / "0 mW" are noise.
        std::vector<const EnergyApp *> rows;
        for (const auto &r : session ? em.sessionApps : em.apps)
            if ((session ? r.energyWh : r.watts) >= 0.0005 && rows.size() < 15) rows.push_back(&r);
        if (rows.empty()) {
            const std::string title = session ? "Nothing since unplugging yet" : "No app activity measured yet";
            const std::string desc = session ? (em.onBattery ? "Figures build up every few seconds." : "This fills in once the machine is running on battery.")
                                             : "Waiting for the first reading from Scaphandre.";
            card({x, y, w, 64});
            row("battery/energy/none", title, desc, "hourglass_empty", x, y, w);
            y += 8.f + 16.f;
            return;
        }
        double maxValue = 0;
        for (const auto *r : rows) maxValue = std::max(maxValue, session ? r->energyWh : r->watts);
        const float rowH = 58.f;
        card({x, y, w, rows.size() * rowH});
        int iconBudget = 4;
        const Font num = type::bodyMedium.px(13).tnum();
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto &r = *rows[i];
            const float ry = y + i * rowH;
            const bool bucket = !r.key.empty() && r.key[0] == '_';
            const double value = session ? r.energyWh : r.watts;
            if (i > 0) fill(ui_, {x + 16.f, ry, w - 32.f, 1.f}, 0, fade(P.outlineVariant, 0.6f));
            sk_sp<SkImage> img;
            if (!bucket && !r.iconName.empty()) {
                std::string path = stillwater::iface::themeIconPath(r.iconName, "Applications");
                if (path.empty()) path = stillwater::iface::iconPathFor(r.iconName);
                img = appIcon(path, iconBudget);
            }
            if (img) ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(x + 18.f, ry + (rowH - 28.f) / 2, 28, 28),
                                                 SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));
            else glyph(ui_, bucketIcon(r.key), x + 32.f, ry + rowH / 2, 22, P.colorOnSurfaceVariant);
            const float cx = x + 60.f, cw = w - 60.f - 18.f;
            const std::string vt = session ? fmtWh(r.energyWh) : fmtW(r.watts);
            const float vw = textWidth(ui_, vt, num);
            label(ui_, r.name, {cx, ry + 8.f, cw - vw - 12.f, 20.f}, type::bodyMedium, P.colorOnSurface);
            label(ui_, vt, {cx + cw - vw, ry + 8.f, vw, 20.f}, num, P.colorOnSurface);
            // Magnitude bar, scaled to the largest row.
            fill(ui_, {cx, ry + 31.f, cw, 4.f}, 2.f, P.surfaceContainerHighest);
            const float target = maxValue > 0 ? std::max(2.f, cw * float(value / maxValue)) : 0.f;
            const float bw = ui_.ease("battery/energy/app#" + r.key + (session ? "#s" : "#n"), target, "standard");
            fill(ui_, {cx, ry + 31.f, bw, 4.f}, 2.f, P.chartSeries[bucketSlot(r.key)]);
            std::string note;
            if (session) note = std::to_string(int(std::lround(r.share * 100))) + "% of the battery used since unplugging";
            else {
                note = "CPU " + fmtW(r.cpuWatts);
                if (r.gpuWatts > 0.0005) note += " · GPU " + fmtW(r.gpuWatts);
                if (r.processCount > 1) note += " · " + std::to_string(r.processCount) + " processes";
            }
            label(ui_, note, {cx, ry + 38.f, cw, 16.f}, type::labelSmall, P.colorOnSurfaceVariant);
        }
        y += rows.size() * rowH + 16.f;
    }
}

void App::battery(float x, float &y, float w) {
    const auto &b = status_.battery; const auto &p = ui_.pal();
    section("battery", "Battery", x, y, w);
    if (!b.present) { card({x, y, w, 88}); row("battery/empty", "No battery detected", "Battery information comes from UPower.", "battery_unknown", x, y, w); y += 48; return; }
    card({x, y, w, 152});
    glyph(ui_, b.charging ? "battery_charging_full" : "battery_full", x + 40, y + 48, 40, b.charging ? p.chargingColor : p.primary);
    text(ui_, std::to_string(b.percent) + "%", x + 76, y + 60, type::displaySmall.tnum(), p.colorOnSurface);
    const std::string state = b.full ? "Fully charged" : b.limitHolding ? "Charge limit holding" : b.charging ? "Charging" : b.plugged ? "Plugged in" : "On battery";
    label(ui_, state, {x + 20, y + 76, w - 40, 28}, type::bodyMedium, p.colorOnSurfaceVariant);
    const float charge = ui_.ease("battery/charge", std::clamp(b.percent / 100.f, 0.f, 1.f), "standard", true);
    fill(ui_, {x + 20, y + 120, w - 40, 8}, 4, p.surfaceContainerHighest);
    fill(ui_, {x + 20, y + 120, (w - 40) * charge, 8}, 4, b.charging ? p.chargingColor : p.primary); y += 176;
    card({x, y, w, 184});
    row("battery/time", b.charging ? "Until full" : "Time remaining", "UPower estimate", "schedule", x, y, w, duration(b.charging ? b.toFull : b.toEmpty));
    row("battery/watts", b.charging ? "Charging power" : "Power draw", "Current energy rate", "bolt", x, y, w, number(b.watts, "W"));
    row("battery/capacity", "Full-charge capacity", "Battery capacity", "battery_full", x, y, w, number(b.capacityWh, "Wh")); y += 32;
    card({x, y, w, 128});
    row("battery/limit", "Charge limit", b.limitAvailable ? "Read-only in this app" : "Charge-limit service unavailable", "battery_horiz_075", x, y, w,
        b.limitAvailable ? std::to_string(b.limitLower) + "–" + std::to_string(b.limitUpper) + "%" : "—");
    listRow(ui_, "battery/full", {x + 4, y, w - 8, 56}, {.icon = "battery_charging_full", .text = "Charge to 100% once", .supportingText = "Then return to the charge limit", .zoomHover = true, .enabled = b.limitAvailable, .trailingWidth = 64});
    toggleSwitch(ui_, "battery/full/switch", x + w - 64, y + 14, b.fullOnce, b.limitAvailable, false); y += 88;
    y += 8.f;
    batteryEnergy(x, y, w);
    batteryEstimate(x, y, w);
}
}
