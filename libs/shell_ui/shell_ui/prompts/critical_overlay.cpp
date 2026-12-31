#include "shell_ui/prompts/critical_overlay.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <sstream>
#include <utility>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kGap = 12;         // between cards in the column
constexpr float kMargin = 16;      // the column's room at the screen's edges
constexpr uint32_t kTickMs = 500;  // carets and countdowns
}  // namespace

bool parseBackdrop(std::string_view w, Backdrop &out) {
    if (w == "transparent") return out = Backdrop::Transparent, true;
    if (w == "translucent") return out = Backdrop::Translucent, true;
    if (w == "opaque") return out = Backdrop::Opaque, true;
    return false;
}

float OverlayContent::width(float screenW) const { return std::min(460.f, screenW - 64); }

CriticalOverlay::CriticalOverlay(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

CriticalOverlay::~CriticalOverlay() {
    for (Entry &e : stack_) closeCanvas(e);
    if (scrim_) host_.nodeDestroy(scrim_), scrim_ = 0;
    if (tick_) host_.timerCancel(tick_), tick_ = 0;
    if (secured_) host_.secureInput(0);
}

void CriticalOverlay::secure() {
    const uint32_t want = modalUp() ? MS_SECURE_KEYS | MS_SECURE_POINTER : focused() ? uint32_t(MS_SECURE_KEYS) : 0u;
    if (want == secured_) return;
    secured_ = want;
    host_.secureInput(want);
}

// ── The stack ──

CriticalOverlay::Entry *CriticalOverlay::find(Id id) {
    for (Entry &e : stack_)
        if (e.id == id) return &e;
    return nullptr;
}

const CriticalOverlay::Entry *CriticalOverlay::find(Id id) const {
    for (const Entry &e : stack_)
        if (e.id == id) return &e;
    return nullptr;
}

CriticalOverlay::Entry *CriticalOverlay::at(double x, double y) {
    const uint64_t now = host_.timeMs();
    for (Entry &e : stack_) {
        if (e.hidden || !e.canvas) continue;
        const Box b = e.revealing ? Box{e.box.x, e.revealY.at(now), e.box.w, e.revealH.at(now)} : e.box;
        if (b.contains(float(x), float(y))) return &e;
    }
    return nullptr;
}

CriticalOverlay::Entry *CriticalOverlay::topModal() {
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (it->modal && !it->hidden) return &*it;
    return nullptr;
}

bool CriticalOverlay::modalUp() const {
    return std::any_of(stack_.begin(), stack_.end(), [](const Entry &e) { return e.modal && !e.hidden; });
}

bool CriticalOverlay::isOpen() const {
    return std::any_of(stack_.begin(), stack_.end(), [](const Entry &e) { return !e.hidden; });
}

const CriticalOverlay::Entry *CriticalOverlay::focusEntry() const {
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (it->modal && !it->hidden) return &*it;  // the top modal card has the keyboard
    const Entry *f = find(focus_);
    return f && !f->hidden ? f : nullptr;
}

CriticalOverlay::Id CriticalOverlay::focused() const {
    const Entry *f = focusEntry();
    return f ? f->id : 0;
}

const OverlayContent *CriticalOverlay::focusedContent() const {
    const Entry *f = focusEntry();
    return f ? f->content : nullptr;
}

size_t CriticalOverlay::hiddenCount() const {
    return size_t(std::count_if(stack_.begin(), stack_.end(), [](const Entry &e) { return e.hidden; }));
}

bool CriticalOverlay::isHidden(Id id) const {
    const Entry *e = find(id);
    return e && e->hidden;
}

void CriticalOverlay::sort() {
    // Stable: of equal priority the newest (pushed last) stays on top.
    std::stable_sort(stack_.begin(), stack_.end(), [](const Entry &a, const Entry &b) { return a.priority < b.priority; });
}

CriticalOverlay::Id CriticalOverlay::show(OverlayContent *content, Backdrop b, float alpha, int priority, bool modal, bool quiet) {
    Entry e;
    e.id = nextId_++;
    e.content = content;
    e.backdrop = b;
    e.alpha = std::clamp(alpha, 0.f, 1.f);
    e.priority = priority;
    e.modal = modal;
    // A non-modal card joins the others where they are: hidden while they are.
    e.hidden = !modal && (quiet || hiddenCount() > 0);
    e.ui = std::make_unique<Ui>();
    const Id id = e.id;
    const bool hidden = e.hidden;
    stack_.push_back(std::move(e));
    sort();
    layout(false);
    if (hidden) notify();
    return id;
}

void CriticalOverlay::close(Id id) {
    const auto it = std::find_if(stack_.begin(), stack_.end(), [&](const Entry &e) { return e.id == id; });
    if (it == stack_.end()) return;
    const bool wasHidden = it->hidden;
    closeCanvas(*it);
    stack_.erase(it);
    if (focus_ == id) focus_ = 0;
    if (hover_ == id) hover_ = 0;
    if (pressed_ == id) pressed_ = 0;
    if (stack_.empty()) scroll_ = 0;
    layout(false);
    if (wasHidden) notify();
}

void CriticalOverlay::setBackdrop(Id id, Backdrop b, float alpha) {
    if (Entry *e = find(id)) e->backdrop = b, e->alpha = std::clamp(alpha, 0.f, 1.f);
    syncScrim(false);
}

void CriticalOverlay::relayout(Id, bool instant) { layout(instant); }

void CriticalOverlay::damage(Id id) {
    if (Entry *e = find(id)) damageEntry(*e);
}

void CriticalOverlay::focus(Id id) {
    const Entry *e = find(id);
    if (modalUp() || focus_ == id || (id && (!e || e->hidden))) return;
    const Id was = std::exchange(focus_, id);
    secure();
    if (was) damage(was);
    if (id) damage(id);
    wantTick();
}

void CriticalOverlay::damageEntry(Entry &e) {
    if (e.canvas) host_.canvasDamage(e.canvas);
}

void CriticalOverlay::hideNonModal() {
    bool any = false;
    for (Entry &e : stack_)
        if (!e.modal && !e.hidden) e.hidden = true, any = true;
    if (!any) return;
    focus_ = hover_ = pressed_ = 0;
    scroll_ = 0;
    layout(false);
    notify();
}

void CriticalOverlay::reveal() {
    bool any = false;
    for (Entry &e : stack_)
        if (e.hidden) e.hidden = false, any = true;
    if (!any) return;
    layout(false);
    notify();
}

void CriticalOverlay::reveal(Id id) {
    Entry *e = find(id);
    if (!e || !e->hidden) return;
    e->hidden = false;
    layout(false);
    notify();
}

// ── The column ──

void CriticalOverlay::prepare(Entry &e) {
    const Entry *f = focusEntry();
    e.content->state.focused = f && f->id == e.id;
    e.content->state.canHide = cfg_.canHide && !e.modal && !modalUp();
    e.content->state.revealing = e.revealing;
    e.content->state.now = host_.timeMs();
}

void CriticalOverlay::layout(bool instant) {
    secure();  // every card shown, hidden or closed comes by here
    const float W = float(cfg_.screenWidth), H = float(cfg_.screenHeight);
    // The visible cards, top of the column first; the hidden ones lose their canvas.
    std::vector<Entry *> col;
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it) {
        if (it->hidden) closeCanvas(*it);
        else col.push_back(&*it);
    }
    syncScrim(instant);
    if (col.empty()) {
        wantTick();
        return;
    }
    // Measure each card for its width.
    SkBitmap bm;
    bm.allocN32Pixels(1, 1);
    SkCanvas cv(bm);
    std::vector<float> hs;
    float total = 0;
    for (Entry *e : col) {
        prepare(*e);
        const float w = std::max(1.f, e->content->width(W));
        measure_.begin(&cv, gpu_, cfg_.theme, host_.timeMs(), e->content->radius(), w, 100);
        const float h = std::max(1.f, std::min(e->content->draw(measure_, w), H - 2 * kMargin));
        measure_.end();
        e->box.w = w, e->box.h = h;
        hs.push_back(h);
        total += h;
    }
    total += kGap * float(col.size() - 1);
    // Centred while something modal is up; else at the top, under the bar.
    const float top = modalUp() ? std::max(kMargin, (H - total) / 2) : cfg_.topInset;
    const float room = std::max(1.f, H - top - kMargin);
    scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, total - room));
    float y = top - scroll_;
    for (Entry *e : col) {
        e->box.x = std::round((W - e->box.w) / 2 + e->content->offsetX());
        e->box.y = std::round(y);
        y += e->box.h + kGap;
        if (!e->canvas) {
            openCanvas(*e);
            continue;
        }
        const uint64_t now = host_.timeMs();
        const float shownH = e->revealing ? e->revealH.at(now) : e->revealH.target();
        const float shownY = e->revealing ? e->revealY.at(now) : e->revealY.target();
        if (instant) {
            placeCanvas(*e);
            continue;
        }
        if (!e->revealing && std::abs(shownH - e->box.h) < 0.5f) {
            // Same height: only the place changes (a card above it left): a plain move.
            if (std::abs(e->revealY.target() - e->box.y) >= 0.5f) {
                Node n;
                n.rect(int32_t(e->box.x), int32_t(e->box.y), int32_t(e->box.w), int32_t(std::ceil(e->canvasH)))
                    .curve(MS_CURVE_WINDOW_RESIZE);
                host_.nodeSet(e->canvas, n);
                e->revealY = Anim(e->box.y);
            }
            damageEntry(*e);  // its content changed (a countdown), not its size
            continue;
        }
        const Motion &m = cfg_.theme.curve("emphasized");
        if (e->revealH.target() != e->box.h || !e->revealing) {
            e->revealH = Anim(shownH);
            e->revealH.set(e->box.h, m, false, now);
        }
        if (e->revealY.target() != e->box.y || !e->revealing) {
            e->revealY = Anim(shownY);
            e->revealY.set(e->box.y, m, false, now);
        }
        const float tall = std::max({shownH, e->box.h, e->canvasH});
        e->revealing = true;
        if (tall > e->canvasH) {
            e->canvasH = tall;
            host_.canvasSize(e->canvas, int32_t(std::round(e->box.w * float(cfg_.scale))), int32_t(std::round(tall * float(cfg_.scale))), false);
        }
        stepReveal(*e, now);
        damageEntry(*e);
    }
    wantTick();
}

