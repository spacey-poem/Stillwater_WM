// The calendar popout's right column: the settings timers (a port of the shell's
// calendar/TimersList, TimerPicker and TimerEditor) and, while a player exists,
// the media cards behind a tab. The timers are myshell-settingsd's: the plugin
// is its client (ipc/timers.cpp), and what is asked here goes there (timersAct).
// The editor has the shell's TimerEditor parsing and layout, without Repeat
// (schedules): the command palette's `timer` has those.
#include "shell_ui/popouts/calendar_popout.hpp"

#include "shell_ui/popouts/timer_rules.hpp"
#include "util/time_format.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/palette.hpp"

#include "include/core/SkCanvas.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <regex>

namespace stillwater::ui {

using namespace kit;

using namespace timerrules;

namespace {
constexpr float kMargin = 14.f, kHeaderH = 48.f, kGap = 12.f, kBodyTop = kHeaderH + 10.f;
constexpr float kMonthW = 310.f, kAgendaW = 310.f;
constexpr float kInnerW = kMonthW + kGap + kAgendaW;  // 632.f
constexpr float kW = kMargin + kInnerW + kMargin;    // 660.f
constexpr float kMonthH = 244.f;
constexpr float kTimerCardH = 64.f, kCardGap = 8.f, kRowH = 32.f;

std::string remaining(int64_t ms) {
    const int64_t mins = std::max<int64_t>(0, (ms + 59999) / 60000);
    if (mins < 60) return std::to_string(mins) + " min";
    const int64_t h = mins / 60, m = mins % 60;
    return m == 0 ? std::to_string(h) + " h" : std::to_string(h) + " h " + std::to_string(m) + " m";
}
std::string endText(int64_t ms) {
    std::time_t t = std::time_t(ms / 1000), n = std::time(nullptr);
    std::tm a{}, b{};
    stillwater::timefmt::localTimeOf(t, a);
    stillwater::timefmt::localTimeOf(n, b);
    const bool today = a.tm_yday == b.tm_yday && a.tm_year == b.tm_year;
    return today ? stillwater::timefmt::formatTime(ms) : stillwater::timefmt::formatWeekdayTime(ms);
}
std::string upper(std::string s) {
    for (char &c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

const TimerSetting *CalendarPopout::settingFor(const std::string &key) const {
    for (const TimerSetting &s : cfg_.settings)
        if (s.key == key) return &s;
    return nullptr;
}

const PopoutTimer *CalendarPopout::timerFor(const std::string &key) const {
    for (const PopoutTimer &t : cfg_.timers)
        if (t.key == key) return &t;
    return nullptr;
}

void CalendarPopout::editTimer(const std::string &key) {
    const TimerSetting *s = settingFor(key);
    if (!s) return;
    editKey_ = key;
    editScroll_ = 0;
    const int64_t now = epochMs();
    if (const PopoutTimer *t = timerFor(key)) {
        editId_ = t->id;
        editValue_ = t->value;
        const int64_t remainingMs = t->endMs - now;
        const int64_t mins = std::max<int64_t>(1, (remainingMs + 59999) / 60000);
        durH_ = int(std::min<int64_t>(mins / 60, 72)), durM_ = int(mins % 60);
        // Past what a clock time can name without a date: the duration; else the end.
        durationMode_ = remainingMs > 20 * 3600 * 1000LL;
        endEdit_.set(durationMode_ ? "" : hhmm(t->endMs), now);
    } else {
        editId_.clear();
        editValue_ = s->suggested;
        durH_ = 1, durM_ = 0;
        durationMode_ = false;
        endEdit_.set("", now);
    }
    durField_ = 0;
    fieldPresses_ = 0;
    mode_ = 2;
    retarget();
}

void CalendarPopout::openTimers(const std::string &key) {
    if (!open_) open();
    mode_ = 0;
    if (!key.empty()) editTimer(key);
    retarget();
    damageAll();
}

void CalendarPopout::backToList() {
    mode_ = 0;
    editKey_.clear(), editId_.clear();
    retarget();
}

// The end the editor asks for (epoch ms, -1 when it can't be read): the typed
// text, or the duration fields.
int64_t CalendarPopout::editEnd(int64_t now) const {
    if (durationMode_) {
        const int mins = durH_ * 60 + durM_;
        return mins > 0 ? now + int64_t(mins) * 60000 : -1;
    }
    return parseEnd(endEdit_.text, now);
}

void CalendarPopout::stepDuration(int field, int dir) {
    durField_ = field;
    if (field == 0) durH_ = std::clamp(durH_ + dir, 0, 72);
    else durM_ = std::clamp(durM_ + dir * 5, 0, 59);
}

// Switching to FOR carries the typed end over (TimerEditor.setDurationMode).
void CalendarPopout::setDurationMode(bool on) {
    if (on == durationMode_) return;
    const int64_t now = epochMs();
    if (on) {
        const int64_t end = editEnd(now);
        if (end > now + 30000) {
            const int64_t mins = std::max<int64_t>(1, (end - now + 30000) / 60000);
            durH_ = int(std::min<int64_t>(mins / 60, 72)), durM_ = int(mins % 60);
        }
    }
    durationMode_ = on;
    durField_ = 0;
}

void CalendarPopout::commitEdit() {
    const TimerSetting *s = settingFor(editKey_);
    const int64_t now = epochMs();
    const int64_t end = editEnd(now);
    const bool valid = end > now + 30000;
    const bool noop = editId_.empty() && s && s->current == editValue_;
    if (!s || !valid || noop) return;
    timerAction(editId_.empty() ? "start" : "update", (editId_.empty() ? editKey_ : editId_) + " " + std::to_string(editValue_) + " " + std::to_string(end));
    backToList();
}

// The keys the editor takes (TimerEditor's Keys): Enter commits; in UNTIL the text
// field has them (Down opens FOR); in FOR, Up/Down step the field and Left/Right pick it.
bool CalendarPopout::editKey(uint32_t sym, uint32_t mods) {
    constexpr uint32_t kReturn = 0xff0d, kKpEnter = 0xff8d, kUp = 0xff52, kDown = 0xff54, kLeftK = 0xff51, kRightK = 0xff53;
    if (sym == kReturn || sym == kKpEnter) {
        commitEdit();
        return true;
    }
    if (durationMode_) {
        if (sym == kUp || sym == kDown) {
            stepDuration(durField_, sym == kUp ? 1 : -1);
            return true;
        }
        if (sym == kLeftK || sym == kRightK) {
            durField_ = sym == kLeftK ? 0 : 1;
            return true;
        }
        return false;
    }
    if (sym == kDown) {
        setDurationMode(true);
        return true;
    }
    if (sym == kUp || sym == kLeftK || sym == kRightK) {
        endEdit_.key(sym, mods, host_.timeMs());
        return true;
    }
    return endEdit_.key(sym, mods, host_.timeMs());
}

float CalendarPopout::timerMaxScroll() const {
    const float timersY = kBodyTop + kMonthH + kGap;
    const float viewY = timersY + kRowH + 8.f;
    const float viewH = std::max(0.f, boxH_ - viewY - kMargin);
    if (cfg_.timers.empty()) return 0.f;
    const size_t n = cfg_.timers.size();
    const float totalH = float(n) * kTimerCardH + float(n > 0 ? n - 1 : 0) * kCardGap;
    return std::max(0.f, totalH - viewH);
}

float CalendarPopout::pickMaxScroll() const {
    const float viewY = kBodyTop + 36.f + 10.f;
    const float viewH = std::max(0.f, boxH_ - viewY - kMargin);
    const float innerH = std::max(0.f, viewH - 20.f);
    float total = 0.f;
    std::string cat;
    for (const TimerSetting &s : cfg_.settings) {
        if (s.category != cat) {
            cat = s.category;
            total += 24.f;
        }
        total += 56.f + 4.f;
    }
    return std::max(0.f, total - innerH);
}

float CalendarPopout::editMaxScroll() const {
    const float viewY = kBodyTop + 36.f + 10.f;
    const float viewH = std::max(0.f, boxH_ - viewY - kMargin);
    return std::max(0.f, editContentH_ - viewH);
}

void CalendarPopout::drawRunningTimers() {
    const Palette &P = ui_.pal();
    const int64_t now = epochMs();
    const float timersY = kBodyTop + kMonthH + kGap;

    glyph(ui_, "timer", kMargin + 10, timersY + kRowH / 2, 18, P.primary);
    text(ui_, cfg_.timers.empty() ? "Timers" : "Timers · " + std::to_string(cfg_.timers.size()),
         kMargin + 26, midBaseline(ui_, type::titleSmall, timersY, kRowH),
         type::titleSmall.bold(), P.colorOnSurface);

    PillSpec add;
    add.text = "Add timer";
    add.icon = "add";
    add.variant = PillVariant::Tonal;
    const float aw = pillWidth(ui_, add);
    pillButton(ui_, "add", kMargin + kInnerW - aw, timersY, add);

    const float viewY = timersY + kRowH + 8.f;
    const float viewH = std::max(0.f, boxH_ - viewY - kMargin);
    const Box view{kMargin, viewY, kInnerW, viewH};

    if (cfg_.timers.empty()) {
        const Box emptyCard{kMargin, viewY, kInnerW, 48.f};
        fill(ui_, emptyCard, cardRadius(), P.surfaceContainerLow);
        glyph(ui_, "more_time", emptyCard.x + 24, emptyCard.cy(), 20, P.colorOnSurfaceVariant);
        text(ui_, "No active timers · Click Add timer to start one", emptyCard.x + 44,
             midBaseline(ui_, type::bodyMedium, emptyCard.y, emptyCard.h),
             type::bodyMedium, P.colorOnSurfaceVariant);
        return;
    }
    const size_t n = cfg_.timers.size();
    const float totalH = float(n) * kTimerCardH + float(n > 0 ? n - 1 : 0) * kCardGap;
    timerScroll_ = std::clamp(timerScroll_, 0.f, std::max(0.f, totalH - viewH));
    ui_.hit("tlist", view, 0, kWheel);

    {
        Ui::Scope scroll(ui_, view, 0, -timerScroll_);
        for (size_t i = 0; i < cfg_.timers.size(); ++i) {
            const PopoutTimer &t = cfg_.timers[i];
            const float cy = view.y + float(i) * (kTimerCardH + kCardGap);
            if (cy + kTimerCardH < view.y + timerScroll_ || cy > view.bottom() + timerScroll_) continue;

            const std::string k = "t" + std::to_string(i) + "/";
            const Box c{view.x, cy, view.w, kTimerCardH};
            fill(ui_, c, cardRadius(), P.surfaceContainerLow);

            fill(ui_, {c.x + 12, c.cy() - 18, 36, 36}, 18, P.primaryContainer);
            glyph(ui_, t.icon.empty() ? "timer" : t.icon, c.x + 30, c.cy(), 20, P.colorOnPrimaryContainer);

            float rx = c.right() - 8;
            IconButtonSpec end;
            end.icon = "timer_off";
            end.size = 32;
            end.iconSize = 18;
            end.tip = "End now and restore " + t.restoreLabel;
            end.iconColor = ui_.over(k + "end") ? P.errorColor : P.colorOnSurfaceVariant;
            rx -= 32;
            iconButton(ui_, k + "end", rx, c.cy() - 16, end);

            IconButtonSpec edit;
            edit.icon = "edit";
            edit.size = 32;
            edit.iconSize = 18;
            edit.tip = "Edit";
            edit.iconColor = P.colorOnSurfaceVariant;
            rx -= 32 + 4;
            iconButton(ui_, k + "edit", rx, c.cy() - 16, edit);

            const std::string left = remaining(t.endMs - now);
            const Font lf = type::labelLarge.bold(700).px(13);
            rx -= 10 + textWidth(ui_, left, lf);
            text(ui_, left, rx, midBaseline(ui_, lf, c.cy() - 10, 20), lf, P.primary);

            const float tx = c.x + 58, tw = rx - 8 - tx;
            const Font t1{13, 700}, t2{11, 400};
            const float l1 = lineHeight(ui_, t1), l2 = lineHeight(ui_, t2), top = c.cy() - (l1 + 2 + l2) / 2;
            label(ui_, t.name + ": " + t.valueLabel, {tx, top, tw, l1}, t1, P.colorOnSurface);
            label(ui_, std::string(t.scheduleId.empty() ? "Until " : "Scheduled · until ") + endText(t.endMs) + ", then " + t.restoreLabel,
                  {tx, top + l1 + 2, tw, l2}, t2, P.colorOnSurfaceVariant);

            const Box bar{c.x + 58, c.bottom() - 6, c.w - 58 - 12, 3};
            fill(ui_, bar, 1.5f, P.surfaceVariant);
            const float span = float(std::max<int64_t>(1, t.endMs - t.startMs));
            const float p = clamp01(float(now - t.startMs) / span);
            fill(ui_, {bar.x, bar.y, bar.w * p, bar.h}, 1.5f, P.primary);
        }
    }

    if (totalH > view.h) {
        const float bh = std::max(24.f, view.h * view.h / totalH);
        const float by = view.y + (view.h - bh) * (timerScroll_ / (totalH - view.h));
        fill(ui_, {view.right() - 4, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
}

void CalendarPopout::drawTimerPick() {
    const Palette &P = ui_.pal();

    IconButtonSpec back;
    back.icon = "arrow_back";
    back.size = 32;
    iconButton(ui_, "back", kMargin, kBodyTop + 2, back);
    text(ui_, "Add a timer", kMargin + 40, midBaseline(ui_, type::titleMedium, kBodyTop, 36),
         type::titleMedium.bold(), P.colorOnSurface);

    const float viewY = kBodyTop + 36.f + 10.f;
    const float viewH = std::max(0.f, boxH_ - viewY - kMargin);
    const Box view{kMargin, viewY, kInnerW, viewH};
    fill(ui_, view, cardRadius(), P.surfaceContainerLow);

    const Box inner = view.inset(12, 10);
    float y = inner.y;
    struct Entry {
        bool head;
        size_t i;
        float y;
    };
    std::vector<Entry> es;
    std::string cat;
    for (size_t i = 0; i < cfg_.settings.size(); ++i) {
        if (cfg_.settings[i].category != cat) {
            cat = cfg_.settings[i].category;
            es.push_back({true, i, y});
            y += 24.f;
        }
        es.push_back({false, i, y});
        y += 56.f + 4.f;
    }
    const float total = y - inner.y;
    pickScroll_ = std::clamp(pickScroll_, 0.f, std::max(0.f, total - inner.h));
    ui_.hit("tpick", inner, 0, kWheel);

    {
        Ui::Scope scroll(ui_, inner, 0, -pickScroll_);
        for (const Entry &e : es) {
            if (e.y + 56.f < inner.y + pickScroll_ || e.y > inner.bottom() + pickScroll_) continue;
            const TimerSetting &s = cfg_.settings[e.i];
            if (e.head) {
                const Font f{10, 700};
                text(ui_, upper(s.category), inner.x + 6, e.y + 18, f, P.colorOnSurfaceVariant);
                continue;
            }
            ListRowSpec r;
            r.icon = s.icon;
            r.text = s.name;
            r.supportingText = s.description;
            r.trailingText = s.timerId.empty() ? "Now " + s.currentLabel : "Running";
            r.trailingIcon = "chevron_right";
            r.zoomHover = true;
            listRow(ui_, "tp:" + s.key, {inner.x, e.y, inner.w - 6, 56}, r);
        }
    }

    if (total > inner.h) {
        const float bh = std::max(24.f, inner.h * inner.h / total);
        const float by = inner.y + (inner.h - bh) * (pickScroll_ / (total - inner.h));
        fill(ui_, {view.right() - 5, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
}

void CalendarPopout::drawTimerEdit() {
    const Palette &P = ui_.pal();
    const TimerSetting *s = settingFor(editKey_);
    if (!s) return;

    IconButtonSpec back;
    back.icon = "arrow_back";
    back.size = 32;
    iconButton(ui_, "tcancel", kMargin, kBodyTop + 2, back);
    text(ui_, editId_.empty() ? "Set timer" : "Edit timer", kMargin + 40,
         midBaseline(ui_, type::titleMedium, kBodyTop, 36), type::titleMedium.bold(), P.colorOnSurface);

    const float viewY = kBodyTop + 36.f + 10.f;
    const float viewH = std::max(0.f, boxH_ - viewY - kMargin);
    const Box view{kMargin, viewY, kInnerW, viewH};
    fill(ui_, view, cardRadius(), P.surfaceContainerLow);

    const int64_t now = epochMs();
    const int64_t end = editEnd(now);
    const bool valid = end > now + 30000;
    const bool noop = editId_.empty() && s->current == editValue_;
    const bool canCommit = valid && !noop;
    const int mins = durH_ * 60 + durM_;

    const float scroll = std::clamp(editScroll_, 0.f, std::max(0.f, editContentH_ - view.h));
    editScroll_ = scroll;
    ui_.hit("tedit", view, 0, kWheel);

    Ui::Scope sc(ui_, view, 0, -scroll);
    const float x0 = view.x + 24, w = view.w - 48;
    float y = view.y + 16;

    fill(ui_, {x0, y, 40, 40}, elementRadius(40), P.primaryContainer);
    glyph(ui_, s->icon, x0 + 20, y + 20, 22, P.colorOnPrimaryContainer);
    {
        const std::string nowText = "Now " + s->currentLabel;
        const float chipW = textWidth(ui_, nowText, type::labelSmall) + 16;
        const Box chip{x0 + w - chipW, y + 8, chipW, 24};
        fill(ui_, chip, elementRadius(chip.h), P.surfaceContainerHighest);
        text(ui_, nowText, chip.cx(), midBaseline(ui_, type::labelSmall, chip.y, chip.h), type::labelSmall, P.colorOnSurfaceVariant, Align::Center);
        const float tw = w - 52 - chipW - 8;
        const float l1 = lineHeight(ui_, type::titleSmall), l2 = lineHeight(ui_, type::bodySmall);
        const float top = y + 20 - (l1 + l2 + 1) / 2;
        label(ui_, (editId_.empty() ? "Timer · " : "Edit timer · ") + s->name, {x0 + 52, top, tw, l1}, type::titleSmall.bold(), P.colorOnSurface);
        label(ui_, s->category + (s->description.empty() ? "" : " · " + s->description), {x0 + 52, top + l1 + 1, tw, l2}, type::bodySmall,
              P.colorOnSurfaceVariant);
    }
    y += 40 + 14;

    auto heading = [&](const char *t) {
        text(ui_, t, x0, y + 11, Font{10, 700}, P.colorOnSurfaceVariant);
        y += 20;
    };

    heading("CHANGE TO");
    {
        float cx = x0;
        for (const TimerOption &o : s->options) {
            ChipSpec c;
            c.text = o.label, c.checkable = true, c.selected = o.value == editValue_;
            const float cw = chipWidth(ui_, c);
            if (cx + cw > x0 + w && cx > x0) cx = x0, y += 32 + 8;
            chip(ui_, "tv:" + std::to_string(o.value), cx, y, c);
            cx += cw + 8;
        }
        y += 32 + 16;
    }

    heading(durationMode_ ? "FOR" : "UNTIL");
    const float fieldW = w - 40 - 12;
    if (!durationMode_) {
        const Box f{x0, y, fieldW, 40};
        ui_.hit("tfield", f, 10, kClick);
        rect(ui_, f, 10, P.surface, 2, P.primary);
        glyph(ui_, "schedule", f.x + 12 + 9, f.cy(), 18, P.colorOnSurfaceVariant);
        const Font tf{15, 400};
        const float tx = f.x + 12 + 18 + 8, right = f.right() - 12;
        const float base = midBaseline(ui_, tf, f.y, f.h);
        SkCanvas *c = ui_.canvas();
        c->save();
        c->clipRect(SkRect::MakeLTRB(tx - 1, f.y, right, f.bottom()));
        const std::string &typed = endEdit_.text;
        const float caretX = textWidth(ui_, typed.substr(0, std::min(endEdit_.cursor, typed.size())), tf);
        const float shift = std::max(0.f, caretX - (right - tx) + 2);
        if (typed.empty()) text(ui_, "18:00, 6pm, 45m… (empty = 1 hour)", tx, base, tf, P.colorOnSurfaceVariant);
        else text(ui_, typed, tx - shift, base, tf, P.colorOnSurface);
        if (((ui_.now() - endEdit_.edited) / 500) % 2 == 0) fill(ui_, {tx + caretX - shift, f.cy() - 8, 1, 16}, 0, P.colorOnSurface);
        c->restore();
    } else {
        auto stepper = [&](const char *id, const char *unit, int value, float sx) {
            IconButtonSpec b;
            b.size = 32, b.iconSize = 18, b.variant = Variant::Tonal, b.icon = "remove";
            iconButton(ui_, std::string(id) + "-", sx, y + 4, b);
            const std::string v = std::to_string(value) + " " + unit;
            const float vw = 56;
            text(ui_, v, sx + 32 + vw / 2, midBaseline(ui_, type::titleSmall, y + 4, 32), type::titleSmall.tnum(),
                 durField_ == (id[1] == 'h' ? 0 : 1) ? P.primary : P.colorOnSurface, Align::Center);
            b.icon = "add";
            iconButton(ui_, std::string(id) + "+", sx + 32 + vw, y + 4, b);
        };
        stepper("th", "h", durH_, x0);
        stepper("tm", "min", durM_, x0 + 160);
    }
    {
        IconButtonSpec tog;
        tog.size = 40, tog.iconSize = 22, tog.icon = durationMode_ ? "expand_less" : "expand_more";
        iconButton(ui_, "tmode", x0 + w - 40, y, tog);
    }
    y += 40 + 8;

    {
        static const struct { const char *label; int mins; } quick[] = {{"15 min", 15}, {"30 min", 30}, {"1 h", 60}, {"2 h", 120}, {"4 h", 240}, {"8 h", 480}};
        float cx = x0;
        for (const auto &q : quick) {
            ChipSpec c;
            c.text = q.label, c.checkable = true, c.selected = durationMode_ && mins == q.mins;
            const float cw = chipWidth(ui_, c);
            if (cx + cw > x0 + w && cx > x0) cx = x0, y += 32 + 8;
            chip(ui_, "tq:" + std::to_string(q.mins), cx, y, c);
            cx += cw + 8;
        }
        y += 32 + 14;
    }

    {
        const PopoutTimer *running = editId_.empty() ? nullptr : timerFor(editKey_);
        const std::string restore = running && !running->restoreLabel.empty() ? running->restoreLabel : s->currentLabel;
        std::string msg;
        if (!valid) msg = durationMode_ ? "Set a duration of at least a minute." : "Can't read that time. Try 18:00, 6pm, 1830, 45m or 1h30.";
        else if (noop) msg = s->name + " is already " + optionLabel(*s, editValue_) + ". Pick the value it should have for now.";
        else msg = s->name + ": " + optionLabel(*s, editValue_) + " until " + endPhrase(end) + " (" + spanText(end - now) + "), then back to " + restore;
        const Font f = type::bodySmall;
        const float iconW = 18 + 8;
        const std::vector<std::string> ls = wrap(ui_, msg, f, w - 24 - iconW, 3);
        const float lh = lineHeight(ui_, f);
        const float boxH = lh * float(ls.size()) + 18;
        const Box b{x0, y, w, boxH};
        const Rgba ink = canCommit ? P.colorOnSecondaryContainer : valid ? P.colorOnSurfaceVariant : P.errorColor;
        fill(ui_, b, elementRadius(b.h), canCommit ? P.secondaryContainer : P.surfaceContainer);
        glyph(ui_, canCommit ? "timer" : "info", x0 + 12 + 9, b.cy(), 18, ink);
        lines(ui_, ls, x0 + 12 + iconW, b.y + 9 + lh * 0.8f, lh, f, ink);
        y += boxH + 14;
    }

    {
        PillSpec go, cancel, endNow;
        go.text = editId_.empty() ? "Start timer" : "Save", go.icon = "timer", go.enabled = canCommit;
        cancel.text = "Cancel", cancel.variant = PillVariant::Outlined;
        endNow.text = "End now", endNow.icon = "timer_off", endNow.variant = PillVariant::Outlined, endNow.destructive = true;
        if (!editId_.empty()) {
            pillButton(ui_, "tend", x0, y, endNow);
            y += 32 + 10;
        }
        const float goW = pillWidth(ui_, go), cancelW = pillWidth(ui_, cancel);
        pillButton(ui_, "tcancel", x0 + w - goW - 8 - cancelW, y, cancel);
        pillButton(ui_, "tgo", x0 + w - goW, y, go);
        if (editId_.empty()) {
            const float hintW = w - goW - 8 - cancelW - 12;
            label(ui_, "Enter to start · Esc to cancel", {x0, y, hintW, 32}, type::labelSmall, P.colorOnSurfaceVariant);
        }
        y += 32 + 16;
    }
    editContentH_ = y - view.y;

    if (editContentH_ > view.h) {
        const float bh = std::max(24.f, view.h * view.h / editContentH_);
        const float by = view.y + (view.h - bh) * (editScroll_ / (editContentH_ - view.h));
        fill(ui_, {view.right() - 5, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
}

}  // namespace stillwater::ui
