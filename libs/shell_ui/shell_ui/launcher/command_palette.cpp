#include "shell_ui/launcher/command_palette.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/paint.hpp"
#include "shell_ui/popouts/timer_rules.hpp"
#include "util/time_format.hpp"
#include "ui/skia_gpu.hpp"
#include "util/utf8.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <utility>
#include <cctype>
#include <cmath>
#include <ctime>
#include <tuple>

namespace stillwater::ui {

using namespace kit;

namespace {
// PaletteBody.qml's measures (logical px).
constexpr float kMaxH = 480;      // maxListHeight: the card's limit
constexpr float kHeaderH = 52;    // Theme.popoutBarHeight
constexpr float kFieldH = 40;
constexpr float kSectionH = 26;
constexpr float kRowH = 52, kCompactH = 28, kCtxItemH = 34, kRowGap = 2;
constexpr float kCalcHeaderH = 60, kFormH = 34, kCalcHintH = 28;
constexpr uint32_t kBlinkMs = 500, kCloseMs = 700;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kKpEnter = 0xff8d, kUp = 0xff52, kDown = 0xff54, kTab = 0xff09,
                   kIsoLeftTab = 0xfe20, kBackSpace = 0xff08, kPgUp = 0xff55, kPgDn = 0xff56;

bool modifierKey(uint32_t sym) { return (sym >= 0xffe1 && sym <= 0xffee) || sym == 0xfe03 || sym == 0xff7f || sym == 0xfe11; }

// The timer card's (below).
constexpr uint32_t kDeleteK = 0xffff;
constexpr int kQuarter = 15;

int nextQuarterMin() {
    const std::time_t n = std::time(nullptr);
    std::tm a{};
    stillwater::timefmt::localTimeOf(n, a);
    const int m = a.tm_hour * 60 + a.tm_min;
    return ((m + kQuarter) / kQuarter * kQuarter) % 1440;
}

// A value named first in the box ("on 2h", "off until 18:00", "5 min 1h"): its length (with
// the space after it), the value in *value; 0 when it starts with none.
size_t valuePrefix(const TimerSetting *s, const std::string &text, int *value) {
    if (!s) return 0;
    std::string t;
    for (char c : text) t += char(std::tolower(static_cast<unsigned char>(c)));
    size_t best = 0;
    for (const TimerOption &o : s->options) {
        std::string l;
        for (char c : o.label) l += char(std::tolower(static_cast<unsigned char>(c)));
        if (l.empty() || l.size() <= best || t.compare(0, l.size(), l) != 0) continue;
        if (t.size() != l.size() && t[l.size()] != ' ') continue;
        best = l.size(), *value = o.value;
    }
    return best == 0 ? 0 : std::min(text.size(), best + 1);
}
// The function, media and hardware keys and Print go past it (the core's and the shell's).
bool systemKey(uint32_t sym) { return (sym >= 0xffbe && sym <= 0xffe0) || sym >= 0x1008ff00 || sym == 0xff61; }

std::string upper(const std::string &s) {
    std::string o = s;
    for (char &c : o)
        if (c >= 'a' && c <= 'z') c = char(c - 32);
    return o;
}
}  // namespace

CommandPalette::CommandPalette(const Host &host, Gpu &gpu, svc::PaletteController &ctl, svc::PaletteModel &model,
                               std::function<std::string(const std::string &)> iconPath)
    : host_(host), gpu_(gpu), ctl_(ctl), model_(model), iconPath_(std::move(iconPath)), heroSheet_(host) {}

CommandPalette::~CommandPalette() {
    for (ms_handle t : {closeTimer_, blinkTimer_, repeatTimer_, copiedTimer_})
        if (t) host_.timerCancel(t);
    destroyNode();
}

bool CommandPalette::framed() const { return cfg_.detached && cfg_.theme.glass && hero::cardAlpha(cfg_.theme) < 0.999f; }

// ---- opening, closing ---------------------------------------------------------------------

void CommandPalette::open() {
    if (open_) return;
    open_ = true;
    landed_ = false;
    timerMode_ = false;
    tScroll_ = 0;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = 0;
    // The data is already here (mirrored): the first frame has the results.
    ctl_.nowMs = int64_t(host_.timeMs());
    ctl_.opened();
    textRev_ = ~0ull;
    syncText();
    scroll_ = 0;
    shownCurrent_ = -2;
    ui_.reset();
    ui_.pointerMove(px_ - left(), py_ - cfg_.top);
    lastOver_.clear();
    if (!blinkTimer_) blinkTimer_ = host_.timerStart(kBlinkMs, true);
    layoutRows();
    boxH_ = contentHeight();
    place();
    const hero::Launch l = launch_;
    launch_ = {};
    heroSheet_.open(canvas_, heroSpec(), l);
    afterInput();
}

void CommandPalette::close() {
    if (!open_) return;
    open_ = false;
    repeatStop();
    ui_.pointerLeave();
    heroSheet_.close();
    for (ms_handle *t : {&blinkTimer_, &closeTimer_, &copiedTimer_}) {
        if (*t) host_.timerCancel(*t);
        *t = 0;
    }
    // The node goes when the core says the box is shut (settled()); this is the fallback.
    closeTimer_ = host_.timerStart(uint32_t(cfg_.theme.curve("standard").firmDuration + kCloseMs), false);
    damageAll();
}

void CommandPalette::dismiss() {
    open_ = false;
    repeatStop();
    for (ms_handle *t : {&blinkTimer_, &closeTimer_, &copiedTimer_}) {
        if (*t) host_.timerCancel(*t);
        *t = 0;
    }
    destroyNode();
}

void CommandPalette::update(const PaletteConfig &cfg) {
    const bool geom = cfg.screenWidth != cfg_.screenWidth || cfg.scale != cfg_.scale || cfg.z != cfg_.z || cfg.top != cfg_.top ||
                      cfg.detached != cfg_.detached || cfg.radius != cfg_.radius;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (themed && heroSheet_.live()) heroSheet_.setFill(heroSpec().fill);
    if (!open_) return;
    if (geom) placed_ = false;
    place();
}

void CommandPalette::place() {
    if (!open_ && !canvas_) return;
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    if (!placed_) {
        host_.nodeSet(canvas_, Node().screen().rect(int32_t(left()), int32_t(cfg_.top), int32_t(width()), int32_t(kMaxH)).z(cfg_.z)
                                   .material(material_).rim(true).shadow(true).catchPointer(true).instant());
        host_.canvasSize(canvas_, int32_t(std::round(width() * float(cfg_.scale))), int32_t(std::round(kMaxH * float(cfg_.scale))), false);
        placed_ = true;
        if (open_ && heroSheet_.live()) heroSheet_.replace(canvas_, heroSpec());
    }
    damageAll();
}

// A drop hangs from the bar in its colour; the sidebar's is a card of its own,
// grown from a strip at the screen's top edge.
hero::Spec CommandPalette::heroSpec() const {
    // Its own placement: a drop under the top bar, else a card at the screen's top edge grown
    // from a strip there (never off a side bar: it belongs at the top). The tint is the frame's.
    hero::Spec s;
    s.panel = {int32_t(left()), int32_t(cfg_.top), int32_t(width()), int32_t(kMaxH)};
    s.radius = cfg_.radius;
    s.strip = cfg_.detached ? 0.f : cfg_.top;
    s.boxH = boxH_;
    s.detached = cfg_.detached;
    s.origin = cfg_.detached ? ms_rect{int32_t(left()), 0, int32_t(width()), 1} : ms_rect{};
    frame::sheetTint(s, cfg_, framed() ? std::optional<Rgba>{} : Palette::from(cfg_.theme).windowBody);
    return s;
}

ms_rect CommandPalette::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(left()), int32_t(cfg_.top), int32_t(width()), int32_t(std::ceil(boxH_))};
}

void CommandPalette::setGlass(uint32_t material) {
    if (!cfg_.theme.glass && !cfg_.detached) material = MS_MATERIAL_NONE;
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

bool CommandPalette::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) {
        heroSheet_.landed();
        landed_ = true;
        damageAll();
    } else {
        if (closeTimer_) host_.timerCancel(closeTimer_);
        closeTimer_ = 0;
        destroyNode();
    }
    return true;
}

void CommandPalette::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
    heroSheet_.reset();
    // Once it is gone (PaletteBody's cleanup()): the next open starts afresh.
    if (!open_) ctl_.closed();
}

void CommandPalette::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

void CommandPalette::refresh() {
    if (!open_) return;
    syncText();
    layoutRows();
    retarget();
    damageAll();
}

bool CommandPalette::timer(ms_handle t) {
    if (!t) return false;
    if (t == blinkTimer_) {
        if (open_) damageAll();  // the caret
        return true;
    }
    if (t == copiedTimer_) {
        copiedTimer_ = 0;
        damageAll();
        return true;
    }
    if (t == closeTimer_) {
        closeTimer_ = 0;
        if (!open_) destroyNode();
        return true;
    }
    if (t == repeatTimer_) {
        if (!repeating_) {
            int32_t rate = 25, delay = 600;
            host_.keyRepeat(rate, delay);
            repeating_ = true;
            repeatTimer_ = host_.timerStart(uint32_t(std::max(1, 1000 / std::max(1, rate))), true);
        }
        kit::setKeyChar(repeatChar_);
        const bool did = open_ && handleKey(repeatSym_, repeatMods_);
        kit::setKeyChar(0);
        if (did) afterInput();
        else repeatStop();
        return true;
    }
    return false;
}