void CriticalOverlay::openCanvas(Entry &e) {
    e.canvas = host_.nodeCreate(MS_NODE_CANVAS);
    if (!e.canvas) return;
    gpu_.keepInPlace(e.canvas);
    e.ui->reset();
    host_.nodeSet(e.canvas, Node()
                                .screen()
                                .rect(int32_t(e.box.x), int32_t(e.box.y), int32_t(e.box.w), int32_t(e.box.h))
                                .radius(e.content->radius())
                                .z(cfg_.z + 0.05f)
                                .material(MS_MATERIAL_NONE)
                                .rim(true)
                                .shadow(true)
                                .catchPointer(true)
                                .hideFromCaptures()
                                .opacity(0.f)
                                .instant());
    host_.canvasSize(e.canvas, int32_t(std::round(e.box.w * float(cfg_.scale))), int32_t(std::round(e.box.h * float(cfg_.scale))), false);
    host_.nodeSet(e.canvas, Node().opacity(1.f).curve(MS_CURVE_WINDOW_FADE));
    e.revealing = false;
    e.revealH = Anim(e.box.h);
    e.revealY = Anim(e.box.y);
    e.canvasH = e.box.h;
    damageEntry(e);
}

void CriticalOverlay::placeCanvas(Entry &e) {
    e.revealing = false;
    e.revealH = Anim(e.box.h);
    e.revealY = Anim(e.box.y);
    if (e.canvasH > e.box.h + 0.5f) {
        // Keep the existing backing buffer and clip to the final height via shapes() so we
        // never drop the compositor texture mid-frame on a shrink.
        const ms_shape body{{0, 0, int32_t(std::round(e.box.w)), int32_t(std::round(e.box.h))}, e.content->radius(), 0};
        host_.nodeSet(e.canvas, Node()
                                    .rect(int32_t(e.box.x), int32_t(e.box.y), int32_t(std::round(e.box.w)), int32_t(std::ceil(e.canvasH)))
                                    .radius(e.content->radius())
                                    .shapes(&body, 1)
                                    .instant());
        return;
    }
    const bool grew = e.canvasH < e.box.h - 0.5f;
    e.canvasH = e.box.h;
    host_.nodeSet(e.canvas, Node()
                                .rect(int32_t(e.box.x), int32_t(e.box.y), int32_t(e.box.w), int32_t(e.box.h))
                                .radius(e.content->radius())
                                .shapes(nullptr, 0)
                                .instant());
    if (grew) {
        host_.canvasSize(e.canvas, int32_t(std::round(e.box.w * float(cfg_.scale))), int32_t(std::round(e.box.h * float(cfg_.scale))), false);
        damageEntry(e);
    }
}

