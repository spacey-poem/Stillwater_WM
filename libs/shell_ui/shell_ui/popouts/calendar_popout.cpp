#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/base/hero.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "util/time_format.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <set>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
// CalendarPopout.qml's measures (logical px).
constexpr float kMargin = 14.f, kHeaderH = 48.f, kGap = 12.f, kBodyTop = kHeaderH + 10.f;
constexpr float kMonthW = 310.f, kAgendaW = 310.f;
constexpr float kInnerW = kMonthW + kGap + kAgendaW;  // 632.f
constexpr float kW = kMargin + kInnerW + kMargin;    // 660.f
constexpr float kMonthH = 244.f, kMonthPad = 12.f;
constexpr float kTimerCardH = 64.f, kCardGap = 8.f, kRowH = 32.f;
constexpr float kMinH = 240.f, kMaxH = 680.f;
constexpr float kAgendaPadX = 12.f, kAgendaPadBottom = 10.f;
constexpr uint32_t kEscape = 0xff1b, kLeft = 0xff51, kRight = 0xff53, kHome = 0xff50;

const char *const kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                               "July",    "August",   "September", "October", "November", "December"};
const char *const kDayAbbrev[] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
const char *const kWeekdayNames[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

int daysIn(int y, int m) {
    static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return d[m - 1] + (m == 2 && leap);
}
// 0 = Monday.
int weekdayMon(int y, int m, int d) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) --y;
    return ((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7 + 6) % 7;
}
std::tm localNow() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    stillwater::timefmt::localTimeOf(t, tm);
    return tm;
}
std::string clockNow() {
    return stillwater::timefmt::formatTimeNow();
}
// The local midnight of a (possibly overflowing) date, epoch ms.
int64_t dayStart(int y, int m, int d) {
    std::tm tm{};
    tm.tm_year = y - 1900, tm.tm_mon = m - 1, tm.tm_mday = d, tm.tm_isdst = -1;
    return int64_t(std::mktime(&tm)) * 1000;
}
std::tm localOf(int64_t ms) {
    std::time_t t = std::time_t(ms / 1000);
    std::tm tm{};
    stillwater::timefmt::localTimeOf(t, tm);
    return tm;
}
Rgba parseColor(const std::string &s, Rgba fallback) {
    if (s.size() != 7 || s[0] != '#') return fallback;
    auto h = [&](int at) { return float(std::strtol(s.substr(at, 2).c_str(), nullptr, 16)) / 255.f; };
    return {h(1), h(3), h(5), 1};
}
}  // namespace

CalendarPopout::CalendarPopout(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host) { today(); }

CalendarPopout::~CalendarPopout() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    if (tickTimer_) host_.timerCancel(tickTimer_);
    destroyNode();
}

void CalendarPopout::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
    heroSheet_.reset();
}

void CalendarPopout::dismiss() {
    open_ = false;
    boxH_ = 0.f;
    if (tickTimer_) host_.timerCancel(tickTimer_);
    tickTimer_ = 0;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    destroyNode();
}

std::string CalendarPopout::stash() const {
    std::ostringstream o;
    o << canvas_ << ' ' << (open_ ? 1 : 0);
    return o.str();
}

void CalendarPopout::adopt(std::string_view s) {
    std::istringstream in{std::string(s)};
    int wasOpen = 0;
    in >> canvas_ >> wasOpen;
    open_ = wasOpen != 0;
    placed_ = false;
    if (open_) landed_ = true, adoptedOpen_ = true;  // its reveal lives on in the core
}

float CalendarPopout::maxHeight() const {
    const float room = cfg_.screenHeight > 0 ? float(cfg_.screenHeight) - cfg_.top - 24.f : kMaxH;
    return std::max(kMinH, std::min(kMaxH, room));
}