// ---- layout ------------------------------------------------------------------------------

float CommandPalette::chipsH() const { return ctl_.chips().size() > 1 && !ctl_.calcMode() ? 32.f + 8.f : 0.f; }

float CommandPalette::listTop() const { return kHeaderH + (framed() ? 4.f : 10.f) + chipsH(); }

float CommandPalette::calcHeight() const {
    const svc::CalcResult *shown = ctl_.calcShown();
    return shown ? kCalcHeaderH + float(shown->forms.size()) * kFormH + kCalcHintH + 6 : kCalcHeaderH;
}

void CommandPalette::layoutRows() {
    const auto &rows = model_.rows();
    geo_.resize(rows.size());
    float y = 0;
    const std::string *group = nullptr;
    for (size_t i = 0; i < rows.size(); ++i) {
        RowGeo &g = geo_[i];
        g.header = !group || *group != *rows[i].group ? kSectionH : 0.f;
        group = rows[i].group;
        g.rowH = rows[i].e->compact ? kCompactH : kRowH;
        g.h = g.rowH;
        if (int(i) == ctl_.contextRow()) g.h += float(ctl_.contextItems().size()) * kCtxItemH + 6;
        g.y = y + g.header;
        y = g.y + g.h + kRowGap;
    }
    rowsH_ = rows.empty() ? (ctl_.text().empty() && ctl_.levelDepth() == 0 ? 0.f : 56.f) : y - kRowGap;
}

// PaletteBody.listHeight: the header, the body's margins, the chips, the list and its box's padding.
float CommandPalette::contentHeight() {
    if (timerMode_) return std::min(kMaxH, kHeaderH + 10.f + tHeight_ + 12.f);
    const float content = ctl_.calcMode() ? calcHeight() : rowsH_;
    return std::min(kMaxH, kHeaderH + (framed() ? 14.f : 20.f) + chipsH() + content + 2 * pad());
}

void CommandPalette::retarget() {
    const float h = contentHeight();
    if (std::fabs(h - boxH_) < 0.5f) return;
    boxH_ = h;
    if (heroSheet_.live()) heroSheet_.setBoxHeight(boxH_);
}

void CommandPalette::syncText() {
    if (ctl_.textRevision() == textRev_) return;
    textRev_ = ctl_.textRevision();
    edit_.set(ctl_.text(), host_.timeMs());
}

// Keys and clicks may have changed the rows: lay out, resize the box, keep the
// selection in view, send what was decided.
void CommandPalette::afterInput() {
    syncText();
    layoutRows();
    retarget();
    ensureVisible();
    if (afterInput_) afterInput_();
    damageAll();
}

void CommandPalette::ensureVisible() {
    const int cur = ctl_.contextRow() >= 0 ? ctl_.contextRow() : ctl_.current();
    if (cur == shownCurrent_ && ctl_.contextRow() < 0) return;
    shownCurrent_ = cur;
    const float view = boxH_ - listTop() - 10.f - 2 * pad();
    if (cur < 0 || size_t(cur) >= geo_.size()) {
        scroll_ = 0;
        return;
    }
    const RowGeo &g = geo_[size_t(cur)];
    const float top = g.y - g.header, bottom = g.y + g.h;
    if (top < scroll_) scroll_ = top;
    else if (bottom > scroll_ + view) scroll_ = bottom - view;
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, rowsH_ - view));
}

// ---- input --------------------------------------------------------------------------------

bool CommandPalette::contains(double x, double y) const {
    return open_ && x >= left() && x < left() + width() && y >= cfg_.top && y < cfg_.top + boxH_;
}

void CommandPalette::pointerSelects() {
    if (Ui::touchOnly()) {
        lastOver_.clear();
        return;
    }
    const std::string over = ui_.over();
    if (over == lastOver_) return;
    lastOver_ = over;
    // Real pointer motion moves the selection (StateLayer.pointerMoved), rows sliding under a still one don't.
    if (over.rfind("row:", 0) == 0) ctl_.hoverRow(std::atoi(over.c_str() + 4));
    else if (over.rfind("ctx:", 0) == 0) ctl_.hoverContext(std::atoi(over.c_str() + 4));
    else if (over.rfind("form:", 0) == 0) ctl_.hoverForm(std::atoi(over.c_str() + 5));
}

void CommandPalette::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - left(), y - cfg_.top);
    pointerSelects();
    if (ui_.takeDirty()) damageAll();
}

bool CommandPalette::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const bool inside = contains(px_, py_);
    if (pressed) {
        // A press outside closes it and goes on to whatever is under it.
        if (!inside) {
            close();
            return false;
        }
        if (py_ - cfg_.top < kHeaderH) ++fieldPresses_;
        onEvent(ui_.press(button));
    } else {
        onEvent(ui_.release(button));
    }
    if (ui_.takeDirty()) damageAll();
    return inside;
}

void CommandPalette::onEvent(const Event &e) {
    if (!e || !open_ || e.kind != Event::Click) return;
    std::string rest;
    if (timerMode_) {
        if (e.under("tv:", &rest)) tValue_ = std::atoi(rest.c_str());
        else if (e.under("tq:", &rest)) {
            const int m = std::atoi(rest.c_str());
            endEdit_.set(m % 60 == 0 ? std::to_string(m / 60) + "h" : std::to_string(m) + "m", host_.timeMs());
            tDuration_ = false;
        }
        else if (e.is("th-") || e.is("th+")) tField_ = 0, tH_ = std::clamp(tH_ + (e.is("th+") ? 1 : -1), 0, 72);
        else if (e.is("tm-") || e.is("tm+")) tField_ = 1, tM_ = std::clamp(tM_ + (e.is("tm+") ? 5 : -5), 0, 59);
        else if (e.is("tmode")) timerSetDuration(!tDuration_);
        else if (e.is("tonce") || e.is("trep")) timerSetRepeat(e.is("trep"));
        else if (e.under("td:", &rest) || e.is("ts-") || e.is("ts+") || e.is("te-") || e.is("te+")) {
            // The chips and steppers take over a typed window (the box keeps only the value word).
            timerrules::Repeat w;
            if (timerWindow(w, nullptr)) tWin_ = w;
            int v = 0;
            endEdit_.set(endEdit_.text.substr(0, valuePrefix(timerSetting(), endEdit_.text, &v)), host_.timeMs());
            if (e.under("td:", &rest)) tWin_.days ^= 1 << std::clamp(std::atoi(rest.c_str()), 0, 6);
            else if (e.is("ts-") || e.is("ts+")) tWin_.startMin = (tWin_.startMin + (e.is("ts+") ? kQuarter : 1440 - kQuarter)) % 1440;
            else if (e.is("te-") || e.is("te+")) tWin_.endMin = (tWin_.endMin + (e.is("te+") ? kQuarter : 1440 - kQuarter)) % 1440;
        }
        else if (e.is("tgo")) timerCommit();
        else if (e.is("tcancel")) closeTimer();
        else if (e.is("tend") && !tId_.empty()) timerSend("cancel", tId_);
        else if (e.is("tkeep") && !tId_.empty()) timerSend("keep", tId_);
        else if (const PopoutSchedule *sc = timerSchedule()) {
            if (e.is("trun")) timerSend("schedule", "run " + sc->id);
            else if (e.is("tskip")) timerSend("schedule", "skip " + sc->id);
            else if (e.is("tpause")) timerSend("schedule", "enable " + sc->id + (sc->enabled ? " 0" : " 1"));
            else if (e.is("tdel")) timerSend("schedule", "remove " + sc->id);
        }
        damageAll();
        return;
    }
    const bool right = e.button == Ui::kRightButton;
    if (e.under("row:", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (right) ctl_.rightClickRow(i);
        else ctl_.clickRow(i);
    } else if (e.under("ctx:", &rest)) {
        ctl_.clickContext(std::atoi(rest.c_str()));
    } else if (e.under("chip:", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < ctl_.chips().size()) ctl_.clickChip(ctl_.chips()[i].title);
    } else if (e.under("form:", &rest)) {
        ctl_.clickForm(std::atoi(rest.c_str()));
        if (copiedTimer_) host_.timerCancel(copiedTimer_);
        copiedTimer_ = host_.timerStart(1450, false);
    } else {
        return;
    }
    afterInput();
}

bool CommandPalette::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const double d = kit::scrollDelta(dy, v120y, source);
    if (timerMode_) {
        // The hours and minutes step with the wheel over them (NumberField's WheelHandler);
        // elsewhere the card scrolls.
        const std::string over = ui_.over();
        if (over.rfind("th", 0) == 0 || over.rfind("tm", 0) == 0) {
            if (over[1] == 'h' || over[1] == 'm') {
                tField_ = over[1] == 'h' ? 0 : 1;
                tField_ == 0 ? tH_ = std::clamp(tH_ + (d < 0 ? 1 : -1), 0, 72) : tM_ = std::clamp(tM_ + (d < 0 ? 5 : -5), 0, 59);
                damageAll();
                return true;
            }
        }
        tScroll_ = std::clamp(tScroll_ + float(d), 0.f, std::max(0.f, tHeight_ + kHeaderH + 22 - boxH_));
        damageAll();
        return true;
    }
    const float view = boxH_ - listTop() - 10.f - 2 * pad();
    scroll_ = std::clamp(scroll_ + float(d), 0.f, std::max(0.f, rowsH_ - view));
    damageAll();
    return true;
}