void CriticalOverlay::stepReveal(Entry &e, uint64_t now) {
    if (!e.revealH.moving(now) && !e.revealY.moving(now)) return placeCanvas(e);
    const float y0f = e.revealY.at(now);
    const float hf = e.revealH.at(now);
    const int32_t y0 = int32_t(std::round(y0f));
    const int32_t h = std::max(1, int32_t(std::round(y0f + hf)) - y0);
    const ms_shape body{{0, 0, int32_t(std::round(e.box.w)), h}, std::min(e.content->radius(), float(h) / 2.f), 0};
    host_.nodeSet(e.canvas, Node()
                                .rect(int32_t(e.box.x), y0, int32_t(std::round(e.box.w)), int32_t(std::ceil(e.canvasH)))
                                .shapes(&body, 1)
                                .instant());
}

void CriticalOverlay::closeCanvas(Entry &e) {
    if (!e.canvas) return;
    gpu_.forget(e.canvas);
    host_.nodeDestroy(e.canvas);
    e.canvas = 0;
    if (hover_ == e.id) hover_ = 0;
}

// The backdrop: only while a modal card is up, as the top modal card asks.
void CriticalOverlay::syncScrim(bool instant) {
    const Entry *m = topModal();
    if (!m) {
        if (scrim_) host_.nodeDestroy(scrim_), scrim_ = 0;
        return;
    }
    float a = 0.f;
    if (m->backdrop == Backdrop::Translucent) a = m->alpha;
    else if (m->backdrop == Backdrop::Opaque) a = 1.f;
    if (!scrim_) {
        scrim_ = host_.nodeCreate(MS_NODE_RECT);
        if (!scrim_) return;
        host_.nodeSet(scrim_, Node()
                                  .screen()
                                  .rect(0, 0, cfg_.screenWidth, cfg_.screenHeight)
                                  .radius(0)
                                  .color(0, 0, 0, a)
                                  .z(cfg_.z)
                                  .catchPointer(true)
                                  .opacity(0.f)
                                  .instant());
        host_.nodeSet(scrim_, Node().opacity(1.f).curve(MS_CURVE_WINDOW_FADE));
        return;
    }
    Node n;
    n.rect(0, 0, cfg_.screenWidth, cfg_.screenHeight).z(cfg_.z).color(0, 0, 0, a);
    if (instant) n.instant();
    else n.curve(MS_CURVE_WINDOW_FADE);
    host_.nodeSet(scrim_, n);
}