float CalendarPopout::contentHeight() const {
    if (mode_ == 0) {
        float timersH = 0.f;
        if (cfg_.timers.empty()) {
            timersH = kRowH + 8.f + 48.f;
        } else {
            const size_t n = cfg_.timers.size();
            timersH = kRowH + 8.f + float(n) * kTimerCardH + float(n > 0 ? n - 1 : 0) * kCardGap;
        }
        return kBodyTop + kMonthH + kGap + timersH + kMargin;
    } else if (mode_ == 1) {
        float total = 0.f;
        std::string cat;
        for (const TimerSetting &s : cfg_.settings) {
            if (s.category != cat) {
                cat = s.category;
                total += 24.f;
            }
            total += 56.f + 4.f;
        }
        total = std::max(total, 60.f);
        return kBodyTop + 36.f + 10.f + total + 20.f + kMargin;
    } else {
        const float ch = editContentH_ > 0.f ? editContentH_ : 400.f;
        return kBodyTop + 36.f + 10.f + ch + 20.f + kMargin;
    }
}

float CalendarPopout::targetHeight() const {
    return std::clamp(contentHeight(), kMinH, maxHeight());
}

void CalendarPopout::retarget() {
    const float h = targetHeight();
    if (std::fabs(h - boxH_) < 0.5f) return;
    boxH_ = h;
    if (heroSheet_.live()) heroSheet_.setBoxHeight(boxH_);
    damageAll();
}

void CalendarPopout::today() {
    const std::tm tm = localNow();
    todayYear_ = viewYear_ = selYear_ = tm.tm_year + 1900;
    todayMonth_ = viewMonth_ = selMonth_ = tm.tm_mon + 1;
    todayDay_ = selDay_ = tm.tm_mday;
}

void CalendarPopout::moveMonth(int delta) {
    viewMonth_ += delta;
    while (viewMonth_ < 1) viewMonth_ += 12, --viewYear_;
    while (viewMonth_ > 12) viewMonth_ -= 12, ++viewYear_;
}

CalendarPopout::Geometry CalendarPopout::geometry() const {
    // Under the top bar: centred. Beside the islands, or off a side / bottom bar (frame::sheetPlace).
    const float boxH = boxH_ > 0.f ? boxH_ : targetHeight();
    const frame::SheetPlace pl = frame::sheetPlace(cfg_, kW, maxHeight(), (float(cfg_.screenWidth) - kW) / 2.f, boxH);
    Geometry g;
    g.w = kW, g.h = pl.h, g.x = pl.x, g.y = pl.y, g.off = pl.off;
    return g;
}

// ---- the agenda -----------------------------------------------------------------------

bool CalendarPopout::hasEvents(int y, int m, int d) const {
    const int64_t a = dayStart(y, m, d), b = dayStart(y, m, d + 1);
    for (const PopoutEvent &e : cfg_.events)
        if (e.startMs < b && (e.endMs > a || e.startMs >= a)) return true;
    return false;
}

CalendarPopout::AgendaList CalendarPopout::buildAgenda() const {
    AgendaList out;
    const int64_t today = dayStart(todayYear_, todayMonth_, todayDay_), tomorrow = dayStart(todayYear_, todayMonth_, todayDay_ + 1);
    float y = 0;
    auto add = [&](AgendaList::Row r, bool first, const std::string &section) {
        if (first) {
            AgendaList::Row s;
            s.section = true, s.text = section, s.y = y, s.h = 26;
            out.rows.push_back(s);
            y += 26;
        }
        r.y = y, r.h = 24;
        out.rows.push_back(r);
        y += 24 + 2;
    };
    for (int i = 0; i < 7; ++i) {
        const int64_t a = dayStart(selYear_, selMonth_, selDay_ + i), b = dayStart(selYear_, selMonth_, selDay_ + i + 1);
        std::string label;
        if (a == today) label = "Today";
        else if (a == tomorrow) label = "Tomorrow";
        else {
            const std::tm tm = localOf(a + 3600 * 1000 * 6);  // clear of a DST edge at midnight
            char buf[48];
            std::strftime(buf, sizeof buf, "%A %-d %b", &tm);
            label = buf;
        }
        bool any = false, first = true;
        for (const PopoutEvent &e : cfg_.events) {
            if (!(e.startMs < b && (e.endMs > a || e.startMs >= a))) continue;
            any = true;
            AgendaList::Row r;
            if (e.allDay) r.time = "All day";
            else r.time = stillwater::timefmt::formatTime(e.startMs);
            r.text = e.summary, r.color = e.color;
            add(r, first, label);
            first = false;
        }
        if (!any) {
            AgendaList::Row r;
            r.empty = true;
            add(r, true, label);
        }
    }
    out.height = std::max(0.f, y - 2);
    return out;
}