bool CommandPalette::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    // Super (its tap closes the palette), Alt chords and the system keys go past.
    if (modifierKey(sym) || systemKey(sym) || (mods & (MS_MOD_LOGO | MS_MOD_ALT))) return false;
    repeatStop();
    const bool ctrl = mods & MS_MOD_CTRL;
    const bool once = sym == kEscape || sym == kReturn || sym == kKpEnter || sym == kTab || sym == kIsoLeftTab ||
                      (ctrl && (sym == 'c' || sym == 'C' || sym == 'v' || sym == 'V' || sym == 'a' || sym == 'A'));
    if (handleKey(sym, mods) && !once && open_) repeatStart(sym, mods);
    afterInput();
    // Every other key is the palette's while it's up (nothing types into the window under it).
    return true;
}

void CommandPalette::keyUp(uint32_t) { repeatStop(); }

// One key as typed; true when it did something (a held key repeats while it does).
bool CommandPalette::handleKey(uint32_t sym, uint32_t mods) {
    const uint64_t now = host_.timeMs();
    ctl_.nowMs = int64_t(now);
    const bool ctrl = mods & MS_MOD_CTRL;
    if (timerMode_) return timerKey(sym, mods);
    syncText();
    // Space on a setting under `timer` (timr › dark ␣) opens its card, as Enter does: the
    // box then takes the end ("2h", "18:00") and Enter starts it.
    if (sym == ' ' && !ctrl && !edit_.text.empty() && ctl_.contextRow() < 0 &&
        (!model_.scope().empty() || (model_.prefixScoped() && edit_.text.find(' ') != std::string::npos))) {
        const svc::PaletteRow *r = model_.row(ctl_.current());
        if (r && r->e->action.rfind("settimer:", 0) == 0) {
            ctl_.enter();
            return false;
        }
    }
    if (sym == kEscape) {
        ctl_.escape();
    } else if (sym == kReturn || sym == kKpEnter) {
        ctl_.enter();
        if (ctl_.calcMode()) {
            if (copiedTimer_) host_.timerCancel(copiedTimer_);
            copiedTimer_ = host_.timerStart(1450, false);
        }
    } else if (sym == kDown) {
        ctl_.down();
    } else if (sym == kUp) {
        ctl_.up();
    } else if (sym == kPgDn || sym == kPgUp) {
        for (int i = 0; i < 6; ++i) sym == kPgDn ? ctl_.down() : ctl_.up();
    } else if (sym == kTab && !(mods & MS_MOD_SHIFT)) {
        ctl_.tab();
    } else if (sym == kIsoLeftTab || sym == kTab) {
        ctl_.backtab();
    } else if (ctrl && (sym == 'c' || sym == 'C')) {
        if (!ctl_.copy() && edit_.all && copy_) copy_(edit_.text);
        if (ctl_.calcMode()) {
            if (copiedTimer_) host_.timerCancel(copiedTimer_);
            copiedTimer_ = host_.timerStart(1450, false);
        }
    } else if (ctrl && (sym == 'v' || sym == 'V')) {
        if (paste_) paste_();
    } else if (sym == kBackSpace && edit_.text.empty()) {
        return ctl_.backspaceOnEmpty();
    } else {
        const std::string before = edit_.text;
        if (!edit_.key(sym, mods, now)) return false;
        if (edit_.text != before) {
            ctl_.edited(edit_.text);
            // The controller may have taken it (a space that locked, descended or was swallowed).
            textRev_ = ~0ull;
            if (ctl_.text() == edit_.text) textRev_ = ctl_.textRevision();
        }
    }
    return true;
}

void CommandPalette::pasted(const std::string &text) {
    if (!open_ || text.empty()) return;
    std::string line;
    for (char c : text) line += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
    if (timerMode_) {
        if (!tDuration_) {
            endEdit_.insert(line, host_.timeMs());
            timerAfterEdit();
        }
        damageAll();
        return;
    }
    edit_.insert(line, host_.timeMs());
    ctl_.edited(edit_.text);
    textRev_ = ctl_.text() == edit_.text ? ctl_.textRevision() : ~0ull;
    afterInput();
}

void CommandPalette::repeatStart(uint32_t sym, uint32_t mods) {
    int32_t rate = 0, delay = 0;
    if (!host_.keyRepeat(rate, delay) || rate <= 0) return;  // a core that sends no key_up: no repeat
    repeatSym_ = sym, repeatMods_ = mods, repeatChar_ = kit::keyChar();
    repeating_ = false;
    repeatTimer_ = host_.timerStart(uint32_t(std::max(1, delay)), false);
}

void CommandPalette::repeatStop() {
    if (repeatTimer_) host_.timerCancel(repeatTimer_);
    repeatTimer_ = 0;
    repeating_ = false;
}

// ---- icons --------------------------------------------------------------------------------