void CriticalOverlay::update(const OverlayConfig &cfg) {
    const bool changed = !(cfg == cfg_);
    cfg_ = cfg;
    if (stack_.empty() || !changed) return;
    for (Entry &e : stack_)
        if (e.canvas) host_.nodeSet(e.canvas, Node().z(cfg_.z + 0.05f).instant());
    layout(true);
    for (Entry &e : stack_) damageEntry(e);
}

// Carets and countdowns: one 500 ms timer while a shown card ticks.
void CriticalOverlay::wantTick() {
    const bool want = std::any_of(stack_.begin(), stack_.end(), [](const Entry &e) { return !e.hidden && e.canvas && e.content->ticking(); });
    if (want && !tick_) tick_ = host_.timerStart(kTickMs, true);
    else if (!want && tick_) host_.timerCancel(tick_), tick_ = 0;
}

bool CriticalOverlay::timer(ms_handle t) {
    if (!t || t != tick_) return false;
    for (Entry &e : stack_)
        if (!e.hidden && e.content->ticking()) damageEntry(e);
    wantTick();
    return true;
}

// ── Input ──

bool CriticalOverlay::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!isOpen()) return false;
    // A press holds the pointer for its card until the release (a drag, the reveal eye).
    Entry *e = pressed_ ? find(pressed_) : at(x, y);
    if (hover_ && (!e || e->id != hover_))
        if (Entry *old = find(hover_)) {
            old->ui->pointerLeave();
            damageEntry(*old);
        }
    hover_ = e ? e->id : 0;
    if (e) {
        const float ey = e->revealing ? e->revealY.at(host_.timeMs()) : e->box.y;
        e->ui->pointerMove(x - e->box.x, y - ey);
        if (e->ui->takeDirty()) damageEntry(*e);
    }
    return modalUp() || e != nullptr;
}

bool CriticalOverlay::button(uint32_t button, bool pressed) {
    if (!isOpen()) return false;
    if (pressed) {
        Entry *e = at(px_, py_);
        if (!e) {
            // Outside every card: modal eats it; otherwise the keyboard goes back to the desktop.
            if (!modalUp() && focus_) {
                const Id was = focus_;
                focus_ = 0;
                secure();
                damage(was);
                wantTick();
            }
            return modalUp();
        }
        pressed_ = e->id;
        if (!e->modal && !modalUp() && focus_ != e->id) {
            const Id was = focus_;
            focus_ = e->id;
            secure();
            if (was) damage(was);
        }
        e->ui->press(button);
        e->ui->takeDirty();
        damageEntry(*e);
        wantTick();
        return true;
    }
    if (!pressed_) return modalUp();
    Entry *e = find(pressed_);
    pressed_ = 0;
    if (!e) return true;
    const Event ev = e->ui->release(button);
    if (e->ui->takeDirty()) damageEntry(*e);
    if (ev.kind != Event::Click) return true;
    if (ev.is("field")) ++e->content->fieldPresses;
    // The click may close this card (or open another): act on copies, after the release.
    OverlayContent *c = e->content;
    const Id id = e->id;
    prepare(*e);
    c->click(ev);
    if (Entry *still = find(id)) damageEntry(*still);  // a pick, a checkbox
    wantTick();
    return true;
}