float CalendarPopout::cardRadius() const { return std::max(cfg_.radius - kMargin, 4.f); }

float CalendarPopout::elementRadius(float h) const { return kit::shapeRadius(cardRadius(), h); }

float CalendarPopout::agendaMaxScroll() const {
    const float viewH = kMonthH - 20.f;
    return std::max(0.f, buildAgenda().height - viewH);
}

// ---- opening, closing ----------------------------------------------------------------------

void CalendarPopout::open() {
    if (open_) return;
    open_ = true;
    landed_ = false;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    today();
    agendaScroll_ = timerScroll_ = pickScroll_ = editScroll_ = 0;
    backToList();
    act({"timer", "sync", 0, 0, {}});  // the shell pushes its timers again
    clockText_ = clockNow();
    ui_.reset();
    { const Geometry pg = geometry(); ui_.pointerMove(px_ - pg.x, py_ - pg.y - pg.off); }
    if (!tickTimer_) tickTimer_ = host_.timerStart(500, true);
    boxH_ = targetHeight();
    place();
    // Painted once at its final size; the core grows the box out of its button.
    const hero::Launch l = launch_;
    launch_ = {};
    heroSheet_.open(canvas_, heroSpec(), l);
}

void CalendarPopout::close() {
    if (!open_) return;
    open_ = false;
    ui_.pointerLeave();
    if (adoptedOpen_) {
        // Reloaded while open and not placed yet: take the core's reveal over, or drop it.
        adoptedOpen_ = false;
        if (!placed_) return dismiss();
        heroSheet_.adopt(canvas_, heroSpec());
    }
    heroSheet_.close();
    if (tickTimer_) host_.timerCancel(tickTimer_);
    tickTimer_ = 0;
    // The node goes when the core says the box is shut (settled()); this
    // is only the fallback.
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(uint32_t(cfg_.theme.curve("standard").firmDuration + 600), false);
    damageAll();
}

void CalendarPopout::update(const PopoutConfig &cfg) {
    const bool geomChanged = cfg.movedFrom(cfg_);
    const bool changed = !(cfg == cfg_);
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (themed && heroSheet_.live()) heroSheet_.setFill(heroSpec().fill);
    if (!open_ || !changed) return;
    retarget();
    if (geomChanged) placed_ = false;
    place();
}

void CalendarPopout::place() {
    if (!open_ && !canvas_) return;
    const Geometry g = geometry();
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    if (!placed_) {
        host_.nodeSet(canvas_, Node()
                                   .screen()
                                   .rect(int32_t(g.x), int32_t(g.y), int32_t(g.w), int32_t(g.h))
                                   .z(cfg_.z)
                                   .material(material_)
                                   .rim(true)  // the core's rim runs round the whole box, fillets too
                                   .shadow(true)  // the core casts it round the box as it grows
                                   .catchPointer(true)  // ...and takes the pointer only inside the box
                                   .instant()
                                   );
        texW_ = std::round(g.w * float(cfg_.scale));
        texH_ = std::round(g.h * float(cfg_.scale));
        host_.canvasSize(canvas_, int32_t(texW_), int32_t(texH_), false);
        placed_ = true;
        if (adoptedOpen_) heroSheet_.adopt(canvas_, heroSpec()), adoptedOpen_ = false;
        else if (open_ && heroSheet_.live()) heroSheet_.replace(canvas_, heroSpec());
    }
    damageAll();
}

// The sheet's two ends for the core's hero (protocols/hero.cpp's drop): it hangs from the bar
// in the bar's own colour; a sidebar's popout is a card of its own.
hero::Spec CalendarPopout::heroSpec() const {
    const Geometry g = geometry();
    return frame::sheetSpec(cfg_, {int32_t(g.x), int32_t(g.y), int32_t(g.w), int32_t(g.h)}, boxH_ > 0.f ? boxH_ : targetHeight());
}