// What a provider names: a theme icon or app id, image://appicon/<name>, a
// file:// URL or path, thumb:<path> (a picture, the Downloads' thumbnail).
// Decoded a few a frame and kept.
sk_sp<SkImage> CommandPalette::icon(const std::string &name) {
    if (name.empty() || name.rfind("symbol:", 0) == 0) return nullptr;
    auto it = icons_.find(name);
    if (it != icons_.end()) return it->second;
    if (iconBudget_ <= 0) return nullptr;  // the paint asks again
    --iconBudget_;
    sk_sp<SkImage> img;
    std::string key = name;
    static const std::string appicon = "image://appicon/";
    if (key.rfind(appicon, 0) == 0) key = key.substr(appicon.size());
    if (key.rfind("thumb:", 0) == 0) {
        img = loadArt("file://" + key.substr(6), 96);
    } else if (key.rfind("https://", 0) == 0 || key.rfind("http://", 0) == 0 || key.rfind("image://", 0) == 0 ||
               key.rfind("qrc:", 0) == 0) {
        img = nullptr;  // (posters over the network: not yet; the letter tile stands in)
    } else {
        if (key.rfind("file://", 0) == 0) key = key.substr(7);
        const std::string path = iconPath_ ? iconPath_(key) : std::string();
        const bool raster = path.size() > 4 && (path.compare(path.size() - 4, 4, ".jpg") == 0 || path.compare(path.size() - 5, 5, ".jpeg") == 0 ||
                                                path.compare(path.size() - 5, 5, ".webp") == 0);
        if (raster) {
            img = loadArt("file://" + path, 96);
        } else if (!path.empty()) {
            constexpr int kPx = 96;
            SkBitmap bm;
            bm.allocPixels(SkImageInfo::Make(kPx, kPx, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
            if (host_.iconRgba(path, kPx, static_cast<uint8_t *>(bm.getPixels()))) img = bm.asImage();
            else if (!iconFailed_) iconFailed_ = true, host_.debug("palette: the core could not rasterize " + path);
        }
    }
    icons_[name] = img;
    return img;
}

// ---- drawing ------------------------------------------------------------------------------

// A line with the letters the query matched in the accent and heavier.
void CommandPalette::drawMatched(const std::string &s, const std::u32string &fold, float x, float baseline, float maxW, Font f, Rgba color,
                                 Rgba hot) {
    const std::string shown = elided(ui_, s, f, maxW);
    std::vector<int> at;
    const std::string query = ctl_.calcMode() ? std::string() : ctl_.text();
    if (!query.empty()) {
        // The level's text (a typed prefix's word is the module, not part of the match).
        std::string q = query;
        if (ctl_.levelDepth() == 0 && model_.prefixScoped()) {
            const size_t sp = q.find(' ');
            q = sp == std::string::npos ? std::string() : q.substr(sp + 1);
        }
        while (!q.empty() && q.front() == ' ') q.erase(q.begin());
        while (!q.empty() && q.back() == ' ') q.pop_back();
        if (!q.empty()) at = svc::fuzzyPositions(utf8::fold(q), fold);
    }
    if (at.empty()) {
        text(ui_, shown, x, baseline, f, color);
        return;
    }
    // Runs of plain and matched code points, over what's shown (the ellipsis plain).
    const std::u32string cps = utf8::decode(shown);
    const bool cut = shown != s;
    const size_t limit = cut && !cps.empty() ? cps.size() - 1 : cps.size();
    size_t k = 0;
    float pen = x;
    std::string run;
    bool runHot = false;
    const Font hf = f.bold(std::max(f.weight, 700));
    auto flush = [&] {
        if (run.empty()) return;
        text(ui_, run, pen, baseline, runHot ? hf : f, runHot ? hot : color);
        pen += textWidth(ui_, run, runHot ? hf : f);
        run.clear();
    };
    for (size_t i = 0; i < cps.size(); ++i) {
        while (k < at.size() && size_t(at[k]) < i) ++k;
        const bool h = i < limit && k < at.size() && size_t(at[k]) == i;
        if (h != runHot) flush(), runHot = h;
        utf8::append(run, cps[i]);
    }
    flush();
}

void CommandPalette::drawKeycap(const std::string &lbl, const std::string &ic, float right, float cy, bool filled, float opacity) {
    if (opacity <= 0.01f) return;
    const Palette &P = ui_.pal();
    const Font f{11, 400};
    const float w = textWidth(ui_, lbl, f) + 14 + (ic.empty() ? 0 : 18);
    const Box b{right - w, cy - 11, w, 22};
    const Rgba ink = fade(filled ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant, opacity);
    rect(ui_, b, 6, filled ? fade(P.secondaryContainer, opacity) : transparent(), filled ? 0.f : 1.f, fade(P.outlineVariant, opacity));
    float x = b.x + 7;
    if (!ic.empty()) glyph(ui_, ic, x + 7, cy, 14, ink), x += 18;
    text(ui_, lbl, x, midBaseline(ui_, f, b.y, b.h), f, ink);
}

void CommandPalette::drawHeader() {
    const Palette &P = ui_.pal();
    const float W = width();
    const Box f{12, (kHeaderH - kFieldH) / 2, W - 24, kFieldH};
    const float r = framed() ? islandRadius() : ui_.shapeRadius(kFieldH);
    rect(ui_, f, r, P.dark ? P.surfaceContainerLow : P.surfaceContainerLowest, 2.f, P.primary);
    float x = f.x + 12;
    glyph(ui_, "search", x + 9, f.cy(), 18, P.colorOnSurfaceVariant);
    x += 18 + 10;
    // Committed levels: Settings › Dark mode (and the setting whose timer is being set).
    std::vector<std::string> path = model_.treePath();
    const TimerSetting *ts = timerMode_ ? timerSetting() : nullptr;
    if (ts) path.push_back(ts->name);
    const LineEdit &ed = ts ? endEdit_ : edit_;
    const Font cf{12, 700};
    for (size_t i = 0; i < path.size(); ++i) {
        if (i > 0) {
            text(ui_, "›", x, midBaseline(ui_, Font{14, 400}, f.y, f.h), Font{14, 400}, P.colorOnSurfaceVariant);
            x += textWidth(ui_, "›", Font{14, 400}) + 4;
        }
        const float cw = std::min(textWidth(ui_, path[i], cf) + 16, 160.f);
        const Box chipBox{x, f.cy() - 12, cw, 24};
        fill(ui_, chipBox, ui_.shapeRadius(24), P.secondaryContainer);
        label(ui_, path[i], chipBox.inset(8, 0), cf, P.colorOnSecondaryContainer, Align::Center);
        x += cw + 4;
    }
    if (!path.empty()) x += 6;
    // What's typed at this level, the caret blinking from the last edit.
    const Font tf{15, 400};
    const float right = f.right() - 12;
    const float base = midBaseline(ui_, tf, f.y, f.h);
    SkCanvas *c = ui_.canvas();
    c->save();
    c->clipRect(SkRect::MakeLTRB(x - 1, f.y, right, f.bottom()));
    const size_t cur = std::min(ed.cursor, ed.text.size());
    const float caretX = textWidth(ui_, ed.text.substr(0, cur), tf);
    const float shift = std::max(0.f, caretX - (right - x) + 2);
    if (ed.text.empty()) {
        text(ui_, ts ? std::string(tRepeat_ ? "weekdays 9-17, daily 22:00-7:00… Enter: save" : "2h, 45m, 18:00, weekdays 9-17… Tab: value")
                       : ctl_.placeholder(), x, base, tf, P.colorOnSurfaceVariant);
    } else {
        if (ed.all) fill(ui_, {x - shift, f.cy() - 10, textWidth(ui_, ed.text, tf), 20}, 2, fade(P.primary, 0.3f));
        text(ui_, ed.text, x - shift, base, tf, P.colorOnSurface);
    }
    if (((ui_.now() - ed.edited) / kBlinkMs) % 2 == 0) fill(ui_, {x + caretX - shift, f.cy() - 9, 1.5f, 18}, 0, P.colorOnSurface);
    c->restore();
}

void CommandPalette::drawChips() {
    if (chipsH() <= 0) return;
    const float y = kHeaderH + (framed() ? 4.f : 10.f);
    Ui::Scope clip(ui_, {10, y, width() - 20, 32});
    float x = 10;
    for (size_t i = 0; i < ctl_.chips().size(); ++i) {
        const svc::PaletteChip &chip = ctl_.chips()[i];
        ChipSpec s;
        s.text = chip.title + " · " + std::to_string(chip.count);
        s.checkable = true;
        s.zoomHover = true;
        s.selected = ctl_.activeChip() == chip.title;
        x += kit::chip(ui_, "chip:" + std::to_string(i), x, y, s) + 6;
        if (x > width()) break;
    }
}

void CommandPalette::drawRow(int i, const RowGeo &g, float x, float w) {
    const Palette &P = ui_.pal();
    const svc::PaletteRow &row = model_.rows()[size_t(i)];
    const svc::PaletteEntry &e = *row.e;
    const bool expanded = ctl_.contextRow() == i;
    const bool dim = ctl_.contextRow() >= 0 && !expanded;
    const float o = ui_.ease("dim:" + std::to_string(i), dim ? 0.35f : 1.f, "fade");
    const float rr = rowRadius();
    // The section title above.
    if (g.header > 0) text(ui_, upper(*row.group), x + 10, g.y - 8, Font{11, 700}, fade(P.colorOnSurfaceVariant, o));
    const Box b{x, g.y, w, g.h};
    if (expanded) fill(ui_, b, rr + 4, P.dark ? P.surfaceContainerHighest : P.surfaceContainerLowest);
    // The header: the selection's wash, and a hover that grows in from 75 % of the row.
    // Under the pointer the hover is the one effect (the selection's wash waits for it to leave).
    const std::string rid = "row:" + std::to_string(i);
    Layer layer;
    layer.selected = i == ctl_.current() && !expanded && !ui_.hovered(rid);
    layer.zoomHover = true;
    layer.flags = kClick | kRightClick;
    stateLayer(ui_, rid, {x, g.y, w, g.rowH}, rr, P.colorOnSurface, layer);

    float tx = x + 10;
    const float cy = g.y + g.rowH / 2;
    if (!e.compact) {
        const Box ib{tx, cy - 16, 32, 32};
        if (e.icon.rfind("symbol:", 0) == 0) {
            fill(ui_, ib, 10, fade(P.primaryContainer, o));
            glyph(ui_, e.icon.substr(7), ib.cx(), ib.cy(), 18, fade(P.colorOnPrimaryContainer, o));
        } else if (sk_sp<SkImage> img = icon(e.icon)) {
            // Fit, keeping its aspect (posters are 2:3).
            const float k = std::min(32.f / float(img->width()), 32.f / float(img->height()));
            const float iw = float(img->width()) * k, ih = float(img->height()) * k;
            SkPaint paint;
            paint.setAlphaf(o);
            ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(ib.cx() - iw / 2, ib.cy() - ih / 2, iw, ih),
                                        SkSamplingOptions(SkCubicResampler::Mitchell()), &paint);
        } else {
            // Until it's decoded (or with none): the first letter on a tile.
            fill(ui_, ib, 10, fade(P.surfaceContainerHighest, o));
            const std::u32string t = utf8::decode(e.text);
            std::string first;
            if (!t.empty()) utf8::append(first, utf8::lower(t[0]) == t[0] && t[0] < 0x80 ? char32_t(std::toupper(int(t[0]))) : t[0]);
            label(ui_, first, ib, Font{15, 600}, fade(P.colorOnSurfaceVariant, o), Align::Center);
        }
        tx += 32 + 12;
    }
    float right = x + w - 8;
    if (row.hasChildren()) {
        glyph(ui_, "chevron_right", right - 9, cy, 18, fade(P.colorOnSurfaceVariant, o));
        right -= 18 + 12;
    }
    // The Tab keycap on the selected row with a menu; its room is kept on every such row.
    if (row.hasContext() && ctl_.showsTabHint()) {
        const float shown = ui_.ease("cap:" + std::to_string(i), i == ctl_.current() ? 1.f : 0.f, "fade");
        drawKeycap("Tab", "", right, cy, expanded, shown * o);
        right -= textWidth(ui_, "Tab", Font{11, 400}) + 14 + 12;
    }
    const float tw = right - tx;
    const Font title = e.compact ? Font{13, 400} : Font{14, 600};
    const Rgba ink = fade(P.colorOnSurface, o), muted = fade(P.colorOnSurfaceVariant, o), hot = fade(P.primary, o);
    const std::string &t = e.text.empty() ? std::string("Unknown") : e.text;
    if (e.compact || e.desc.empty()) {
        drawMatched(t, e.foldText, tx, midBaseline(ui_, title, g.y, g.rowH), tw, title, ink, hot);
    } else {
        const float lh = lineHeight(ui_, title) + lineHeight(ui_, Font{12, 400});
        const float top = cy - lh / 2;
        drawMatched(t, e.foldText, tx, midBaseline(ui_, title, top, lineHeight(ui_, title)), tw, title, ink, hot);
        drawMatched(e.desc, row.descOnly ? e.foldDesc : std::u32string(), tx,
                    midBaseline(ui_, Font{12, 400}, top + lineHeight(ui_, title), lineHeight(ui_, Font{12, 400})), tw, Font{12, 400}, muted,
                    fade(P.primary, o));
    }

    // The menu, unfolded under the header.
    if (!expanded) return;
    const auto &items = ctl_.contextItems();
    for (size_t k = 0; k < items.size(); ++k) {
        const svc::PaletteEntry &it = items[k];
        const bool act = svc::PaletteController::actionable(it);
        const Box ib{x + 6, g.y + g.rowH + float(k) * kCtxItemH, w - 12, kCtxItemH};
        Layer l;
        l.enabled = act;
        l.selected = ctl_.contextIndex() == int(k) && !ui_.hovered("ctx:" + std::to_string(k));
        l.zoomHover = true;
        stateLayer(ui_, "ctx:" + std::to_string(k), ib, radiusSm, P.colorOnSurface, l);
        // Aligned with the title above (10 + 32 + 12, less the 6 inset).
        float ix = ib.x + 48;
        if (!it.icon.empty()) glyph(ui_, it.icon, ix + 8, ib.cy(), 16, P.colorOnSurfaceVariant);
        ix += 16 + 8;
        const Font f = act ? Font{13, 400} : Font{12, 400};
        label(ui_, it.text, {ix, ib.y, ib.right() - 8 - ix, ib.h}, f, act ? P.colorOnSurface : P.colorOnSurfaceVariant);
    }
}

void CommandPalette::drawCalc(float x, float y, float w) {
    const Palette &P = ui_.pal();
    const svc::CalcResult &r = ctl_.calcResult();
    const svc::CalcResult *shown = ctl_.calcShown();
    const bool stale = ctl_.calcStale();
    const bool error = !r.error.empty() && !r.incomplete;
    const bool copied = ctl_.copiedUntil() > int64_t(ui_.now());
    const float rr = rowRadius();
    const float h = calcHeight();
    if (shown) fill(ui_, {x, y, w, h}, rr + 4, P.dark ? P.surfaceContainerHighest : P.surfaceContainerLowest);
    const float cy = y + kCalcHeaderH / 2;
    const Box ib{x + 10, cy - 16, 32, 32};
    fill(ui_, ib, 10, error ? P.errorContainer : P.primaryContainer);
    glyph(ui_, "calculate", ib.cx(), ib.cy(), 18, error ? P.colorOnErrorContainer : P.colorOnPrimaryContainer);
    const float tx = ib.right() + 12;
    float right = x + w - 8;
    if (shown) {
        const std::string cap = copied ? "Copied" : "Ctrl C";
        drawKeycap(cap, copied ? "check" : "", right, cy, copied, stale ? 0.4f : 1.f);
        right -= textWidth(ui_, cap, Font{11, 400}) + 14 + (copied ? 18 : 0) + 12;
    }
    // What it's the answer to (or what's wrong), above the answer.
    const std::string expr = ctl_.calcExpression();
    std::string trimmedExpr = expr;
    while (!trimmedExpr.empty() && trimmedExpr.back() == ' ') trimmedExpr.pop_back();
    while (!trimmedExpr.empty() && trimmedExpr.front() == ' ') trimmedExpr.erase(trimmedExpr.begin());
    const std::string what = trimmedExpr.empty() ? "Type a sum: 2^10, sqrt 2, 15% * 80, 0xff + 1, 5!"
                           : error              ? r.error
                                                : trimmedExpr + (r.incomplete ? " …" : " =");
    const Font small{12, 400};
    const Font big = shown ? Font{22, 700, true} : Font{14, 700};
    const float lh = lineHeight(ui_, small) + lineHeight(ui_, big);
    const float top = cy - lh / 2;
    label(ui_, what, {tx, top, right - tx, lineHeight(ui_, small)}, small, error ? P.errorColor : P.colorOnSurfaceVariant);
    const float o = ui_.ease("calc:stale", shown && stale ? 0.4f : 1.f, "fade");
    label(ui_, shown ? shown->forms[0].text : "Calculator", {tx, top + lineHeight(ui_, small), right - tx, lineHeight(ui_, big)}, big,
          fade(P.colorOnSurface, o));
    if (!shown) return;
    // The other forms; Up/Down picks, a click copies.
    for (size_t k = 0; k < shown->forms.size(); ++k) {
        const svc::CalcForm &f = shown->forms[k];
        const Box fb{x + 6, y + kCalcHeaderH + float(k) * kFormH, w - 12, kFormH};
        Layer l;
        l.enabled = !stale;
        l.selected = ctl_.formIndex() == int(k) && !ui_.hovered("form:" + std::to_string(k));
        l.zoomHover = true;
        stateLayer(ui_, "form:" + std::to_string(k), fb, radiusSm, P.colorOnSurface, l);
        const float fx = fb.x + 48;
        label(ui_, f.label, {fx, fb.y, 72, fb.h}, small, fade(P.colorOnSurfaceVariant, o));
        const float vx = fx + 72 + 8;
        const bool sel = ctl_.formIndex() == int(k) && !stale;
        label(ui_, f.text, {vx, fb.y, fb.right() - 10 - vx - (sel ? 22 : 0), fb.h}, Font{13, 400, true}, fade(P.colorOnSurface, o));
        if (sel) glyph(ui_, copied ? "check" : "content_copy", fb.right() - 10 - 7, fb.cy(), 14, P.colorOnSurfaceVariant);
    }
    const float hy = y + kCalcHeaderH + float(shown->forms.size()) * kFormH;
    // (Spelled out: the UI font has no arrows.)
    label(ui_, "Up/Down picks a form · Enter copies and closes · ans is the last copied answer", {x + 54, hy, w - 64, kCalcHintH},
          Font{11, 400}, P.colorOnSurfaceVariant);
}

void CommandPalette::drawList() {
    const Palette &P = ui_.pal();
    const float W = width();
    const float top = listTop();
    const float bottom = boxH_ - 10.f;
    const Box L{10, top, W - 20, std::max(0.f, bottom - top)};
    if (framed()) fill(ui_, L, islandRadius(), alpha(P.windowBody, 0.5f));
    const float p = pad();
    const Box inner = L.inset(p);
    if (ctl_.calcMode()) {
        Ui::Scope clip(ui_, inner);
        drawCalc(inner.x, inner.y, inner.w);
        return;
    }
    ui_.hit("list", L, 0, kWheel);
    if (model_.rows().empty()) {
        if (rowsH_ > 0) label(ui_, "No results found", inner, Font{14, 400}, P.colorOnSurfaceVariant, Align::Center);
        return;
    }
    // The scope only moves (and clips): the rows are placed in canvas px, the list's top added.
    Ui::Scope clip(ui_, inner, 0, -scroll_);
    // Only the rows in view.
    for (size_t i = 0; i < geo_.size(); ++i) {
        const RowGeo &g = geo_[i];
        if (g.y + g.h < scroll_ - 2) continue;
        if (g.y - g.header > scroll_ + inner.h + 2) break;
        RowGeo at = g;
        at.y += inner.y;
        drawRow(int(i), at, inner.x, inner.w);
    }
}

void CommandPalette::draw() {
    drawHeader();
    if (timerMode_) {
        drawTimer();
        return;
    }
    drawChips();
    drawList();
}

void CommandPalette::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    iconBudget_ = 4;
    SkCanvas *c = painting.canvas();
    const uint64_t now = host_.timeMs();
    const float s = float(t.width) / width();
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, now, cfg_.radius, width(), kMaxH);
    draw();
    ui_.end();
    c->restore();
    painting.done();
    // The card's height comes from what is in it: the box follows.
    if (timerMode_) retarget();
    // An ease on its way, or icons still to decode: the next frame again.
    if (ui_.moving() || iconBudget_ <= 0) host_.canvasDamage(canvas_);
}