bool CriticalOverlay::axis(double dy, int32_t v120y, uint32_t source) {
    if (!isOpen()) return false;
    Entry *e = at(px_, py_);
    if (!e && !modalUp()) return false;
    const double d = kit::scrollDelta(dy, v120y, source);
    if (e) {
        prepare(*e);
        e->content->state.wheel = e->ui->under(kWheel);
        if (e->content->axis(d)) {
            damageEntry(*e);
            return true;
        }
    }
    const float before = scroll_;
    scroll_ += float(d);
    layout(true);
    if (scroll_ != before) pointer(px_, py_);  // the card under the pointer moved
    return true;
}

bool CriticalOverlay::key(uint32_t sym, uint32_t mods) {
    if (!isOpen()) return false;
    const Entry *f = focusEntry();
    if (!f) return modalUp();
    OverlayContent *c = f->content;
    if (!f->modal && c->lets(sym, mods)) return false;
    const Id id = f->id;
    prepare(*find(id));
    c->key(sym, mods);
    if (Entry *still = find(id)) damageEntry(*still);  // typed text, the list's cursor
    return true;  // the card has the keyboard: nothing else may read what is typed
}

bool CriticalOverlay::owns(ms_handle node) const {
    if (!node) return false;
    return std::any_of(stack_.begin(), stack_.end(), [&](const Entry &e) { return e.canvas == node; });
}