ms_rect CalendarPopout::box() const {
    if (!open_ && !canvas_) return {};
    const Geometry g = geometry();
    return {int32_t(g.x), int32_t(g.y + g.off), int32_t(g.w), int32_t(std::ceil(boxH_))};
}

void CalendarPopout::setGlass(uint32_t material) {
    if (!cfg_.theme.glass && cfg_.sideRight < 0 && cfg_.sideLeft < 0) material = MS_MATERIAL_NONE;
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

// The core's box landed (open) or shut (closing).
bool CalendarPopout::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) {
        landed_ = true;
        heroSheet_.landed();
        damageAll();
    } else {
        if (closeTimer_) host_.timerCancel(closeTimer_);
        closeTimer_ = 0;
        destroyNode();
    }
    return true;
}

void CalendarPopout::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

bool CalendarPopout::animating(uint64_t now) const {
    (void)now;
    return ui_.moving();
}

bool CalendarPopout::timer(ms_handle t) {
    if (t && t == tickTimer_) {
        if (!open_ || !placed_) return true;
        bool repaint = false;
        const std::string clock = clockNow();
        if (clock != clockText_) clockText_ = clock, repaint = true;
        const std::tm tm = localNow();
        if (tm.tm_mday != todayDay_ || tm.tm_mon + 1 != todayMonth_) {
            todayYear_ = tm.tm_year + 1900, todayMonth_ = tm.tm_mon + 1, todayDay_ = tm.tm_mday;
            repaint = true;
        }
        // The editor's caret blinks while it types.
        if (mode_ == 2 && !durationMode_) repaint = true;
        if (repaint) damageAll();
        return true;
    }
    if (t && t == closeTimer_) {
        closeTimer_ = 0;
        if (!open_) destroyNode();
        return true;
    }
    return false;
}

// ---- input --------------------------------------------------------------------------------

bool CalendarPopout::contains(double x, double y) const {
    if (!open_) return false;
    const Geometry g = geometry();
    const float h = boxH_ > 0.f ? boxH_ : targetHeight();
    return x >= g.x && x < g.x + g.w && y >= g.y + g.off && y < g.y + g.off + h;
}

void CalendarPopout::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    { const Geometry pg = geometry(); ui_.pointerMove(x - pg.x, y - pg.y - pg.off); }
    if (ui_.takeDirty()) damageAll();
}

bool CalendarPopout::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const bool inside = contains(px_, py_);
    if (pressed) {
        if (!inside) {
            close();  // the press goes on to whoever is under it
            return false;
        }
        onEvent(ui_.press(button));
    } else {
        onEvent(ui_.release(button));
    }
    if (ui_.takeDirty()) damageAll();
    return inside;
}

bool CalendarPopout::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const double px = kit::scrollDelta(dy, v120y, source);
    const std::string id = ui_.under(kWheel | kDrag);
    if (id == "agenda") agendaScroll_ = std::clamp(agendaScroll_ + float(px), 0.f, agendaMaxScroll());
    else if (id == "tlist") timerScroll_ = std::clamp(timerScroll_ + float(px), 0.f, timerMaxScroll());
    else if (id == "tpick") pickScroll_ = std::clamp(pickScroll_ + float(px), 0.f, pickMaxScroll());
    else if (id == "tedit") editScroll_ = std::clamp(editScroll_ + float(px), 0.f, editMaxScroll());
    else return true;
    damageAll();
    return true;
}

bool CalendarPopout::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    if (sym == kEscape) {
        if (mode_ != 0) backToList(), retarget();
        else close();
        damageAll();
        return true;
    }
    // The editor takes the keys it edits (its typed end, the steppers) before the calendar does.
    if (mode_ == 2 && editKey(sym, mods)) {
        damageAll();
        return true;
    }
    if (sym == kLeft || sym == kRight) {
        moveMonth(sym == kLeft ? -1 : 1);
        damageAll();
        return true;
    }
    if (sym == kHome) {
        today();
        damageAll();
        return true;
    }
    return false;
}