// ---- the timer card -----------------------------------------------------------------------
// TimerEditor.qml: the setting, what to change it to, and either until when (Once) or a
// window that repeats on chosen days (Repeat: a schedule). The timers and schedules are
// myshell-settingsd's; the card sends its verbs. The rules (what a typed end or window
// means, how the summary says it) are shell_ui/popouts/timer_rules.cpp's, shared with the clock popout.
//
// Keyboard only, all of it: type an end ("2h", "18:00") or a window ("weekdays 9-17",
// "daily 22:00-7:00": Repeat turns on by itself); a value word first picks the value ("on
// 2h", "light daily 7-18"); Tab cycles the value; Ctrl+R Once/Repeat; Enter starts or
// saves. On a running timer: Ctrl+K keeps its value (the timer goes), Ctrl+Delete ends it
// now. On a schedule: Ctrl+N skips the next window, Ctrl+P pauses, Ctrl+Enter runs it now,
// Ctrl+Delete deletes it.


void CommandPalette::setTimers(const std::vector<TimerSetting> &settings, const std::vector<PopoutTimer> &timers,
                               const std::vector<PopoutSchedule> &schedules) {
    if (settings == settings_ && timers == timers_ && schedules == schedules_) return;
    settings_ = settings, timers_ = timers, schedules_ = schedules;
    if (timerMode_) {
        // The timer or the schedule being edited went (ended, deleted elsewhere): a new one then.
        if (!tId_.empty() && !timerRunning()) tId_.clear();
        if (!tSchedId_.empty() && !timerSchedule()) tSchedId_.clear();
        damageAll();
    }
}

