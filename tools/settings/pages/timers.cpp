// Automation > Setting timers: what runs now, a new timer (or a schedule
// that repeats one), and the schedules. The engine is myshell-settingsd's
// "timers" service (tools/settingsd/timer_engine.hpp); this page shows its
// state and sends DO timers commands. A "Timer" button on another page
// (Power, Appearance) opens the editor here on its setting.
#include "app.hpp"
#include "util/time_format.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace settings {
using namespace kit;

namespace {

constexpr float kRowH = 64.f;

const std::vector<std::pair<int, const char *>> kOnceFor = {{15, "15 min"}, {30, "30 min"}, {60, "1 h"},
                                                            {120, "2 h"},   {240, "4 h"},   {480, "8 h"}};
const std::vector<std::pair<int, const char *>> kRepeatFor = {{30, "30 min"}, {60, "1 h"}, {120, "2 h"},
                                                              {240, "4 h"},   {480, "8 h"}, {720, "12 h"}};

std::string clock(int minutes) {
    return stillwater::timefmt::formatMinutes(minutes);
}

std::string minutesLabel(int m) {
    if (m % 60 == 0) return std::to_string(m / 60) + " h";
    if (m < 60) return std::to_string(m) + " min";
    return std::to_string(m / 60) + " h " + std::to_string(m % 60) + " min";
}

// A segmented row that wraps into as many rows as it needs; returns the
// height used. Every row's segments are `id/<value>`.
float wrappedSegments(Ui &ui, const std::string &id, float x, float y, float w, const std::vector<Segment> &opts,
                      const std::string &value) {
    std::vector<std::vector<Segment>> rows(1);
    for (const auto &o : opts) {
        rows.back().push_back(o);
        if (rows.back().size() > 1 && segmentedWidth(ui, rows.back(), 10.f) > w) {
            rows.back().pop_back();
            rows.push_back({o});
        }
    }
    float yy = y;
    for (const auto &r : rows) {
        segmented(ui, id, x, yy, r, value, true, 10.f);
        yy += 44.f;
    }
    return yy - y;
}

}  // namespace

void App::openTimerEditor(const std::string &key) {
    const TimersState &st = settingsd_.timers();
    const TimerSetting *s = st.setting(key);
    if (!s) {
        notify({Notice::Info, timerSlot(st, key).note});
        return;
    }
    if (!page_ || page_->id != "timers") navigate("timers");
    timerKey_ = key;
    timerRepeat_ = false;
    timerSchedId_.clear();
    const TimerRun *run = st.timerFor(key);
    timerValue_ = run ? run->value : s->suggested;
    timerForMin_ = 60;
    pendingSection_ = "new";
    dirty_ = true;
}