void CalendarPopout::onEvent(const Event &e) {
    if (!e) return;
    if (e.kind != Event::Click) return;
    std::string rest;
    if (e.is("close")) {
        close();
    } else if (e.is("add")) {
        if (mode_ == 0) mode_ = 1, pickScroll_ = 0;
        else backToList();
        retarget();
    } else if (e.is("back")) {
        backToList();
        retarget();
    } else if (e.under("tp:", &rest)) {
        editTimer(rest);
        retarget();
    } else if (e.under("tv:", &rest)) {
        editValue_ = std::atoi(rest.c_str());
    } else if (e.under("tq:", &rest)) {
        const int m = std::atoi(rest.c_str());
        durH_ = m / 60, durM_ = m % 60;
        durationMode_ = true, durField_ = 0;
    } else if (e.is("th-") || e.is("th+")) {
        stepDuration(0, e.is("th+") ? 1 : -1);
    } else if (e.is("tm-") || e.is("tm+")) {
        stepDuration(1, e.is("tm+") ? 1 : -1);
    } else if (e.is("tmode")) {
        setDurationMode(!durationMode_);
    } else if (e.is("tfield")) {
        ++fieldPresses_;  // the typed end has the keys already (editKey)
    } else if (e.is("tgo")) {
        commitEdit();
        retarget();
    } else if (e.is("tcancel")) {
        backToList();
        retarget();
    } else if (e.is("tend")) {
        timerAction("cancel", editId_);
        backToList();
        retarget();
    } else if (e.under("t", &rest) && rest.find('/') != std::string::npos && std::isdigit(static_cast<unsigned char>(rest[0]))) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        const std::string part = rest.substr(rest.find('/') + 1);
        if (i < cfg_.timers.size()) {
            if (part == "edit") {
                editTimer(cfg_.timers[i].key);
                retarget();
            } else if (part == "end") {
                timerAction("cancel", cfg_.timers[i].id);
                retarget();
            }
        }
    } else if (e.is("prev") || e.is("next")) {
        moveMonth(e.is("prev") ? -1 : 1);
    } else if (e.is("today")) {
        today();
        agendaScroll_ = 0;
    } else if (e.under("day:", &rest)) {
        const int idx = std::atoi(rest.c_str());
        const int first = weekdayMon(viewYear_, viewMonth_, 1), n = daysIn(viewYear_, viewMonth_);
        int y = viewYear_, m = viewMonth_, d = idx - first + 1;
        if (d < 1) {
            if (--m < 1) m = 12, --y;
            d += daysIn(y, m);
        } else if (d > n) {
            d -= n;
            if (++m > 12) m = 1, ++y;
        }
        selYear_ = y, selMonth_ = m, selDay_ = d;
        viewYear_ = y, viewMonth_ = m;
        agendaScroll_ = 0;
    }
    damageAll();
}

// ---- drawing --------------------------------------------------------------------------------

void CalendarPopout::drawHeader(const Geometry &g) {
    const Palette &P = ui_.pal();
    // The time and date in place of a title (bar leftMargin 8 + row 10).
    const Font timeF{30, 600}, dayF{14, 700}, dateF{12, 400};
    text(ui_, clockText_, 18, midBaseline(ui_, timeF, 0, kHeaderH), timeF, P.colorOnSurface);
    const float tw = textWidth(ui_, clockText_, timeF);
    const std::tm tm = localNow();
    char date[48];
    std::strftime(date, sizeof date, "%-d %B %Y", &tm);
    // The day over the date, the pair centred on the header.
    const float l1 = lineHeight(ui_, dayF), l2 = lineHeight(ui_, dateF), top = (kHeaderH - l1 - l2) / 2;
    label(ui_, kWeekdayNames[tm.tm_wday], {18 + tw + 14, top, 200, l1}, dayF, P.colorOnSurface);
    label(ui_, date, {18 + tw + 14, top + l1, 200, l2}, dateF, P.colorOnSurfaceVariant);
    // Close (PopoutChrome: an IconButton, 32, shapeRadius).
    IconButtonSpec close;
    close.icon = "close";
    close.size = 32;
    close.radius = ui_.shapeRadius(32);
    iconButton(ui_, "close", g.w - 8 - 32, (kHeaderH - 32) / 2, close);
}