void CriticalOverlay::paint(ms_handle node, const ms_canvas_target &t) {
    Entry *e = nullptr;
    for (Entry &x : stack_)
        if (x.canvas && x.canvas == node) e = &x;
    if (!e) return;
    const uint64_t now = host_.timeMs();
    const bool arrived = e->revealing && !e->revealH.moving(now) && !e->revealY.moving(now);
    if (arrived) e->revealing = false;
    else if (e->revealing) stepReveal(*e, now);
    prepare(*e);
    Gpu::Painting painting(gpu_, e->canvas, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    cv->save();
    cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / e->box.w;
    cv->scale(s, s);
    const float R = e->content->radius();
    float clipH = e->box.h;
    float clipR = R;
    if (e->revealing) {
        const float y0f = e->revealY.at(now);
        const float hf = e->revealH.at(now);
        const int32_t y0 = int32_t(std::round(y0f));
        clipH = float(std::max(1, int32_t(std::round(y0f + hf)) - y0));
        clipR = std::min(R, clipH / 2.f);
        cv->clipRRect(SkRRect::MakeRectXY(SkRect::MakeWH(e->box.w, clipH), clipR, clipR), true);
    }
    e->ui->begin(cv, gpu_, cfg_.theme, now, R, e->box.w, e->box.h);
    if (e->revealing) kit::fill(*e->ui, {0, 0, e->box.w, clipH}, clipR, e->ui->pal().surfaceContainer);
    e->content->draw(*e->ui, e->box.w);
    if (e->revealing) kit::stroke(*e->ui, {0, 0, e->box.w, clipH}, clipR, 1, e->ui->pal().outlineVariant);
    e->ui->end();
    cv->restore();
    painting.done();
    if (arrived) placeCanvas(*e);
    if (e->ui->moving() || e->revealing) host_.canvasDamage(e->canvas);
}

std::string CriticalOverlay::describe() const {
    std::ostringstream o;
    o << "critical overlay: " << stack_.size() << " card(s), " << hiddenCount() << " hidden, " << (modalUp() ? "modal" : "not modal")
      << ", focus " << focused();
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        o << "\n  #" << it->id << " priority " << it->priority << (it->modal ? " modal" : " non-modal") << (it->hidden ? " hidden" : "")
          << " at " << int(it->box.x) << "," << int(it->box.y) << " " << int(it->box.w) << "x" << int(it->box.h);
    return o.str();
}

// ── NoticeContent ──

namespace {
constexpr float kPad = 28, kSection = 20;
constexpr Font kTitle{22, 700}, kBody{14, 400}, kCount{12, 400};
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kEnter = 0xff8d, kUp = 0xff52, kDown = 0xff54, kSpace = 0x20, kHome = 0xff50,
                   kEndKey = 0xff57, kPageUp = 0xff55, kPageDown = 0xff56, kV = 0x76, kVUpper = 0x56;
constexpr uint32_t kCtrl = MS_MOD_CTRL;
constexpr int kMaxRows = 6;
constexpr uint64_t kDoubleClickMs = 400;
}  // namespace

NoticeContent::NoticeContent(NoticeSpec spec, std::function<void(const std::string &)> onAction) : onAction_(std::move(onAction)) {
    setSpec(std::move(spec));
}

void NoticeContent::setSpec(NoticeSpec spec) {
    spec_ = std::move(spec);
    checked_.assign(spec_.items.size(), 0);
    cursor_ = -1;
    for (size_t i = 0; i < spec_.items.size(); ++i)
        if (std::find(spec_.selected.begin(), spec_.selected.end(), spec_.items[i].id) != spec_.selected.end()) {
            checked_[i] = 1;
            if (cursor_ < 0) cursor_ = int(i);
            if (!spec_.multi) break;  // one pick
        }
    if (cursor_ < 0 && !spec_.items.empty()) cursor_ = 0;
    listScroll_ = 0;
    field_.set(spec_.text, state.now);
}

float NoticeContent::width(float screenW) const { return std::min(spec_.items.empty() ? 460.f : 500.f, screenW - 64); }

std::vector<std::string> NoticeContent::picked() const {
    std::vector<std::string> out;
    for (size_t i = 0; i < spec_.items.size(); ++i) {
        // A single-pick list answers with its highlighted row.
        const bool on = spec_.multi ? checked_[i] != 0 : int(i) == cursor_;
        if (on) out.push_back(spec_.items[i].id);
    }
    return out;
}

void NoticeContent::pasted(const std::string &t) {
    if (!spec_.input) return;
    std::string line = t.substr(0, t.find('\n'));
    field_.insert(line, state.now);
    activity();
}

float NoticeContent::draw(Ui &ui, float W) {
    const Palette &P = ui.pal();
    const float inner = W - 2 * kPad;
    float y = kPad;
    const float iconTop = y;
    y += 64 + kSection;
    std::vector<std::string> title = spec_.title.empty() ? std::vector<std::string>{} : wrap(ui, spec_.title, kTitle, inner, 3);
    const float titleTop = y;
    y += float(title.size()) * lineHeight(ui, kTitle);
    if (!title.empty()) y += 6;
    std::vector<std::string> body = spec_.body.empty() ? std::vector<std::string>{} : wrap(ui, spec_.body, kBody, inner, 14);
    const float bodyTop = y;
    y += float(body.size()) * lineHeight(ui, kBody);
    // The pick list: at most kMaxRows rows, the rest scrolls.
    float listTop = 0;
    if (!spec_.items.empty()) {
        const bool subtitles = std::any_of(spec_.items.begin(), spec_.items.end(), [](const NoticeItem &i) { return !i.subtitle.empty(); });
        rowH_ = subtitles ? 56.f : 40.f;
        listView_ = rowH_ * float(std::min<int>(kMaxRows, int(spec_.items.size()))) + 8;
        y += kSection;
        listTop = y;
        y += listView_;
    }
    float fieldTop = 0;
    if (spec_.input) {
        y += kSection;
        fieldTop = y;
        y += 48;
    }
    float countTop = 0;
    if (deadline_) {
        y += 12;
        countTop = y;
        y += lineHeight(ui, kCount);
    }
    const float btnTop = y + kSection + 4;
    y = spec_.buttons.empty() ? y + kPad : btnTop + 32 + kPad;
    // Who asked, in a strip of its own that nothing the program wrote can be in.
    const float askTop = y;
    if (!spec_.requester.empty()) y += 40;
    const float H = y;

    rect(ui, {0, 0, W, H}, radius(), P.surfaceContainer, 1, P.outlineVariant);
    // The close button: always there, whatever the client asked for. Hide: next to it.
    const Box cb{W - 12 - 36, 12, 36, 36};
    stateLayer(ui, "close", cb, 18, P.colorOnSurface);
    glyph(ui, "close", cb.cx(), cb.cy(), 22, P.colorOnSurfaceVariant);
    if (state.canHide) {
        const Box hb{cb.x - 4 - 36, 12, 36, 36};
        stateLayer(ui, "hide", hb, 18, P.colorOnSurface);
        glyph(ui, "keyboard_arrow_up", hb.cx(), hb.cy(), 24, P.colorOnSurfaceVariant);
        ui.tip("hide", "Keep for later (the bar's icon brings it back)");
    }
    const bool err = spec_.destructive;
    circle(ui, W / 2, iconTop + 32, 32, err ? P.errorContainer : P.primaryContainer);
    glyph(ui, spec_.icon.empty() ? "warning" : spec_.icon, W / 2, iconTop + 32, 32, err ? P.colorOnErrorContainer : P.colorOnPrimaryContainer);
    for (size_t i = 0; i < title.size(); ++i)
        text(ui, title[i], W / 2, titleTop + float(i) * lineHeight(ui, kTitle) + lineHeight(ui, kTitle) * 0.8f, kTitle, P.colorOnSurface,
             Align::Center);
    for (size_t i = 0; i < body.size(); ++i)
        text(ui, body[i], W / 2, bodyTop + float(i) * lineHeight(ui, kBody) + lineHeight(ui, kBody) * 0.8f, kBody, P.colorOnSurfaceVariant,
             Align::Center);

    if (!spec_.items.empty()) {
        const Box lb{kPad, listTop, inner, listView_};
        fill(ui, lb, 16, P.surfaceContainerLow);
        const float content = rowH_ * float(spec_.items.size());
        const float maxScroll = std::max(0.f, content - (listView_ - 8));
        listScroll_ = std::clamp(listScroll_, 0.f, maxScroll);
        ui.hit("list", lb, 16, kWheel);
        {
            const Box view = lb.inset(4);
            Ui::Scope scope(ui, view, view.x, view.y - listScroll_);
            const int first = std::max(0, int(listScroll_ / rowH_));
            const int last = std::min(int(spec_.items.size()), int((listScroll_ + view.h) / rowH_) + 1);
            for (int i = first; i < last; ++i) {
                const NoticeItem &it = spec_.items[size_t(i)];
                ListRowSpec s;
                s.icon = it.icon;
                s.text = it.text;
                s.supportingText = it.subtitle;
                s.selected = i == cursor_ && state.focused;
                s.checked = spec_.multi ? checked_[size_t(i)] != 0 : i == cursor_;
                if (spec_.multi) s.trailingIcon = checked_[size_t(i)] ? "check_box" : "check_box_outline_blank";
                listRow(ui, "item/" + std::to_string(i), {0, float(i) * rowH_, view.w, rowH_}, s);
            }
        }
        if (maxScroll > 0) {  // where the view is in the list
            const float trackH = lb.h - 16, thumbH = std::max(24.f, trackH * (listView_ - 8) / content);
            const float thumbY = lb.y + 8 + (trackH - thumbH) * (listScroll_ / maxScroll);
            fill(ui, {lb.right() - 6, thumbY, 3, thumbH}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
        }
    }
    if (spec_.input) {
        TextFieldSpec fs;
        fs.placeholder = spec_.placeholder;
        fs.password = spec_.password;
        fs.revealable = spec_.password;
        fs.focused = state.focused;
        fs.icon = spec_.password ? "lock" : "";
        textField(ui, "field", {kPad, fieldTop, inner, 48}, field_, fs);
    }
    if (deadline_) {
        const uint64_t now = ui.now();
        const uint64_t left = deadline_ > now ? (deadline_ - now + 999) / 1000 : 0;
        text(ui, "Closes in " + std::to_string(left) + " s", W / 2, countTop + lineHeight(ui, kCount) * 0.8f, kCount, P.colorOnSurfaceVariant,
             Align::Center);
    }
    if (!spec_.requester.empty()) {
        fill(ui, {1, askTop, W - 2, 1}, 0, P.outlineVariant);
        const std::string who = "Asked for by " + spec_.requester + (spec_.password ? ", not the system" : "");
        const std::vector<std::string> line = wrap(ui, who, kCount, inner, 1);
        if (!line.empty())
            text(ui, line[0], W / 2, midBaseline(ui, kCount, askTop, 38), kCount, spec_.password ? P.errorColor : P.colorOnSurfaceVariant, Align::Center);
    }
    // Buttons, right-aligned; the last is the filled one.
    float bx = W - kPad;
    for (size_t i = spec_.buttons.size(); i-- > 0;) {
        PillSpec p;
        p.text = spec_.buttons[i].second;
        const bool primary = i + 1 == spec_.buttons.size();
        p.variant = primary ? PillVariant::Filled : PillVariant::Tonal;
        p.destructive = primary && spec_.destructive;
        const float bw = pillWidth(ui, p);
        bx -= bw;
        pillButton(ui, "btn/" + std::to_string(i), bx, btnTop, p);
        bx -= 8;
    }
    return H;
}

// The action may delete this card: the callback is copied, and nothing of `this` is touched
// after the call.
void NoticeContent::fire(std::string action) {
    if (!onAction_) return;
    auto cb = onAction_;
    cb(action);
}

void NoticeContent::submit() {
    if (!spec_.buttons.empty()) return fire(spec_.buttons.back().first);
    if (!spec_.items.empty() || spec_.input) fire("select");
}

void NoticeContent::moveCursor(int to) {
    if (spec_.items.empty()) return;
    cursor_ = std::clamp(to, 0, int(spec_.items.size()) - 1);
    // Keep it in view.
    const float view = listView_ - 8, top = float(cursor_) * rowH_;
    if (top < listScroll_) listScroll_ = top;
    else if (top + rowH_ > listScroll_ + view) listScroll_ = top + rowH_ - view;
}

void NoticeContent::click(const Event &e) {
    std::string rest;
    if (e.is("close")) return fire("close");
    if (e.is("hide")) return fire("hide");
    activity();
    if (e.under("btn/", &rest)) {
        const size_t i = size_t(std::atoi(rest.c_str()));
        if (i < spec_.buttons.size()) fire(spec_.buttons[i].first);
        return;
    }
    if (e.under("item/", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (i < 0 || i >= int(spec_.items.size())) return;
        const bool twice = i == lastClickRow_ && state.now - lastClickAt_ < kDoubleClickMs;
        lastClickRow_ = i, lastClickAt_ = state.now;
        if (spec_.multi) {
            checked_[size_t(i)] = !checked_[size_t(i)];
            cursor_ = i;
            return;
        }
        cursor_ = i;
        // A list without buttons answers with the click; with buttons a double click does.
        if (spec_.buttons.empty() || twice) submit();
    }
}

void NoticeContent::key(uint32_t sym, uint32_t mods) {
    if (sym == kEscape) return fire("close");
    activity();
    if (sym == kReturn || sym == kEnter) return submit();
    if (!spec_.items.empty()) {
        const int page = std::max(1, int((listView_ - 8) / rowH_) - 1);
        if (sym == kUp) return moveCursor(cursor_ - 1);
        if (sym == kDown) return moveCursor(cursor_ + 1);
        if (sym == kPageUp) return moveCursor(cursor_ - page);
        if (sym == kPageDown) return moveCursor(cursor_ + page);
        if (!spec_.input && sym == kHome) return moveCursor(0);
        if (!spec_.input && sym == kEndKey) return moveCursor(int(spec_.items.size()) - 1);
        if (spec_.multi && sym == kSpace && !spec_.input && cursor_ >= 0) {
            checked_[size_t(cursor_)] = !checked_[size_t(cursor_)];
            return;
        }
    }
    if (!spec_.input) return;
    if ((mods & kCtrl) && (sym == kV || sym == kVUpper)) {
        if (onPaste_) onPaste_();
        return;
    }
    field_.key(sym, mods, state.now);
}

// Whose card it is comes first: a program's may look like the system's own.
CardWords NoticeContent::words() const {
    CardWords w;
    const auto add = addSentence;
    if (!spec_.requester.empty()) w.what = "Asked for by " + spec_.requester + (spec_.password ? ", not the system" : "");
    add(w.what, spec_.title);
    add(w.what, spec_.body);
    if (!spec_.buttons.empty()) add(w.once, "Enter: " + spec_.buttons.back().second);
    add(w.once, "Escape: close");
    if (deadline_ > state.now && state.now) add(w.once, "It closes in " + std::to_string((deadline_ - state.now + 999) / 1000) + " seconds");
    if (cursor_ >= 0 && size_t(cursor_) < spec_.items.size()) {
        const NoticeItem &i = spec_.items[size_t(cursor_)];
        w.at = i.text + (i.subtitle.empty() ? "" : ", " + i.subtitle);
        if (spec_.multi) w.at += checked_[size_t(cursor_)] ? ", ticked" : ", not ticked";
        w.at += ", " + std::to_string(cursor_ + 1) + " of " + std::to_string(spec_.items.size());
    } else if (!spec_.items.empty()) {
        w.at = std::to_string(spec_.items.size()) + (spec_.items.size() == 1 ? " entry" : " entries");
    }
    if (spec_.input && cursor_ < 0) add(w.at, spec_.password ? "Password" : spec_.placeholder.empty() ? "Text field" : spec_.placeholder + ", text field");
    return w;
}

bool NoticeContent::axis(double dy) {
    if (state.wheel != "list" || spec_.items.empty()) return false;
    const float maxScroll = std::max(0.f, rowH_ * float(spec_.items.size()) - (listView_ - 8));
    if (maxScroll <= 0) return false;
    listScroll_ = std::clamp(listScroll_ + float(dy), 0.f, maxScroll);
    activity();
    return true;
}

}  // namespace stillwater::ui