bool App::timerEvent(const Event &e) {
    std::string tail;
    const TimersState &st = settingsd_.timers();
    auto send = [&](const std::string &args, const std::string &what) {
        if (readOnly_) {
            notify({Notice::Info, "Read-only mode: no timer was changed."});
            return false;
        }
        if (!settingsd_.timersDo(args, what)) {
            notify({Notice::Error, "The settings daemon is not running"});
            return false;
        }
        return true;
    };
    if (e.under("timers/new/", &tail)) {
        openTimerEditor(tail);
    } else if (e.is("timers/close")) {
        timerKey_.clear();
        timerSchedId_.clear();
    } else if (e.under("timers/value/", &tail)) {
        timerValue_ = std::atoi(tail.c_str());
    } else if (e.under("timers/for/", &tail)) {
        timerForMin_ = std::max(1, std::atoi(tail.c_str()));
    } else if (e.under("timers/mode/", &tail)) {
        timerRepeat_ = tail == "repeat";
        const auto &opts = timerRepeat_ ? kRepeatFor : kOnceFor;
        if (std::none_of(opts.begin(), opts.end(), [&](auto &o) { return o.first == timerForMin_; })) timerForMin_ = 60;
    } else if (e.under("timers/days/", &tail)) {
        timerDays_ = std::clamp(std::atoi(tail.c_str()), 1, 127);
    } else if (e.under("timers/day/", &tail)) {
        const int bit = 1 << std::clamp(std::atoi(tail.c_str()), 0, 6);
        if ((timerDays_ ^ bit) != 0) timerDays_ ^= bit;  // at least one day stays
    } else if (e.under("timers/start/", &tail)) {
        timerStartMin_ = (((timerStartMin_ + std::atoi(tail.c_str())) % 1440) + 1440) % 1440;
    } else if (e.is("timers/go")) {
        const TimerSetting *s = st.setting(timerKey_);
        if (!s) return true;
        const std::string v = std::to_string(timerValue_);
        bool sent;
        if (!timerRepeat_) {
            const std::string end = "+" + std::to_string(timerForMin_ * 60);
            const TimerRun *run = st.timerFor(timerKey_);
            sent = run ? send("update " + run->id + " " + v + " " + end, s->name)
                       : send("start " + timerKey_ + " " + v + " " + end, s->name);
        } else {
            const std::string rest = v + " " + std::to_string(timerDays_) + " " + std::to_string(timerStartMin_) + " " +
                                     std::to_string(timerForMin_);
            sent = timerSchedId_.empty() ? send("schedule add " + timerKey_ + " " + rest, s->name + " schedule")
                                         : send("schedule update " + timerSchedId_ + " " + rest, s->name + " schedule");
        }
        if (sent) {
            timerKey_.clear();
            timerSchedId_.clear();
        }
    } else if (e.under("timers/end/", &tail)) {
        send("cancel " + tail, "End timer");
    } else if (e.under("timers/keep/", &tail)) {
        send("keep " + tail, "Keep value");
    } else if (e.under("timers/sched/edit/", &tail)) {
        for (const auto &sc : st.schedules)
            if (sc.id == tail) {
                if (!page_ || page_->id != "timers") navigate("timers");
                timerKey_ = sc.key;
                timerSchedId_ = sc.id;
                timerRepeat_ = true;
                timerValue_ = sc.value;
                timerDays_ = sc.days;
                timerStartMin_ = sc.startMin;
                timerForMin_ = sc.durationMin;
                pendingSection_ = "new";
            }
    } else if (e.under("timers/sched/toggle/", &tail)) {
        for (const auto &sc : st.schedules)
            if (sc.id == tail) send("schedule enable " + tail + (sc.enabled ? " off" : " on"), sc.enabled ? "Pause" : "Resume");
    } else if (e.under("timers/sched/skip/", &tail)) {
        send("schedule skip " + tail, "Skip");
    } else if (e.under("timers/sched/run/", &tail)) {
        send("schedule run " + tail, "Run now");
    } else if (e.under("timers/sched/del/", &tail)) {
        send("schedule remove " + tail, "Delete schedule");
        if (timerSchedId_ == tail) timerKey_.clear(), timerSchedId_.clear();
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

void App::timers(float x, float &y, float w) {
    const auto &p = ui_.pal();
    const TimersState &st = settingsd_.timers();

    if (!st.connected) {
        section("running", "Setting timers", x, y, w);
        card({x, y, w, kRowH + 8});
        listRow(ui_, "timers/offline", {x + 4, y + 4, w - 8, 56},
                {.icon = "timer_off", .text = "The settings daemon is not running",
                 .supportingText = "Timers run in myshell-settingsd, part of the core session", .flags = kNoHover});
        y += kRowH + 8 + 16;
        return;
    }

    // ── Running ──
    section("running", "Running now", x, y, w);
    if (st.timers.empty()) {
        card({x, y, w, kRowH + 8});
        listRow(ui_, "timers/none", {x + 4, y + 4, w - 8, 56},
                {.icon = "timer", .text = "No timers running",
                 .supportingText = "A timer changes a setting for a while, then puts it back", .flags = kNoHover});
        y += kRowH + 8 + 16;
    } else {
        card({x, y, w, kRowH * float(st.timers.size()) + 8});
        float ry = y + 4;
        for (const auto &t : st.timers) {
            const PillSpec end{.text = "End now", .variant = PillVariant::Tonal, .compact = true, .zoomHover = true};
            const PillSpec keep{.text = "Keep", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            const PillSpec edit{.text = "", .icon = "edit", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            const float ew = pillWidth(ui_, end), kw = pillWidth(ui_, keep), dw = pillWidth(ui_, edit);
            const std::string sub = "Until " + t.endLabel + ", then " + t.restoreLabel + (t.scheduleId.empty() ? "" : " · scheduled");
            const Box slot = listRow(ui_, "timers/run/" + t.id, {x + 4, ry, w - 8, 56},
                                     {.icon = t.icon, .text = t.name + ": " + t.valueLabel, .supportingText = sub,
                                      .trailingWidth = ew + kw + dw + 12, .flags = kNoHover});
            const float cy = slot.cy() - pillHeight(end) / 2.f;
            float px = slot.x;
            pillButton(ui_, "timers/new/" + t.key, px, cy, edit);
            ui_.tip("timers/new/" + t.key, "Change the value or the end");
            px += dw + 6;
            pillButton(ui_, "timers/keep/" + t.id, px, cy, keep);
            ui_.tip("timers/keep/" + t.id, "End the timer and keep " + t.valueLabel);
            px += kw + 6;
            pillButton(ui_, "timers/end/" + t.id, px, cy, end);
            ui_.tip("timers/end/" + t.id, "End the timer and go back to " + t.restoreLabel);
            // How much of it has run.
            const int64_t now = int64_t(std::time(nullptr)) * 1000;
            const float frac = t.endMs > t.startMs ? std::clamp(float(now - t.startMs) / float(t.endMs - t.startMs), 0.f, 1.f) : 0.f;
            fill(ui_, {x + 60, ry + 52, (w - 76) * frac, 2}, 1, fade(p.primary, .6f));
            ry += kRowH;
        }
        y += kRowH * float(st.timers.size()) + 8 + 16;
    }

    // ── New timer / the editor ──
    section("new", timerSchedId_.empty() ? "New timer" : "Edit schedule", x, y, w);
    const TimerSetting *ed = timerKey_.empty() ? nullptr : st.setting(timerKey_);
    if (!ed) {
        card({x, y, w, kRowH * float(st.catalog.size()) + 8});
        float ry = y + 4;
        std::string lastCategory;
        for (const auto &s : st.catalog) {
            const TimerRun *run = st.timerFor(s.key);
            const PillSpec btn{.text = run ? "Until " + run->endLabel : "Timer", .icon = "schedule",
                               .variant = run ? PillVariant::Tonal : PillVariant::Outlined, .compact = true, .zoomHover = true};
            const float bw = pillWidth(ui_, btn);
            const std::string sub = s.category + " · " + (s.current ? "currently " + s.currentLabel : "not known right now");
            const Box slot = listRow(ui_, "timers/new/" + s.key, {x + 4, ry, w - 8, 56},
                                     {.icon = s.icon, .text = s.name, .supportingText = sub, .zoomHover = true, .trailingWidth = bw});
            pillButton(ui_, "timers/new/" + s.key, slot.x, slot.cy() - pillHeight(btn) / 2.f, btn);
            ry += kRowH;
        }
        y += kRowH * float(st.catalog.size()) + 8 + 16;
    } else {
        // Measure first (the card goes under it), then draw.
        const float inner = w - 32;
        std::vector<Segment> values;
        for (const auto &o : ed->options) values.push_back({std::to_string(o.value), o.label, "", ""});
        if (std::none_of(ed->options.begin(), ed->options.end(), [&](auto &o) { return o.value == timerValue_; }))
            values.push_back({std::to_string(timerValue_), ed->label(timerValue_), "", ""});
        std::vector<Segment> fors;
        for (const auto &[m, l] : timerRepeat_ ? kRepeatFor : kOnceFor) fors.push_back({std::to_string(m), l, "", ""});
        if (std::none_of(fors.begin(), fors.end(), [&](auto &s) { return s.value == std::to_string(timerForMin_); }))
            fors.push_back({std::to_string(timerForMin_), minutesLabel(timerForMin_), "", ""});
        const std::vector<Segment> modes = {{"once", "Once", "timer", ""}, {"repeat", "Repeat", "repeat", ""}};
        const std::vector<Segment> dayPresets = {{"127", "Every day", "", ""}, {"31", "Weekdays", "", ""}, {"96", "Weekends", "", ""}};

        // A dry run for the height (segments wrap on a narrow window).
        float h = 16 + 48 + 28 + 0;
        auto rowsOf = [&](const std::vector<Segment> &opts) {
            int rows = 1;
            std::vector<Segment> cur;
            for (const auto &o : opts) {
                cur.push_back(o);
                if (cur.size() > 1 && segmentedWidth(ui_, cur, 10.f) > inner) cur = {o}, ++rows;
            }
            return float(rows) * 44.f;
        };
        h += rowsOf(values) + 28;  // "Set to"
        h += 44 + 12;               // once / repeat
        if (timerRepeat_) h += 28 + 44 + 40 + 28 + 40;  // days (presets + chips), start
        h += 28 + rowsOf(fors);     // for
        h += 56;                    // the buttons
        card({x, y, w, h});

        float ey = y + 16;
        glyph(ui_, ed->icon, x + 32, ey + 20, 22, p.primary);
        label(ui_, ed->name, {x + 56, ey + 2, inner - 120, 22}, type::titleMedium, p.colorOnSurface);
        label(ui_, ed->description + (ed->current ? " · now " + ed->currentLabel : ""), {x + 56, ey + 24, inner - 40, 18},
              type::bodySmall, p.colorOnSurfaceVariant);
        const PillSpec close{.text = "", .icon = "close", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        pillButton(ui_, "timers/close", x + w - 16 - pillWidth(ui_, close), ey + 4, close);
        ey += 48 + 12;

        label(ui_, "Set to", {x + 16, ey, inner, 20}, type::labelLarge, p.colorOnSurfaceVariant);
        ey += 28;
        ey += wrappedSegments(ui_, "timers/value", x + 16, ey, inner, values, std::to_string(timerValue_));

        segmented(ui_, "timers/mode", x + 16, ey, modes, timerRepeat_ ? "repeat" : "once", true, 12.f);
        ey += 44 + 12;

        if (timerRepeat_) {
            label(ui_, "On", {x + 16, ey, inner, 20}, type::labelLarge, p.colorOnSurfaceVariant);
            ey += 28;
            const std::string preset = timerDays_ == 127 || timerDays_ == 31 || timerDays_ == 96 ? std::to_string(timerDays_) : "";
            segmented(ui_, "timers/days", x + 16, ey, dayPresets, preset, true, 12.f);
            ey += 44;
            static const char *const kDays[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
            float cx = x + 16;
            for (int d = 0; d < 7; ++d) {
                const ChipSpec c{.text = kDays[d], .checkable = true, .selected = (timerDays_ & (1 << d)) != 0, .zoomHover = true};
                cx += chip(ui_, "timers/day/" + std::to_string(d), cx, ey, c) + 6;
            }
            ey += 40;
            label(ui_, "Starting at", {x + 16, ey, inner, 20}, type::labelLarge, p.colorOnSurfaceVariant);
            ey += 28;
            float sx = x + 16;
            for (const auto &[delta, text] : std::vector<std::pair<int, const char *>>{{-60, "−1 h"}, {-15, "−15"}}) {
                const PillSpec b{.text = text, .variant = PillVariant::Outlined, .compact = true, .zoomHover = true};
                sx += pillButton(ui_, "timers/start/" + std::to_string(delta), sx, ey, b) + 6;
            }
            const float clockW = stillwater::timefmt::is12Hour() ? 92.f : 64.f;
            label(ui_, clock(timerStartMin_), {sx, ey, clockW, 32}, type::titleMedium.tnum(), p.colorOnSurface, Align::Center);
            sx += clockW + 6.f;
            for (const auto &[delta, text] : std::vector<std::pair<int, const char *>>{{15, "+15"}, {60, "+1 h"}}) {
                const PillSpec b{.text = text, .variant = PillVariant::Outlined, .compact = true, .zoomHover = true};
                sx += pillButton(ui_, "timers/start/" + std::to_string(delta), sx, ey, b) + 6;
            }
            ey += 40;
        }

        label(ui_, timerRepeat_ ? "For" : "For the next", {x + 16, ey, inner, 20}, type::labelLarge, p.colorOnSurfaceVariant);
        ey += 28;
        ey += wrappedSegments(ui_, "timers/for", x + 16, ey, inner, fors, std::to_string(timerForMin_));

        const TimerRun *run = st.timerFor(timerKey_);
        std::string goText = timerRepeat_ ? (timerSchedId_.empty() ? "Add schedule" : "Save schedule") : run ? "Update timer" : "Start timer";
        const PillSpec go{.text = goText, .icon = timerRepeat_ ? "repeat" : "play_arrow", .variant = PillVariant::Filled,
                          .compact = false, .zoomHover = true};
        const float gw = pillWidth(ui_, go);
        pillButton(ui_, "timers/go", x + w - 16 - gw, ey + 4, go);
        std::string hint;
        if (!timerRepeat_) hint = ed->label(timerValue_) + " now, " + (ed->current ? ed->currentLabel : "the current value") + " again after " + minutesLabel(timerForMin_);
        else hint = ed->label(timerValue_) + " " + clock(timerStartMin_) + " – " + clock(timerStartMin_ + timerForMin_);
        label(ui_, hint, {x + 16, ey + 14, w - 48 - gw, 20}, type::bodySmall, p.colorOnSurfaceVariant);
        y += h + 16;
    }

    // ── Schedules ──
    section("schedules", "Schedules", x, y, w);
    if (st.schedules.empty()) {
        card({x, y, w, kRowH + 8});
        listRow(ui_, "timers/nosched", {x + 4, y + 4, w - 8, 56},
                {.icon = "repeat", .text = "No schedules",
                 .supportingText = "Open a setting above and choose Repeat (dark mode every evening)", .flags = kNoHover});
        y += kRowH + 8 + 16;
        return;
    }
    card({x, y, w, kRowH * float(st.schedules.size()) + 8});
    float ry = y + 4;
    for (const auto &sc : st.schedules) {
        std::string state = !sc.enabled ? "paused" : sc.active ? "running now" : sc.skipped ? "skipping the next run" : sc.nextLabel;
        const PillSpec edit{.text = "", .icon = "edit", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        const PillSpec skip{.text = "", .icon = sc.skipped ? "redo" : "skip_next", .variant = PillVariant::Text, .compact = true,
                            .zoomHover = true, .enabled = sc.enabled};
        const PillSpec run{.text = "", .icon = "play_arrow", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        const PillSpec del{.text = "", .icon = "delete", .variant = PillVariant::Text, .destructive = true, .compact = true, .zoomHover = true};
        const float bw = pillWidth(ui_, edit) + pillWidth(ui_, skip) + pillWidth(ui_, run) + pillWidth(ui_, del) + 18 + 56;
        const Box slot = listRow(ui_, "timers/sched/row/" + sc.id, {x + 4, ry, w - 8, 56},
                                 {.icon = sc.icon, .text = sc.name + ": " + sc.valueLabel,
                                  .supportingText = sc.summary + " · " + state, .enabled = true, .trailingWidth = bw, .flags = kNoHover});
        const float cy = slot.cy() - 16.f;
        float px = slot.x;
        px += pillButton(ui_, "timers/sched/edit/" + sc.id, px, cy, edit) + 6;
        ui_.tip("timers/sched/edit/" + sc.id, "Edit");
        px += pillButton(ui_, "timers/sched/skip/" + sc.id, px, cy, skip) + 6;
        ui_.tip("timers/sched/skip/" + sc.id, sc.skipped ? "Don't skip the next run" : "Skip the next run");
        px += pillButton(ui_, "timers/sched/run/" + sc.id, px, cy, run) + 6;
        ui_.tip("timers/sched/run/" + sc.id, "Run now");
        px += pillButton(ui_, "timers/sched/del/" + sc.id, px, cy, del) + 6;
        ui_.tip("timers/sched/del/" + sc.id, "Delete");
        toggleSwitch(ui_, "timers/sched/toggle/" + sc.id, px + 2, slot.cy() - 14, sc.enabled, true, false);
        ry += kRowH;
    }
    y += kRowH * float(st.schedules.size()) + 8 + 16;
}

}  // namespace settings