void CalendarPopout::drawMonth() {
    const Palette &P = ui_.pal();
    const Box mBox{kMargin, kBodyTop, kMonthW, kMonthH};
    fill(ui_, mBox, cardRadius(), P.surfaceContainerLow);
    const float mx = mBox.x, my = mBox.y;
    // The title row (28): the month, "Today", the chevrons.
    const float rowY = my + kMonthPad, rowR = mx + kMonthW - kMonthPad;
    const Font titleF{14, 700};
    text(ui_, std::string(kMonths[viewMonth_ - 1]) + " " + std::to_string(viewYear_), mx + kMonthPad + 4, midBaseline(ui_, titleF, rowY, 28),
         titleF, P.colorOnSurface);
    IconButtonSpec chev;
    chev.w = chev.h = 28;  // implicitWidth/Height 28 at the default size (icon 24)
    chev.icon = "chevron_right";
    iconButton(ui_, "next", rowR - 28, rowY, chev);
    chev.icon = "chevron_left";
    iconButton(ui_, "prev", rowR - 28 - 2 - 28, rowY, chev);
    if (viewMonth_ != todayMonth_ || viewYear_ != todayYear_ || selDay_ != todayDay_) {
        const Font f{11, 400};
        const float w = textWidth(ui_, "Today", f) + 16;
        const Box b{rowR - 28 - 2 - 28 - 2 - w, rowY + 2, w, 24};
        stroke(ui_, b, 12, 1, P.outlineVariant);
        Layer layer;
        layer.zoomHover = true;
        stateLayer(ui_, "today", b, elementRadius(b.h), P.colorOnSurface, layer);
        label(ui_, "Today", b, f, P.colorOnSurface, Align::Center);
    }
    // The weekday letters; Saturday and Sunday in the accent.
    const float cellW = (kMonthW - 2 * kMonthPad) / 7, cellH = (kMonthH - 2 * kMonthPad - 28 - 4 - 20 - 4) / 6;
    const float gx = mx + kMonthPad, gy = my + kMonthPad + 28 + 4 + 20 + 4, hy = my + kMonthPad + 28 + 4;
    const Font wkF{10, 700};
    for (int i = 0; i < 7; ++i)
        label(ui_, kDayAbbrev[i], {gx + i * cellW, hy, cellW, 20}, wkF, i >= 5 ? P.primary : P.colorOnSurfaceVariant, Align::Center);
    // The days.
    const int first = weekdayMon(viewYear_, viewMonth_, 1), n = daysIn(viewYear_, viewMonth_);
    int py = viewYear_, pm = viewMonth_ - 1;
    if (pm < 1) pm = 12, --py;
    const int prevN = daysIn(py, pm);
    const float d = std::min(cellW, cellH) - 4;
    for (int i = 0; i < 42; ++i) {
        int day = i - first + 1, yy = viewYear_, mm = viewMonth_;
        bool current = true;
        if (day < 1) day += prevN, current = false, mm = pm, yy = py;
        else if (day > n) day -= n, current = false, mm = viewMonth_ % 12 + 1, yy = viewYear_ + (viewMonth_ == 12);
        const Box b{gx + (i % 7) * cellW + (cellW - d) / 2, gy + (i / 7) * cellH + (cellH - d) / 2, d, d};
        const bool isToday = yy == todayYear_ && mm == todayMonth_ && day == todayDay_;
        const bool selected = yy == selYear_ && mm == selMonth_ && day == selDay_;
        if (selected) {
            // GradientSurface: brand start, mid, end along the diagonal.
            SkPaint p;
            p.setAntiAlias(true);
            const SkColor4f cols[3] = {sk(P.brandStart), sk(P.brandMid), sk(P.brandEnd)};
            const SkPoint pts[2] = {{b.x, b.y}, {b.right(), b.bottom()}};
            p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
            ui_.canvas()->drawRRect(SkRRect::MakeRectXY(b.sk(), d / 2, d / 2), p);
        } else if (isToday) {
            stroke(ui_, b, d / 2, 1.5f, P.primary);
        }
        Layer layer;
        layer.zoomHover = true;
        stateLayer(ui_, "day:" + std::to_string(i), b, d / 2, selected ? P.colorOnPrimaryContainer : P.colorOnSurface, layer);
        const Rgba ink = selected ? P.colorOnPrimaryContainer : current ? P.colorOnSurface : P.colorOnSurfaceVariant;
        label(ui_, std::to_string(day), b, Font{11, isToday || selected ? 700 : 400}, fade(ink, current ? 1.f : 0.4f), Align::Center);
        if (current && hasEvents(yy, mm, day)) circle(ui_, b.cx(), b.bottom() - 2 - 2, 2, selected ? P.colorOnPrimaryContainer : P.tertiary);
    }
}

