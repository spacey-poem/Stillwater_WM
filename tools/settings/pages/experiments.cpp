#include "app.hpp"

#include <algorithm>
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>

namespace settings {
using namespace kit;

// Experiments: switches for work in progress. Each is off until turned on here.
void App::experiments(float x, float &y, float w) {
    section("skiaui", "Skia UI", x, y, w);
    const bool on = appearCfg_.experimentalSkiaUi;
    card({x, y, w, 72});
    listRow(ui_, "exp/skiaui", {x + 4, y + 4, w - 8, 64}, {
        .icon = "science",
        .text = "Experimental Skia UI",
        .supportingText = on ? "On: the compact top bar and quick settings are one Skia canvas"
                             : "Off: the bar and quick settings use the compositor's rendering",
        .zoomHover = true,
        .trailingWidth = 140.f,
        .flags = kClick,
    });
    toggleSwitch(ui_, "exp/skiaui/sw", x + w - 64, y + 22, on, true, false);
    y += 88;
    card({x, y, w, 80});
    row("exp/skiaui/note", "What it changes",
        "Skia draws the bar, the sheet's grow animation and the glass blur in one canvas. Compact top bar layout only.",
        "info", x, y, w);
    y += 96;

    section("damage", "Damage overlay", x, y, w);
    const bool dmg = appearCfg_.experimentalDamageOverlay;
    card({x, y, w, 72});
    listRow(ui_, "exp/damage", {x + 4, y + 4, w - 8, 64}, {
        .icon = "science",
        .text = "Show window damage",
        .supportingText = dmg ? "On: what the windows layer redraws flashes on screen"
                              : "Off: no overlay",
        .zoomHover = true,
        .trailingWidth = 140.f,
        .flags = kClick,
    });
    toggleSwitch(ui_, "exp/damage/sw", x + w - 64, y + 22, dmg, true, false);
    y += 88;
    card({x, y, w, 80});
    row("exp/damage/note", "What it shows",
        "One tracker covers every window on screen, partly visible ones too, and moves with the camera. Magenta: the part a client redrew. Red: a client redrew all of its window. Orange: a window moved, opened, closed or changed places in the stack. Cyan: the area it tracks.",
        "info", x, y, w);
    y += 96;

    section("blurboxes", "Blur boxes", x, y, w);
    const bool boxes = appearCfg_.experimentalBlurBoxes;
    card({x, y, w, 72});
    listRow(ui_, "exp/boxes", {x + 4, y + 4, w - 8, 64}, {
        .icon = "science",
        .text = "Show blur boxes",
        .supportingText = boxes ? "On: the regions the blurs cache are outlined on screen"
                                : "Off: no overlay",
        .zoomHover = true,
        .trailingWidth = 140.f,
        .flags = kClick,
    });
    toggleSwitch(ui_, "exp/boxes/sw", x + w - 64, y + 22, boxes, true, false);
    y += 88;
    card({x, y, w, 96});
    row("exp/boxes/note", "What it shows",
        "Blue: what the window picture covers (the slidebox). Green: glass reading it. Teal: a live blur's region. Lime: a popout's or widget's backdrop. Yellow flash: a blur was redone there. The slidebox is blurred whole once when damage lands inside it, then slides.",
        "info", x, y, w);
    y += 112;

    blurTraceCard(x, y, w);
}

// The trace as plain text (what the card shows, all of it), through wl-copy.
void App::copyBlurTrace() const {
    const BlurTrace &t = blurTrace_;
    char buf[256];
    std::string out;
    std::snprintf(buf, sizeof buf, "blur trace: %.1f s, %d frames, %d calls, %.1f ms\n\n", t.secs, t.frames, t.calls, t.totalMs);
    out += buf;
    if (!blurTraceCalls_) {
        for (const BlurTraceGroup &g : t.groups) {
            out += g.func + (g.who.empty() ? "" : " - " + g.who) + "\n  " + (g.chain.empty() ? "(top)" : g.chain) + " - " + std::to_string(g.count) + "x";
            if (!g.outcomes.empty()) out += " - " + g.outcomes;
            std::snprintf(buf, sizeof buf, " - max %.2f ms - total %.2f ms", g.maxMs, g.totalMs);
            out += buf;
            if (g.avgArea > 0) {
                std::snprintf(buf, sizeof buf, " - %.2f Mpx", double(g.avgArea) / 1e6);
                out += buf;
            }
            if (g.avgWork >= 0) {
                std::snprintf(buf, sizeof buf, " - redrew %.3f Mpx", double(g.avgWork) / 1e6);
                out += buf;
            }
            out += "\n";
        }
    } else {
        for (const BlurTraceCall &c : t.first) {
            std::snprintf(buf, sizeof buf, "%8.2f %6.2f  ", c.atMs, c.ms);
            out += buf;
            out += std::string(size_t(c.chain.empty() ? 0 : 1 + std::count(c.chain.begin(), c.chain.end(), '>')) * 3, ' ') + c.func;
            if (!c.outcome.empty()) out += "  " + c.outcome;
            if (!c.who.empty()) out += "  [" + c.who + "]";
            out += "\n";
        }
    }
    int pfd[2];
    if (pipe(pfd) != 0) return;
    if (fork() == 0) {
        // wl-copy stays alive to serve the selection: detach it from us.
        if (fork() == 0) {
            close(pfd[1]);
            dup2(pfd[0], STDIN_FILENO);
            close(pfd[0]);
            execlp("wl-copy", "wl-copy", static_cast<char *>(nullptr));
            _exit(1);
        }
        _exit(0);
    }
    close(pfd[0]);
    (void)!write(pfd[1], out.data(), out.size());
    close(pfd[1]);
    wait(nullptr);
}

// Experiments > Blur call trace: a few seconds of the core's blur calls,
// grouped by function, caller and owner (or listed one by one).
void App::blurTraceCard(float x, float &y, float w) {
    section("blurtrace", "Blur call trace", x, y, w);
    const auto &p = ui_.pal();
    const BlurTrace &t = blurTrace_;
    const bool recording = t.state == "recording";
    char buf[256];

    // Record: 1, 3 or 10 s.
    const std::vector<Segment> lengths = {{"1", "1 s"}, {"3", "3 s"}, {"10", "10 s"}};
    const float lw = segmentedWidth(ui_, lengths);
    std::string sub;
    if (recording) {
        std::snprintf(buf, sizeof buf, "Recording… %.1f s left", double(t.leftMs) / 1000.0);
        sub = buf;
    } else if (t.state == "unreachable") {
        sub = "The compositor didn't answer (it records only on the smithay core)";
    } else if (t.state == "done") {
        std::snprintf(buf, sizeof buf, "Last: %.1f s, %d frames, %d calls, %.1f ms in blurs", t.secs, t.frames, t.calls, t.totalMs);
        sub = buf;
    } else {
        sub = "Records who calls each blur function, for whom, and how long it takes";
    }
    card({x, y, w, 72});
    listRow(ui_, "exp/trace", {x + 4, y + 4, w - 8, 64}, {
        .icon = "science",
        .text = "Record blur calls",
        .supportingText = sub,
        .trailingWidth = lw + 24.f,
    });
    const std::string secsNow = t.secs >= 9.5 ? "10" : t.secs > 0 && t.secs < 1.5 ? "1" : "3";
    segmented(ui_, "exp/trace/record", x + w - 16.f - lw, y + 18.f, lengths, secsNow, true);
    y += 88;

    if (t.state != "done") {
        card({x, y, w, 80});
        row("exp/trace/note", "What it records",
            "Every call of the blur functions while it runs, nested under what called it, with whom it was for (a window, a popout, the desktop picture) and what it did: redone, damaged, held. The full log goes to $XDG_RUNTIME_DIR/myshell-blur-trace.log.",
            "info", x, y, w);
        y += 96;
        return;
    }

    const std::vector<Segment> views = {{"groups", "Grouped"}, {"calls", "First calls"}};
    const float vw = segmentedWidth(ui_, views);
    segmented(ui_, "exp/trace/view", x + w - vw, y, views, blurTraceCalls_ ? "calls" : "groups", true);
    PillSpec copySpec{.text = "Copy", .icon = "content_copy", .variant = PillVariant::Tonal, .zoomHover = true};
    pillButton(ui_, "exp/trace/copy", x + w - vw - pillWidth(ui_, copySpec) - 12.f, y + 4.f, copySpec);
    y += 48;

    const float pad = 16.f;
    if (!blurTraceCalls_) {
        const size_t n = std::min<size_t>(t.groups.size(), 24);
        const float rowH = 52.f;
        const float h = n ? float(n) * rowH + 16.f : 56.f;
        card({x, y, w, h});
        if (!n) label(ui_, "No blur function was called.", {x + pad, y + 18, w - 2 * pad, 20}, type::bodyMedium, p.colorOnSurfaceVariant);
        float ry = y + 8.f;
        for (size_t i = 0; i < n; ++i) {
            const BlurTraceGroup &g = t.groups[i];
            const std::string title = g.who.empty() ? g.func : g.func + "  ·  " + g.who;
            std::snprintf(buf, sizeof buf, "%.2f ms", g.totalMs);
            label(ui_, title, {x + pad, ry + 6, w - 2 * pad - 96, 20}, type::titleSmall, p.colorOnSurface);
            label(ui_, buf, {x + w - pad - 96, ry + 6, 96, 20}, type::titleSmall.tnum(), p.colorOnSurface, Align::Right);
            std::string detail = (g.chain.empty() ? std::string("(top)") : g.chain) + "  ·  " + std::to_string(g.count) + "×";
            if (!g.outcomes.empty()) detail += "  ·  " + g.outcomes;
            std::snprintf(buf, sizeof buf, "  ·  max %.2f ms", g.maxMs);
            detail += buf;
            if (g.avgArea > 0) {
                std::snprintf(buf, sizeof buf, "  ·  %.2f Mpx", double(g.avgArea) / 1e6);
                detail += buf;
            }
            if (g.avgWork >= 0) {
                std::snprintf(buf, sizeof buf, "  ·  redrew %.3f Mpx", double(g.avgWork) / 1e6);
                detail += buf;
            }
            label(ui_, detail, {x + pad, ry + 28, w - 2 * pad, 18}, type::bodySmall, p.colorOnSurfaceVariant);
            ry += rowH;
        }
        y += h + 16.f;
        if (t.groups.size() > n) {
            std::snprintf(buf, sizeof buf, "%zu more in the log", t.groups.size() - n);
            label(ui_, buf, {x + pad, y - 8, w - 2 * pad, 18}, type::bodySmall, p.colorOnSurfaceVariant);
            y += 16.f;
        }
    } else {
        const size_t n = t.first.size();
        const float rowH = 22.f;
        const float h = n ? float(n) * rowH + 16.f : 56.f;
        card({x, y, w, h});
        if (!n) label(ui_, "No blur function was called.", {x + pad, y + 18, w - 2 * pad, 20}, type::bodyMedium, p.colorOnSurfaceVariant);
        float ry = y + 8.f;
        for (const BlurTraceCall &c : t.first) {
            const int depth = c.chain.empty() ? 0 : 1 + int(std::count(c.chain.begin(), c.chain.end(), '>'));
            std::snprintf(buf, sizeof buf, "%8.2f  %6.2f", c.atMs, c.ms);
            label(ui_, buf, {x + pad, ry, 120, 20}, type::bodySmall.tnum(), p.colorOnSurfaceVariant);
            std::string text = std::string(size_t(depth) * 3, ' ') + c.func;
            if (!c.outcome.empty()) text += "  " + c.outcome;
            if (!c.who.empty()) text += "  [" + c.who + "]";
            label(ui_, text, {x + pad + 128, ry, w - 2 * pad - 128, 20}, type::bodySmall, p.colorOnSurface);
            ry += rowH;
        }
        y += h + 16.f;
    }
}

}  // namespace settings