const TimerSetting *CommandPalette::timerSetting() const {
    for (const TimerSetting &s : settings_)
        if (s.key == tKey_) return &s;
    return nullptr;
}

const PopoutTimer *CommandPalette::timerRunning() const {
    for (const PopoutTimer &t : timers_)
        if (t.key == tKey_ && (tId_.empty() || t.id == tId_)) return &t;
    return nullptr;
}

const PopoutSchedule *CommandPalette::timerSchedule() const {
    if (tSchedId_.empty()) return nullptr;
    for (const PopoutSchedule &s : schedules_)
        if (s.id == tSchedId_) return &s;
    return nullptr;
}

bool CommandPalette::openTimer(const std::string &key, bool repeat) {
    tKey_ = key;
    tId_.clear(), tSchedId_.clear();
    const TimerSetting *s = timerSetting();
    if (!s || !open_) return false;
    using namespace timerrules;
    const int64_t now = epochMs();
    const PopoutTimer *t = repeat ? nullptr : timerRunning();
    if (t) {
        // Editing the running one (TimerEditor.load).
        tId_ = t->id, tValue_ = t->value;
        const int64_t remaining = t->endMs - now;
        const int64_t mins = std::max<int64_t>(1, (remaining + 59999) / 60000);
        tH_ = int(std::min<int64_t>(mins / 60, 72)), tM_ = int(mins % 60);
        tDuration_ = remaining > 20 * 3600 * 1000LL;
        endEdit_.set(tDuration_ ? "" : hhmm(t->endMs), host_.timeMs());
    } else {
        tValue_ = s->suggested;
        // The other value than the one it has now: a two-way setting flips (dark mode on a
        // light desktop: on); otherwise the suggested one, or the first that differs.
        if (s->options.size() == 2) tValue_ = s->options[0].value == s->current ? s->options[1].value : s->options[0].value;
        else if (tValue_ == s->current)
            for (const TimerOption &o : s->options)
                if (o.value != s->current) {
                    tValue_ = o.value;
                    break;
                }
        tH_ = 1, tM_ = 0, tDuration_ = false;
        endEdit_.set("", host_.timeMs());
    }
    const int start = nextQuarterMin();
    tWin_ = {127, start, (start + 60) % 1440};
    tRepeat_ = repeat, tRepeatAuto_ = false;
    tField_ = 0, tScroll_ = 0;
    timerMode_ = true;
    retarget();
    damageAll();
    return true;
}

bool CommandPalette::openSchedule(const std::string &id) {
    const PopoutSchedule *sc = nullptr;
    for (const PopoutSchedule &s : schedules_)
        if (s.id == id) sc = &s;
    if (!sc || !openTimer(sc->key, true)) return false;
    tSchedId_ = sc->id;
    tValue_ = sc->value;
    tWin_ = {sc->days, sc->startMin, (sc->startMin + sc->durationMin) % 1440};
    damageAll();
    return true;
}

void CommandPalette::closeTimer() {
    timerMode_ = false;
    tScroll_ = 0;
    syncText();
    layoutRows();
    retarget();
    damageAll();
}


int64_t CommandPalette::timerEnd(int64_t now) const {
    if (tDuration_) {
        const int mins = tH_ * 60 + tM_;
        return mins > 0 ? now + int64_t(mins) * 60000 : -1;
    }
    int v = 0;
    return timerrules::parseEnd(endEdit_.text.substr(valuePrefix(timerSetting(), endEdit_.text, &v)), now);
}

// Repeat: a typed window wins; an empty box (or only a value word) keeps the chips' one.
bool CommandPalette::timerWindow(timerrules::Repeat &w, std::string *why) const {
    int v = 0;
    const std::string rest = endEdit_.text.substr(valuePrefix(timerSetting(), endEdit_.text, &v));
    if (rest.find_first_not_of(' ') == std::string::npos) {
        w = tWin_;
        if ((w.days & 127) == 0) {
            if (why) *why = "Pick at least one day.";
            return false;
        }
        return w.durationMin() > 0;
    }
    if (timerrules::parseRepeat(rest, w, why)) return true;
    if (why && why->empty()) *why = "Can't read \"" + rest + "\": try weekdays 9-17, daily 22:00-7:00 or sat sun 10-14";
    return false;
}

void CommandPalette::timerSetRepeat(bool on) {
    if (!tSchedId_.empty()) on = true;  // a schedule stays one
    if (on == tRepeat_) return;
    // What the box says carries over where it can: a typed window or end goes, the value word stays.
    int v = 0;
    const size_t pre = valuePrefix(timerSetting(), endEdit_.text, &v);
    if (on) {
        timerrules::Repeat w;
        if (timerrules::parseRepeat(endEdit_.text.substr(pre), w)) tWin_ = w;
    }
    endEdit_.set(endEdit_.text.substr(0, pre), host_.timeMs());
    tRepeat_ = on, tRepeatAuto_ = false, tDuration_ = false, tField_ = 0;
}

// After the box changed: a value word picks it; a window turns Repeat on, a plain end off
// again (when typing turned it on).
void CommandPalette::timerAfterEdit() {
    int v = 0;
    const size_t pre = valuePrefix(timerSetting(), endEdit_.text, &v);
    if (pre) tValue_ = v;
    const std::string rest = endEdit_.text.substr(pre);
    timerrules::Repeat w;
    if (timerrules::parseRepeat(rest, w)) {
        if (!tRepeat_) tRepeat_ = true, tRepeatAuto_ = true;
    } else if (tRepeatAuto_ && tSchedId_.empty() && timerrules::parseEnd(rest, timerrules::epochMs()) >= 0) {
        tRepeat_ = false, tRepeatAuto_ = false;
    }
}

// Switching to FOR carries the typed end over (TimerEditor.setDurationMode).
void CommandPalette::timerSetDuration(bool on) {
    if (on == tDuration_) return;
    const int64_t now = timerrules::epochMs();
    if (on) {
        const int64_t end = timerEnd(now);
        if (end > now + 30000) {
            const int64_t mins = std::max<int64_t>(1, (end - now + 30000) / 60000);
            tH_ = int(std::min<int64_t>(mins / 60, 72)), tM_ = int(mins % 60);
        }
    }
    tDuration_ = on, tField_ = 0;
}

void CommandPalette::timerSend(const std::string &verb, const std::string &args) {
    if (timerAct_) timerAct_(verb, args);
}

void CommandPalette::timerCommit() {
    const TimerSetting *s = timerSetting();
    if (!s) return;
    if (tRepeat_) {
        timerrules::Repeat w;
        if (!timerWindow(w, nullptr)) return;
        const std::string tail = std::to_string(tValue_) + " " + std::to_string(w.days & 127) + " " + std::to_string(w.startMin) +
                                 " " + std::to_string(w.durationMin());
        timerSend("schedule", tSchedId_.empty() ? "add " + tKey_ + " " + tail : "update " + tSchedId_ + " " + tail);
        return;
    }
    const int64_t now = timerrules::epochMs();
    const int64_t end = timerEnd(now);
    const bool valid = end > now + 30000;
    const bool noop = tId_.empty() && s->current == tValue_;
    if (!valid || noop) return;
    timerSend(tId_.empty() ? "start" : "update", (tId_.empty() ? tKey_ : tId_) + " " + std::to_string(tValue_) + " " + std::to_string(end));
}