void CalendarPopout::drawAgenda() {
    const Palette &P = ui_.pal();
    const Box aBox{kMargin + kMonthW + kGap, kBodyTop, kAgendaW, kMonthH};
    fill(ui_, aBox, cardRadius(), P.surfaceContainerLow);
    const Box view = aBox.inset(12, 10);
    const AgendaList list = buildAgenda();
    agendaScroll_ = std::clamp(agendaScroll_, 0.f, std::max(0.f, list.height - view.h));
    ui_.hit("agenda", view, 0, kWheel);
    {
        Ui::Scope scope(ui_, view, 0, -agendaScroll_);
        const Font secF{11, 700}, rowF{11, 400};
        for (const AgendaList::Row &r : list.rows) {
            const float y = view.y + r.y;
            if (y + r.h < view.y + agendaScroll_ || y > view.bottom() + agendaScroll_) continue;
            if (r.section) {
                text(ui_, r.text, view.x + 4, y + r.h - 4 - 2, secF, P.colorOnSurface);
            } else if (r.empty) {
                label(ui_, "No events", {view.x + 14, y, view.w - 14, r.h}, rowF, fade(P.colorOnSurfaceVariant, 0.8f));
            } else {
                fill(ui_, {view.x + 4, y + 4, 3, 16}, 2, parseColor(r.color, P.primary));
                const float timeW = stillwater::timefmt::is12Hour() ? 58.f : 44.f;
                label(ui_, r.time, {view.x + 4 + 3 + 8, y, timeW, r.h}, rowF, P.colorOnSurfaceVariant);
                const float x = view.x + 4 + 3 + 8 + timeW + 8;
                label(ui_, r.text, {x, y, view.right() - 4 - x, r.h}, rowF, P.colorOnSurface);
            }
        }
    }
    if (list.height > view.h) {  // the scroll bar (as needed)
        const float bh = std::max(24.f, view.h * view.h / list.height);
        const float by = view.y + (view.h - bh) * (agendaScroll_ / (list.height - view.h));
        fill(ui_, {view.right() - 4, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
    }
}

void CalendarPopout::draw(const Geometry &g) {
    drawHeader(g);
    if (mode_ == 0) {
        drawMonth();
        drawAgenda();
        drawRunningTimers();
    } else if (mode_ == 1) {
        drawTimerPick();
    } else if (mode_ == 2) {
        drawTimerEdit();
    }
}

void CalendarPopout::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const Geometry g = geometry();
    const uint64_t now = host_.timeMs();
    const float s = float(t.width) / g.w;
    // One pass over the damage (the whole canvas, as damageAll asks).
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    c->translate(0, g.off);  // over the bottom bar: at the canvas's bottom, where the box stands
    ui_.begin(c, gpu_, cfg_.theme, now, cfg_.radius, g.w, boxH_ > 0.f ? boxH_ : g.h);
    draw(g);
    ui_.end();
    c->restore();
    painting.done();
    // On its way (a wash, a fold, a drag): the next frame again. The grow is the core's.
    if (animating(now)) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