// TimerEditor's keys: Enter starts, Esc goes back to the list; in UNTIL the text field
// has the rest (Down opens FOR); in FOR, Up/Down step the field and Left/Right pick it.
bool CommandPalette::timerKey(uint32_t sym, uint32_t mods) {
    constexpr uint32_t kLeftK = 0xff51, kRightK = 0xff53;
    const bool ctrl = mods & MS_MOD_CTRL;
    if (sym == kEscape) {
        closeTimer();
        return false;
    }
    if (ctrl) {
        // The card's commands (the buttons' keys).
        const PopoutSchedule *sc = timerSchedule();
        if (sym == 'r' || sym == 'R') {
            timerSetRepeat(!tRepeat_);
            return true;
        }
        if (sc) {
            if (sym == 'n' || sym == 'N') return timerSend("schedule", "skip " + sc->id), true;
            if (sym == 'p' || sym == 'P') return timerSend("schedule", "enable " + sc->id + (sc->enabled ? " 0" : " 1")), true;
            if (sym == kDeleteK) return timerSend("schedule", "remove " + sc->id), true;
            if ((sym == kReturn || sym == kKpEnter) && !sc->active) return timerSend("schedule", "run " + sc->id), true;
        } else if (!tId_.empty() && !tRepeat_) {
            if (sym == 'k' || sym == 'K') return timerSend("keep", tId_), true;
            if (sym == kDeleteK) return timerSend("cancel", tId_), true;
        }
    }
    if (sym == kReturn || sym == kKpEnter) {
        timerCommit();
        return false;
    }
    if (sym == kBackSpace && endEdit_.text.empty() && !tDuration_) {
        closeTimer();
        return false;
    }
    if (tDuration_ && !keysymText(sym).empty() && !ctrl) {
        // Typing again: back to the box, the stepped span carried over as text.
        tDuration_ = false;
        endEdit_.set("", host_.timeMs());
    }
    if (tDuration_) {
        if (sym == kUp || sym == kDown) {
            tField_ == 0 ? tH_ = std::clamp(tH_ + (sym == kUp ? 1 : -1), 0, 72) : tM_ = std::clamp(tM_ + (sym == kUp ? 5 : -5), 0, 59);
            return true;
        }
        if (sym == kLeftK || sym == kRightK) {
            tField_ = sym == kLeftK ? 0 : 1;
            return true;
        }
        if (sym == kTab || sym == kIsoLeftTab) {
            tField_ = 1 - tField_;
            return true;
        }
        return false;
    }
    if (sym == kDown && !tRepeat_) {
        timerSetDuration(true);
        return false;
    }
    if (sym == kTab || sym == kIsoLeftTab) {
        // Tab / Shift+Tab: the next or previous value, no mouse needed.
        if (const TimerSetting *s = timerSetting(); s && !s->options.empty()) {
            size_t i = 0;
            while (i < s->options.size() && s->options[i].value != tValue_) ++i;
            const size_t n = s->options.size();
            i = i >= n ? 0 : (sym == kTab && !(mods & MS_MOD_SHIFT) ? i + 1 : i + n - 1) % n;
            tValue_ = s->options[i].value;
        }
        return false;
    }
    const bool edited = endEdit_.key(sym, mods, host_.timeMs());
    if (edited) timerAfterEdit();
    return edited && sym != kUp;
}

// Repeat's middle: the window in words and on a day's track, the days, the hours. Returns
// the y after it.
float CommandPalette::drawTimerRepeat(float x0, float y, float w) {
    const Palette &P = ui_.pal();
    using namespace timerrules;
    Repeat win;
    std::string why;
    const bool valid = timerWindow(win, &why);
    int v = 0;
    const bool typed = endEdit_.text.substr(valuePrefix(timerSetting(), endEdit_.text, &v)).find_first_not_of(' ') != std::string::npos;
    {
        const Box f{x0, y, w, 40};
        if (valid) {
            const Font big{22, 700};
            const std::string head = daysLabel(win.days) + " " + clockText(win.startMin) + " – " + clockText(win.endMin);
            text(ui_, head, f.x, f.y + 22, big.tnum(), P.colorOnSurface);
            text(ui_, "for " + spanText(int64_t(win.durationMin()) * 60000), f.x + textWidth(ui_, head, big) + 10, f.y + 22,
                 type::labelLarge, P.primary);
            // The window on a day's track (two pieces when it runs past midnight).
            const Box tr{f.x, f.y + 32, f.w, 6};
            fill(ui_, tr, 3, P.surfaceVariant);
            const float a = tr.w * float(win.startMin) / 1440.f, len = tr.w * float(win.durationMin()) / 1440.f;
            if (a + len <= tr.w) {
                fill(ui_, {tr.x + a, tr.y, std::max(6.f, len), tr.h}, 3, P.primary);
            } else {
                fill(ui_, {tr.x + a, tr.y, tr.w - a, tr.h}, 3, P.primary);
                fill(ui_, {tr.x, tr.y, a + len - tr.w, tr.h}, 3, P.primary);
            }
        } else {
            label(ui_, why, {f.x, f.y, f.w, 40}, type::bodyMedium, P.errorColor);
        }
        y += 40 + 8;
    }
    // The days, one chip each ("weekdays" and the like are typed). A typed window shows here;
    // a click takes it over (the box empties, the chips hold it).
    const int days = valid ? win.days : tWin_.days;
    {
        static const char *names[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
        float cx = x0;
        for (int i = 0; i < 7; ++i) {
            ChipSpec c;
            c.text = names[i], c.checkable = true, c.selected = days & (1 << i);
            const float cw = chipWidth(ui_, c);
            if (cx + cw > x0 + w && cx > x0) cx = x0, y += 32 + 8;
            chip(ui_, "td:" + std::to_string(i), cx, y, c);
            cx += cw + 6;
        }
        y += 32 + 12;
    }
    // The hours, stepped by a quarter (the wheel too).
    {
        const Repeat shown = valid ? win : tWin_;
        auto stepper = [&](const char *id, const char *what, int minutes, float x) {
            text(ui_, what, x, midBaseline(ui_, type::labelMedium, y, 32), type::labelMedium, P.colorOnSurfaceVariant);
            const float lw = 44;
            IconButtonSpec b;
            b.size = 32, b.iconSize = 18, b.variant = Variant::Tonal, b.icon = "remove";
            iconButton(ui_, std::string(id) + "-", x + lw, y, b);
            const float vw = stillwater::timefmt::is12Hour() ? 80 : 64;
            text(ui_, clockText(minutes), x + lw + 32 + vw / 2, midBaseline(ui_, type::titleSmall, y, 32), type::titleSmall.tnum(),
                 typed ? P.colorOnSurfaceVariant : P.colorOnSurface, Align::Center);
            b.icon = "add";
            iconButton(ui_, std::string(id) + "+", x + lw + 32 + vw, y, b);
        };
        stepper("ts", "From", shown.startMin, x0);
        stepper("te", "To", shown.endMin, x0 + w / 2);
        y += 32 + 14;
    }
    return y;
}

void CommandPalette::drawTimer() {
    const Palette &P = ui_.pal();
    const TimerSetting *s = timerSetting();
    if (!s) return;
    using namespace timerrules;
    const int64_t now = epochMs();
    const int64_t end = timerEnd(now);
    const PopoutSchedule *sched = timerSchedule();
    Repeat win;
    const bool valid = tRepeat_ ? timerWindow(win, nullptr) : end > now + 30000;
    const bool noop = !tRepeat_ && tId_.empty() && s->current == tValue_;
    const bool canCommit = valid && !noop;
    const int mins = tH_ * 60 + tM_;
    const Box card{12, kHeaderH + 10, width() - 24, std::max(tHeight_, 0.f)};
    fill(ui_, card, framed() ? islandRadius() : cfg_.radius - 4, P.surfaceContainerLow);
    ui_.hit("tcard", {0, kHeaderH, width(), kMaxH}, 0, kWheel);
    Ui::Scope sc(ui_, {0, kHeaderH, width(), kMaxH}, 0, -tScroll_);
    const float x0 = card.x + 16, w = card.w - 32;
    float y = card.y + 16;
    // The setting, and what it is now.
    fill(ui_, {x0, y, 40, 40}, 12, P.primaryContainer);
    glyph(ui_, sched ? "event_repeat" : s->icon.empty() ? "timer" : s->icon, x0 + 20, y + 20, 22, P.colorOnPrimaryContainer);
    {
        const std::string nowText = "Now " + s->currentLabel;
        const float chipW = textWidth(ui_, nowText, type::labelSmall) + 16;
        const Box chipBox{x0 + w - chipW, y + 8, chipW, 24};
        fill(ui_, chipBox, 12, P.surfaceContainerHighest);
        text(ui_, nowText, chipBox.cx(), midBaseline(ui_, type::labelSmall, chipBox.y, chipBox.h), type::labelSmall, P.colorOnSurfaceVariant, Align::Center);
        const float tw = w - 52 - chipW - 8;
        const float l1 = lineHeight(ui_, type::titleSmall), l2 = lineHeight(ui_, type::bodySmall);
        const float top = y + 20 - (l1 + l2 + 1) / 2;
        const std::string what = sched ? "Schedule · " : tRepeat_ ? "New schedule · " : tId_.empty() ? "Timer · " : "Edit timer · ";
        label(ui_, what + s->name, {x0 + 52, top, tw, l1}, type::titleSmall.bold(), P.colorOnSurface);
        std::string sub = s->category + (s->description.empty() ? "" : " · " + s->description);
        if (sched) sub = sched->summary + (!sched->enabled ? " · paused" : sched->active ? " · on now" : sched->skipped ? " · skipping the next" : sched->nextLabel.empty() ? "" : " · " + sched->nextLabel);
        label(ui_, sub, {x0 + 52, top + l1 + 1, tw, l2}, type::bodySmall, P.colorOnSurfaceVariant);
    }
    y += 40 + 14;
    auto heading = [&](const char *t) {
        text(ui_, t, x0, y + 11, Font{10, 700}, P.colorOnSurfaceVariant);
        y += 20;
    };
    // Once or Repeat (a schedule being edited stays one).
    if (!sched) {
        float cx = x0;
        for (const auto &[id, txt, on] : {std::tuple{"tonce", "Once", !tRepeat_}, std::tuple{"trep", "Repeat", tRepeat_}}) {
            ChipSpec c;
            c.text = txt, c.checkable = true, c.selected = on, c.icon = on ? "check" : "";
            chip(ui_, id, cx, y, c);
            cx += chipWidth(ui_, c) + 6;
        }
        label(ui_, "Ctrl+R", {cx + 4, y, 80, 32}, type::labelSmall, P.colorOnSurfaceVariant);
        y += 32 + 14;
    }
    heading("CHANGE TO");
    {
        float cx = x0;
        for (const TimerOption &o : s->options) {
            ChipSpec c;
            c.text = o.label, c.checkable = true, c.zoomHover = true, c.selected = o.value == tValue_;
            const float cw = chipWidth(ui_, c);
            if (cx + cw > x0 + w && cx > x0) cx = x0, y += 32 + 8;
            chip(ui_, "tv:" + std::to_string(o.value), cx, y, c);
            cx += cw + 8;
        }
        y += 32 + 16;
    }
    if (tRepeat_) {
        y = drawTimerRepeat(x0, y, w);
    } else {
        heading(tDuration_ ? "FOR" : "UNTIL");
        const float fieldW = w - 40 - 8;
        if (!tDuration_) {
            // The box above is the field; here, what it reads as: the end, the span, and the span
            // on a track out to 8 h (further when longer).
            const Box f{x0, y, fieldW, 40};
            if (valid) {
                const Font big{22, 700};
                const std::string endS = "Until " + endPhrase(end);
                text(ui_, endS, f.x, f.y + 22, big.tnum(), P.colorOnSurface);
                text(ui_, "for " + spanText(end - now), f.x + textWidth(ui_, endS, big) + 10, f.y + 22, type::labelLarge, P.primary);
                const float span = float(end - now), scale = std::max(span, 8.f * 3600000.f);
                const Box tr{f.x, f.y + 32, f.w, 6};
                fill(ui_, tr, 3, P.surfaceVariant);
                fill(ui_, {tr.x, tr.y, std::max(6.f, tr.w * span / scale), tr.h}, 3, P.primary);
            } else {
                const std::string why = endEdit_.text.empty() ? "" : "Can't read \"" + endEdit_.text + "\": try 2h, 45m, 18:00 or 6pm";
                label(ui_, why, {f.x, f.y, f.w, 40}, type::bodyMedium, P.errorColor);
            }
        } else {
            auto stepper = [&](const char *id, const char *unit, int value, float x, int field) {
                IconButtonSpec b;
                b.size = 32, b.iconSize = 18, b.variant = Variant::Tonal, b.icon = "remove";
                iconButton(ui_, std::string(id) + "-", x, y, b);
                const float vw = 56;
                text(ui_, std::to_string(value) + " " + unit, x + 32 + vw / 2, midBaseline(ui_, type::titleSmall, y, 32), type::titleSmall.tnum(),
                     tField_ == field ? P.primary : P.colorOnSurface, Align::Center);
                b.icon = "add";
                iconButton(ui_, std::string(id) + "+", x + 32 + vw, y, b);
            };
            stepper("th", "h", tH_, x0, 0);
            stepper("tm", "min", tM_, x0 + fieldW / 2, 1);
        }
        {
            IconButtonSpec tog;
            tog.size = 40, tog.iconSize = 22, tog.icon = tDuration_ ? "expand_less" : "expand_more";
            iconButton(ui_, "tmode", x0 + w - 40, y, tog);
        }
        y += 40 + 8;
        {
            static const struct { const char *label; int mins; } quick[] = {{"15 min", 15}, {"30 min", 30}, {"1 h", 60}, {"2 h", 120}, {"4 h", 240}, {"8 h", 480}};
            float cx = x0;
            for (const auto &q : quick) {
                ChipSpec c;
                c.text = q.label, c.checkable = true;
                c.selected = tDuration_ ? mins == q.mins : valid && std::llabs(end - now - int64_t(q.mins) * 60000) < 60000;
                const float cw = chipWidth(ui_, c);
                if (cx + cw > x0 + w && cx > x0) cx = x0, y += 32 + 8;
                chip(ui_, "tq:" + std::to_string(q.mins), cx, y, c);
                cx += cw + 8;
            }
            y += 32 + 14;
        }
    }
    // What will happen, in words (Repeat's window above says it already).
    if (!tRepeat_) {
        const PopoutTimer *running = tId_.empty() ? nullptr : timerRunning();
        const std::string restore = running && !running->restoreLabel.empty() ? running->restoreLabel : s->currentLabel;
        std::string msg;
        if (!valid) {
            msg = tDuration_ ? "Set a duration of at least a minute." : "Can't read that time. Try 18:00, 6pm, 1830, 45m or 1h30.";
        } else if (noop) {
            msg = s->name + " is already " + optionLabel(*s, tValue_) + ". Pick the value it should have for now.";
        } else {
            msg = s->name + ": " + optionLabel(*s, tValue_) + " until " + endPhrase(end) + " (" + spanText(end - now) + "), then back to " + restore;
        }
        const Font f = type::bodySmall;
        const float iconW = 18 + 8;
        const std::vector<std::string> ls = wrap(ui_, msg, f, w - 24 - iconW, 3);
        const float lh = lineHeight(ui_, f);
        const float boxH = lh * float(ls.size()) + 18;
        const Box b{x0, y, w, boxH};
        const Rgba ink = canCommit ? P.colorOnSecondaryContainer : valid ? P.colorOnSurfaceVariant : P.errorColor;
        fill(ui_, b, 10, canCommit ? P.secondaryContainer : P.surfaceContainer);
        glyph(ui_, canCommit ? "timer" : "info", x0 + 12 + 9, b.cy(), 18, ink);
        lines(ui_, ls, x0 + 12 + iconW, b.y + 9 + lh * 0.8f, lh, f, ink);
        y += boxH + 14;
    }
    // The commands of what's being edited: a running timer's, a schedule's (their keys in the hint).
    {
        std::vector<std::pair<std::string, PillSpec>> extra;
        auto pill = [&](const char *id, std::string t, const char *icon, bool destructive = false) {
            PillSpec p;
            p.text = std::move(t), p.icon = icon, p.variant = PillVariant::Outlined, p.destructive = destructive;
            extra.push_back({id, p});
        };
        if (sched) {
            if (!sched->active) pill("trun", "Run now", "play_arrow");
            pill("tskip", sched->skipped ? "Don't skip" : "Skip next", "skip_next");
            pill("tpause", sched->enabled ? "Pause" : "Resume", sched->enabled ? "pause" : "play_arrow");
            pill("tdel", "Delete", "delete", true);
        } else if (!tId_.empty() && !tRepeat_) {
            const PopoutTimer *running = timerRunning();
            pill("tkeep", "Keep " + (running ? running->valueLabel : std::string("it")), "push_pin");
            pill("tend", "End now", "timer_off", true);
        }
        float cx = x0;
        for (const auto &[id, p] : extra) {
            const float pw = pillWidth(ui_, p);
            if (cx + pw > x0 + w && cx > x0) cx = x0, y += 32 + 8;
            pillButton(ui_, id, cx, y, p);
            cx += pw + 8;
        }
        if (!extra.empty()) y += 32 + 10;
    }
    {
        PillSpec go, cancel;
        go.text = sched || (!tId_.empty() && !tRepeat_) ? "Save" : tRepeat_ ? "Add schedule" : "Start timer";
        go.icon = tRepeat_ ? "event_repeat" : "timer", go.enabled = canCommit;
        cancel.text = "Cancel", cancel.variant = PillVariant::Outlined;
        const float goW = pillWidth(ui_, go), cancelW = pillWidth(ui_, cancel);
        pillButton(ui_, "tcancel", x0 + w - goW - 8 - cancelW, y, cancel);
        pillButton(ui_, "tgo", x0 + w - goW, y, go);
        std::string hint = "Tab: value · Enter: " + std::string(sched || !tId_.empty() ? "save" : "start");
        if (sched) hint = "^N skip · ^P pause · ^⏎ run · ^Del delete";
        else if (!tId_.empty() && !tRepeat_) hint = "^K keep · ^Del end now · Enter: save";
        label(ui_, hint, {x0, y, w - goW - 8 - cancelW - 12, 32}, type::labelSmall, P.colorOnSurfaceVariant);
        y += 32 + 16;
    }
    tHeight_ = y - card.y;
}

}  // namespace stillwater::ui
