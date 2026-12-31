#include "ui/kit/ui.hpp"

#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"

#include <cmath>

namespace stillwater::ui::kit {

namespace {
constexpr float kDragSlop = 3;       // px before a press is a drag (SeekLine, ThinSlider)
constexpr uint64_t kTipDelay = 500;  // ToolTip.delay
}  // namespace

bool Event::under(const std::string &prefix, std::string *rest) const {
    if (id.size() < prefix.size() || id.compare(0, prefix.size(), prefix) != 0) return false;
    if (rest) *rest = id.substr(prefix.size());
    return true;
}

// ── The frame ──

void Ui::begin(SkCanvas *canvas, Gpu &gpu, const Theme &theme, uint64_t now, float windowRadius, float w, float h) {
    canvas_ = canvas;
    gpu_ = &gpu;
    theme_ = plain && theme.style ? &plainTheme_ : &theme;
    if (!palReady_ || !(theme == themeSeen_)) {
        pal_ = Palette::from(theme);
        themeSeen_ = theme;
        plainTheme_ = theme.plain();
        palReady_ = true;
    }
    now_ = now;
    ++frame_;
    windowRadius_ = windowRadius;
    w_ = w, h_ = h;
    ox_ = oy_ = 0;
    clip_ = {-1e9f, -1e9f, 2e9f, 2e9f};
    scopes_.clear();
    building_.clear();
    tips_.clear();
    later_.clear();
    movingKeys_.clear();
    moving_ = wake_ = follows_ = false;
    wakeAt_ = 0;
    if ((accessWanted_ != 0) != (log_ != nullptr)) log_ = accessWanted_ ? std::make_unique<AccessLog>() : nullptr;
    if (log_) {
        log_->clear();
        // Text is told where it is in the canvas's logical px: without the scale it began with.
        if (!canvas->getTotalMatrix().invert(&accessBase_)) accessBase_.reset();
    }
}

void Ui::end() {
    if (log_) ++log_->quiet;  // tips and pills over the content repeat it
    ox_ = oy_ = 0;
    clip_ = {-1e9f, -1e9f, 2e9f, 2e9f};
    drawRing();
    for (auto &f : later_) f();
    later_.clear();
    drawTip();
    live_.swap(building_);
    building_.clear();
    std::erase_if(eases_, [&](auto &kv) { return kv.second.frame != frame_; });
    std::erase_if(memos_, [&](auto &kv) { return kv.second.frame != frame_; });
    if (!lastClickId_.empty() && frame_ > lastClickFrame_) lastClickId_.clear();
    // Content that moved under a still pointer changes what it is over.
    const std::string before = hot_;
    rehover();
    if (hot_ != before) wake_ = true;
    canvas_ = nullptr;
}

Ui::Scope::Scope(Ui &ui, Box clip, float dx, float dy, bool clipCanvas) : ui_(ui), canvas_(clipCanvas && ui.canvas_) {
    ui_.scopes_.push_back({{ui_.ox_, ui_.oy_}, ui_.clip_});
    // The clip in canvas px, inside the one around it.
    const Box abs = clip.moved(ui_.ox_, ui_.oy_);
    const float x0 = std::max(abs.x, ui_.clip_.x), y0 = std::max(abs.y, ui_.clip_.y);
    const float x1 = std::min(abs.right(), ui_.clip_.right()), y1 = std::min(abs.bottom(), ui_.clip_.bottom());
    ui_.clip_ = {x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
    if (canvas_) {
        ui_.canvas_->save();
        ui_.canvas_->clipRect(clip.sk(), true);
        ui_.canvas_->translate(dx, dy);
    }
    ui_.ox_ += dx, ui_.oy_ += dy;
}

Ui::Scope::~Scope() {
    if (canvas_) ui_.canvas_->restore();
    ui_.ox_ = ui_.scopes_.back().first.fX;
    ui_.oy_ = ui_.scopes_.back().first.fY;
    ui_.clip_ = ui_.scopes_.back().second;
    ui_.scopes_.pop_back();
}

bool Ui::hit(const std::string &id, Box b, float radius, uint32_t flags) {
    Hit h;
    h.id = id;
    h.box = b.moved(ox_, oy_);
    h.clip = clip_;
    h.radius = radius;
    h.flags = flags;
    if (access()) {
        const Box &c = h.clip;
        const AccessLog::Rect at{h.box.x, h.box.y, h.box.w, h.box.h};
        log_->regions.push_back({id, at, {c.x, c.y, c.w, c.h}, flags, log_->groupAt(at), log_->order++});
    }
    building_.push_back(std::move(h));
    return hovered(id);
}

bool Ui::hitAlias(const std::string &id, Box b, float radius, const std::string &targetId, float targetX, float targetY) {
    Hit h;
    h.id = id;
    h.box = b.moved(ox_, oy_);
    h.clip = clip_;
    h.radius = radius;
    h.flags = kClick;
    h.alias = targetId;
    h.aliasX = targetX;
    h.aliasY = targetY;
    building_.push_back(std::move(h));
    return hovered(id);
}

// ── What assistive technology is told ──

void Ui::setAccess(bool on, AccessFor who) {
    const uint32_t want = on ? accessWanted_ | who : accessWanted_ & ~uint32_t(who);
    if (accessWanted_ == want) return;
    accessWanted_ = want;
    dirty_ = true;
}

void Ui::describe(const std::string &id, Box b, Access a, bool part) {
    if (!access()) return;
    const Box m = b.moved(ox_, oy_);
    const AccessLog::Rect at{m.x, m.y, m.w, m.h};
    log_->said.push_back({id, at, {clip_.x, clip_.y, clip_.w, clip_.h}, std::move(a), part, log_->groupAt(at), log_->order++});
}

void Ui::area(const char *key, const std::string &name, Box b) {
    if (!access() || b.w <= 0 || b.h <= 0) return;
    const Box m = b.moved(ox_, oy_);
    log_->groups.push_back({key, Role::Panel, name, -1, log_->order++, true, {m.x, m.y, m.w, m.h}});
}

void Ui::call(const std::string &id, const std::string &name, const std::string &says) {
    if (access()) log_->names[id] = {name, says};
}

std::vector<AccessNode> Ui::accessNodes() const {
    std::vector<AccessNode> nodes = log_ ? buildAccess(*log_, w_, h_) : std::vector<AccessNode>();
    if (focusable_) {
        // Only one has it: a plugin's field may still think so once Tab has left it
        const bool ringed = !focusKey_.empty() && std::any_of(nodes.begin(), nodes.end(), [&](const AccessNode &n) { return n.key == focusKey_; });
        for (AccessNode &n : nodes) {
            if (ringed) n.is.states &= ~uint32_t(kAccFocused);
            if ((n.is.states & kAccPressable) && !(n.is.states & kAccDisabled)) n.is.states |= kAccFocusable;
            if (!focusKey_.empty() && n.key == focusKey_) n.is.states |= kAccFocused;
        }
    }
    return nodes;
}

void Ui::setFocus(const std::string &key) {
    if (focusKey_ == key) return;
    focusKey_ = key;
    focusLost_ = false;  // known of this one with the next frame
    dirty_ = true;
}

void Ui::drawRing() {
    const std::string was = std::move(ringId_);
    ringId_.clear();
    focusLost_ = false;
    if (focusKey_.empty() || !log_) return;  // not noted yet: with the next frame
    std::string id = focusKey_.rfind("h:", 0) == 0 ? focusKey_.substr(2) : std::string();
    bool field = false;
    for (const AccessLog::Said &s : log_->said) {
        if (id.empty() ? "k:" + s.is.key != focusKey_ : s.id != id) continue;
        id = s.id;
        field = s.is.role == Role::Entry || s.is.role == Role::Password || s.is.role == Role::Terminal;
    }
    const Hit *h = nullptr;
    for (const Hit &b : building_)
        if (!id.empty() && b.id == id) h = &b;
    if (!h) {
        focusLost_ = true;
        return;
    }
    ringId_ = id;
    if (was != id) {
        ringSince_ = now_;
        wake_ = true;  // its tip, from the next frame on
    }
    if (field) return;  // it shows by itself that it has the keyboard
    const Box seen{std::max(h->clip.x, 0.f), std::max(h->clip.y, 0.f), std::min(h->clip.right(), w_) - std::max(h->clip.x, 0.f),
                   std::min(h->clip.bottom(), h_) - std::max(h->clip.y, 0.f)};
    if (seen.w <= 0 || seen.h <= 0) return;
    // Round it with a gap, on any ground it stands out from; inside it where the list or the window ends there.
    Box ring = h->box.inset(-3);
    float r = h->radius > 0 ? std::min(h->radius, std::min(h->box.w, h->box.h) / 2) + 3 : 7;
    if (ring.x < seen.x || ring.y < seen.y || ring.right() > seen.right() || ring.bottom() > seen.bottom()) {
        ring = h->box.inset(1);
        r = std::max(4.f, r - 4);
    }
    canvas_->save();
    canvas_->clipRect(seen.sk(), true);
    stroke(*this, ring.inset(-1), r + 1, 4, fade(pal_.surface, 0.85f));
    stroke(*this, ring, r, 2, pal_.primary);
    canvas_->restore();
}

Ui::Group::Group(Ui &ui, const char *key, Role role, const std::string &name) : ui_(ui), on_(ui.access()) {
    if (!on_) return;
    AccessLog &l = *ui_.log_;
    was_ = l.group;
    l.groups.push_back({key, role, name, l.group, l.order++, false, {}});
    l.group = int(l.groups.size()) - 1;
}

Ui::Group::~Group() {
    if (on_ && ui_.log_) ui_.log_->group = was_;
}

void Ui::noteText(const std::string &s, float x, float baseline, float w, float size) {
    if (!access() || !canvas_) return;
    const SkRect r = SkMatrix::Concat(accessBase_, canvas_->getTotalMatrix()).mapRect(SkRect::MakeXYWH(x, baseline - size * 0.95f, w, size * 1.25f));
    const auto from = log_->whole.find(s);
    const AccessLog::Rect at{r.x(), r.y(), r.width(), r.height()};
    log_->runs.push_back({from == log_->whole.end() ? s : from->second, at,
                          {clip_.x, clip_.y, clip_.w, clip_.h}, size, log_->groupAt(at), log_->order++, log_->heading, false});
    log_->heading = false;
}

void Ui::noteGlyph(const std::string &name, float cx, float cy, float size) {
    if (!access() || !canvas_) return;
    const SkRect r = SkMatrix::Concat(accessBase_, canvas_->getTotalMatrix()).mapRect(SkRect::MakeXYWH(cx - size / 2, cy - size / 2, size, size));
    // Its order isn't counted: a paragraph's lines follow each other whatever is drawn beside them.
    const AccessLog::Rect at{r.x(), r.y(), r.width(), r.height()};
    log_->runs.push_back({name, at, {clip_.x, clip_.y, clip_.w, clip_.h}, size, log_->groupAt(at),
                          log_->order, false, true});
}

void Ui::noteCut(const std::string &shown, const std::string &from) {
    if (access() && shown != from) log_->whole[shown] = from;
}

bool Ui::aim(const std::string &id, SkPoint *where, float along, const AccessRange &r) {
    const Hit *h = find(id);
    if (!h || aimed_.on) return false;
    aimed_ = {true, pointerIn_, px_, py_};
    // The middle of what can be seen of it: an app that finds its own drawing by place looks there too
    const float x0 = std::max(h->box.x, h->clip.x), x1 = std::min(h->box.right(), h->clip.right());
    const float y0 = std::max(h->box.y, h->clip.y), y1 = std::min(h->box.bottom(), h->clip.bottom());
    px_ = x1 > x0 ? (x0 + x1) / 2 : h->box.cx(), py_ = y1 > y0 ? (y0 + y1) / 2 : h->box.cy();
    if (along >= 0) {
        const float room = std::max(0.f, (r.vertical ? h->box.h : h->box.w) - 2 * r.inset);
        (r.vertical ? py_ : px_) = (r.vertical ? h->box.y : h->box.x) + r.inset + std::clamp(along, 0.f, 1.f) * room;
    }
    pointerIn_ = true;
    hot_ = id;
    if (where) *where = {px_, py_};
    return true;
}

void Ui::unaim() {
    if (!aimed_.on) return;
    px_ = aimed_.x, py_ = aimed_.y, pointerIn_ = aimed_.in;
    aimed_.on = false;
    active_.clear();
    holdPending_ = false;
    hot_.clear();
    rehover();
    dirty_ = true;
}

std::vector<Ui::Hit> Ui::takeHitsFrom(size_t mark) {
    if (mark >= building_.size()) return {};
    std::vector<Hit> out(std::make_move_iterator(building_.begin() + mark),
                         std::make_move_iterator(building_.end()));
    building_.erase(building_.begin() + mark, building_.end());
    return out;
}

void Ui::replayHits(const std::vector<Hit> &hits, Box clip, float dx, float dy) {
    const float cx0 = ox_ + clip.x, cy0 = oy_ + clip.y;
    const float cx1 = cx0 + clip.w, cy1 = cy0 + clip.h;
    const Box worldClip{std::max(clip_.x, cx0), std::max(clip_.y, cy0),
                        std::max(0.f, std::min(clip_.right(), cx1) - std::max(clip_.x, cx0)),
                        std::max(0.f, std::min(clip_.bottom(), cy1) - std::max(clip_.y, cy0))};
    for (const auto &h : hits) {
        Hit r = h;
        r.box = h.box.moved(ox_ + dx, oy_ + dy);
        if (r.box.bottom() <= worldClip.y || r.box.y >= worldClip.bottom()) continue;
        r.clip = worldClip;
        building_.push_back(std::move(r));
    }
}

float Ui::ease(const std::string &key, float target, const char *curve, bool firm, float durationScale) {
    auto [it, fresh] = eases_.try_emplace(key);
    Ease &e = it->second;
    e.frame = frame_;
    if (fresh) {
        e.anim = Anim(target);
        return target;
    }
    if (e.anim.target() != target) {
        if (durationScale == 1.f) {
            e.anim.set(target, theme_->curve(curve), firm, now_);
        } else {
            Motion m = theme_->curve(curve);
            m.duration = int(float(m.duration) * durationScale);
            m.firmDuration = int(float(m.firmDuration) * durationScale);
            e.anim.set(target, m, firm, now_);
        }
    }
    if (e.anim.moving(now_)) {
        moving_ = true;
        movingKeys_.push_back(key);
    }
    return e.anim.at(now_);
}

float Ui::easeHero(const std::string &key, float target) {
    auto [it, fresh] = eases_.try_emplace(key);
    Ease &e = it->second;
    e.frame = frame_;
    if (fresh) {
        e.anim = Anim(target);
        return target;
    }
    const auto &motion = theme_->motion();
    const auto hero = motion.find("hero");
    const float omega = hero != motion.end() && hero->second.omega > 0 ? hero->second.omega : 14.142136f;
    e.anim.setSpring(target, omega, now_);
    if (e.anim.moving(now_)) {
        moving_ = true;
        movingKeys_.push_back(key);
    }
    return e.anim.at(now_);
}

float Ui::easeLinear(const std::string &key, float target, float ms) {
    auto [it, fresh] = eases_.try_emplace(key);
    Ease &e = it->second;
    e.frame = frame_;
    if (fresh) {
        e.anim = Anim(target);
        return target;
    }
    if (e.anim.target() != target) {
        Motion m;
        m.curve = m.firmCurve = {0, 0, 1, 1, 1, 1};
        m.duration = m.firmDuration = int(ms);
        e.anim.set(target, m, false, now_);
    }
    if (e.anim.moving(now_)) {
        moving_ = true;
        movingKeys_.push_back(key);
    }
    return e.anim.at(now_);
}

void Ui::snap(const std::string &key, float v) {
    Ease &e = eases_[key];
    e.frame = frame_;
    e.anim = Anim(v);
}

Ui::Memo &Ui::memo(const std::string &key) {
    MemoSlot &m = memos_[key];
    m.frame = frame_;
    return m.memo;
}

Ui::Origin *Ui::origin(const std::string &key) {
    if (!sliderOrigins_) return nullptr;
    return &origins_[key];
}

void Ui::tip(const std::string &id, const std::string &text, TipSide side) {
    if (!text.empty() && access()) log_->tips[id] = text;
    if (text.empty() || !(hovered(id) || ringed(id))) return;
    const Hit *h = nullptr;
    for (const Hit &b : building_)
        if (b.id == id) h = &b;
    if (!h) return;
    tips_.push_back({id, text, h->box, side, hovered(id) ? hotSince_ : ringSince_});
}

void Ui::drawTip() {
    if (tips_.empty() || !canvas_) return;
    const Tip &t = tips_.back();
    const uint64_t since = now_ > t.since ? now_ - t.since : 0;
    const float shown = ease("tip#" + t.id, since >= kTipDelay ? 1.f : 0.f, "fade");
    if (since < kTipDelay) {
        wakeIn(kTipDelay - since);
        return;
    }
    if (shown <= 0.01f) return;
    // A small dark box beside the region: a pill for one line, a card for more.
    std::vector<std::string> lines;
    for (size_t at = 0; lines.size() < 6;) {
        const size_t nl = t.text.find('\n', at);
        lines.push_back(t.text.substr(at, nl == std::string::npos ? std::string::npos : nl - at));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    const Font tf = type::labelMedium, bf = type::bodySmall;
    constexpr float kLine = 17, kMaxW = 320;
    // Lines past the width wrap at spaces (the title only elides).
    {
        std::vector<std::string> wrapped;
        for (size_t i = 0; i < lines.size() && wrapped.size() < 10; ++i) {
            if (i == 0 || textWidth(*this, lines[i], bf) <= kMaxW) {
                wrapped.push_back(lines[i]);
                continue;
            }
            std::string cur;
            size_t at = 0;
            const std::string &l = lines[i];
            while (at <= l.size() && wrapped.size() < 10) {
                size_t sp = l.find(' ', at);
                if (sp == std::string::npos) sp = l.size();
                const std::string word = l.substr(at, sp - at);
                const std::string tryLine = cur.empty() ? word : cur + " " + word;
                if (!cur.empty() && textWidth(*this, tryLine, bf) > kMaxW) {
                    wrapped.push_back(cur);
                    cur = word;
                } else {
                    cur = tryLine;
                }
                at = sp + 1;
            }
            if (!cur.empty() && wrapped.size() < 10) wrapped.push_back(cur);
        }
        lines.swap(wrapped);
    }
    float tw = 0;
    for (size_t i = 0; i < lines.size(); ++i) tw = std::max(tw, textWidth(*this, lines[i], i ? bf : tf));
    tw = std::min(tw, kMaxW);
    const float w = tw + 16, h = lines.size() == 1 ? 24.f : 10 + kLine * float(lines.size());
    float x = 0, y = 0;
    auto place = [&](TipSide s) {
        switch (s) {
        case TipSide::Above: x = t.box.cx() - w / 2, y = t.box.y - h - 6; return y >= 4;
        case TipSide::Below: x = t.box.cx() - w / 2, y = t.box.bottom() + 6; return y + h <= h_ - 4;
        case TipSide::Right: x = t.box.right() + 8, y = t.box.cy() - h / 2; return x + w <= w_ - 4;
        case TipSide::Left: x = t.box.x - w - 8, y = t.box.cy() - h / 2; return x >= 4;
        }
        return false;
    };
    const TipSide other = t.side == TipSide::Above ? TipSide::Below
                          : t.side == TipSide::Below ? TipSide::Above
                          : t.side == TipSide::Right ? TipSide::Left
                                                     : TipSide::Right;
    if (!place(t.side) && !place(other)) place(t.side);
    x = std::clamp(x, 4.f, std::max(4.f, w_ - w - 4));
    y = std::clamp(y, 4.f, std::max(4.f, h_ - h - 4));
    const float r = lines.size() == 1 ? radiusSm : radiusSm + 2;
    fill(*this, {x, y, w, h}, r, {0.08f, 0.08f, 0.09f, 0.92f * shown});
    if (lines.size() == 1) {
        text(*this, elided(*this, lines[0], tf, tw + 1), x + w / 2, midBaseline(*this, tf, y, h), tf, {1, 1, 1, shown}, Align::Center);
        return;
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        const Font f = i ? bf : tf;
        text(*this, elided(*this, lines[i], f, tw + 1), x + 8, midBaseline(*this, f, y + 5 + kLine * float(i), kLine), f,
             {1, 1, 1, (i ? 0.72f : 1.f) * shown});
    }
}

// ── Input ──

const Ui::Hit *Ui::find(const std::string &id) const {
    for (auto it = live_.rbegin(); it != live_.rend(); ++it)
        if (it->id == id) return &*it;
    return nullptr;
}

const Ui::Hit *Ui::topHit(float x, float y, uint32_t want) const {
    for (auto it = live_.rbegin(); it != live_.rend(); ++it) {
        const Hit &h = *it;
        if (!(h.flags & want)) continue;
        if (!h.box.contains(x, y) || !h.clip.contains(x, y)) continue;
        // Outside the rounded corners isn't over it.
        if (h.radius > 0) {
            const float r = std::min(h.radius, std::min(h.box.w, h.box.h) / 2);
            const float qx = std::max({h.box.x + r - x, 0.f, x - (h.box.right() - r)});
            const float qy = std::max({h.box.y + r - y, 0.f, y - (h.box.bottom() - r)});
            if (qx > 0 && qy > 0 && qx * qx + qy * qy > r * r) continue;
        }
        return &h;
    }
    return nullptr;
}

std::string Ui::topAt(float x, float y, uint32_t want) const {
    const Hit *h = topHit(x, y, want);
    return h ? h->id : std::string();
}

void Ui::rehover() {
    std::string next;
    if (pointerIn_) next = topAt(px_, py_, kClick | kRightClick | kDrag | kHold | kTrack);
    if (next.empty() == false) {
        // A region that draws no hover isn't hovered (it still takes the press).
        const Hit *h = find(next);
        if (h && (h->flags & kNoHover)) next = "#" + next;  // pressable, unhovered
    }
    if (next != hot_) {
        hot_ = next;
        hotSince_ = now_;
        dirty_ = true;
    }
}

bool Ui::pointerMove(double x, double y) {
    px_ = float(x), py_ = float(y);
    pointerIn_ = true;
    pointed_ = this;
    const std::string before = hot_;
    rehover();
    bool repaint = !touchOnly_ && (hot_ != before || (follows_ && !hot_.empty()));
    // Over a slider (a drag region), what it draws follows the pointer (SeekBar's and
    // LevelSlider's hover preview): every move repaints.
    if (!touchOnly_ && !hot_.empty() && !repaint)
        if (const Hit *h = find(hot_); h && (h->flags & (kDrag | kTrack))) repaint = true;
    if (!active_.empty()) {
        if (!dragMoved_ && (std::fabs(px_ - pressX_) > kDragSlop || std::fabs(py_ - pressY_) > kDragSlop)) dragMoved_ = true;
        if (const Hit *h = find(active_); h && (h->flags & kDrag)) repaint = true;
    }
    if (repaint) dirty_ = true;
    return repaint;
}

uint32_t Ui::grabOf(uint32_t flags) {
    if (flags & (kGrab | kGrabX)) return flags & (kGrab | kGrabX);
    return (flags & (kClick | kRightClick | kDrag | kHold | kDrop | kWheel | kNoHover)) == kDrag ? kGrab : 0;
}

bool Ui::grabs() const {
    const Hit *h = topHit(px_, py_, kClick | kRightClick | kDrag | kHold | kTrack);
    return h && grabOf(h->flags);
}

Ui::TouchArea::Kind Ui::touchGrabAt(double x, double y, float titleH) const {
    const Hit *h = topHit(float(x), float(y), kClick | kRightClick | kDrag | kHold | kTrack);
    if (h) {
        const uint32_t g = grabOf(h->flags);
        return (g & kGrabX) ? TouchArea::Sideways : g ? TouchArea::Any : TouchArea::No;
    }
    if (titleH > 0 && y >= 0 && y < titleH) return TouchArea::Any;
    return TouchArea::No;
}

std::vector<Ui::TouchArea> Ui::touchAreas(float titleH, const std::function<bool(const std::string &)> &under) const {
    std::vector<TouchArea> out;
    if (titleH > 0) out.push_back({TouchArea::Any, 0, 0, int(std::ceil(w_)), int(titleH)});
    for (const Hit &h : live_) {
        if (!(h.flags & (kClick | kRightClick | kDrag | kHold | kTrack)) || (under && under(h.id))) continue;
        const float l = std::max(h.box.x, h.clip.x), t = std::max(h.box.y, h.clip.y);
        const float r = std::min(h.box.right(), h.clip.right()), b = std::min(h.box.bottom(), h.clip.bottom());
        if (r <= l || b <= t) continue;
        const int x = int(std::floor(l)), y = int(std::floor(t));
        const uint32_t g = grabOf(h.flags);
        const TouchArea a{g & kGrabX ? TouchArea::Sideways : g ? TouchArea::Any : TouchArea::No, x, y, int(std::ceil(r)) - x, int(std::ceil(b)) - y};
        const auto meets = [&](const TouchArea &o) {
            return o.kind != TouchArea::No && a.x < o.x + o.w && o.x < a.x + a.w && a.y < o.y + o.h && o.y < a.y + a.h;
        };
        if (g || std::any_of(out.begin(), out.end(), meets)) out.push_back(a);
    }
    return out;
}

void Ui::pointerLeave() {
    pointerIn_ = false;
    if (pointed_ == this) pointed_ = nullptr;
    if (!hot_.empty()) dirty_ = true;
    hot_.clear();
}

Event Ui::eventFor(Event::Kind kind, const Hit &h, uint32_t button) const {
    Event e;
    e.kind = kind;
    e.id = h.id;
    e.button = button;
    e.x = px_ - h.box.x, e.y = py_ - h.box.y;
    e.w = h.box.w, e.h = h.box.h;
    return e;
}

Event Ui::press(uint32_t button) {
    holdPending_ = holdFired_ = false;
    dragMoved_ = false;
    // A no-hover region shows as "#id" in hot_.
    std::string id = hot_.size() > 1 && hot_[0] == '#' ? hot_.substr(1) : hot_;
    const Hit *h = id.empty() ? nullptr : find(id);
    if (!h) return {};
    const bool left = button == kLeftButton, right = button == kRightButton;
    if (!(left || (right && (h->flags & kRightClick)))) return {};
    active_ = id;
    activeButton_ = button;
    pressX_ = px_, pressY_ = py_;
    dirty_ = true;
    holdPending_ = left && (h->flags & kHold);
    pendingAlias_.clear();
    if (!h->alias.empty()) {
        if (const Hit *t = find(h->alias)) {
            pendingAlias_ = t->id;
            pendingAliasX_ = h->aliasX, pendingAliasY_ = h->aliasY;
            pendingAliasW_ = t->box.w, pendingAliasH_ = t->box.h;
            Event e;
            e.kind = Event::Press;
            e.id = pendingAlias_;
            e.button = button;
            e.x = pendingAliasX_, e.y = pendingAliasY_;
            e.w = pendingAliasW_, e.h = pendingAliasH_;
            return e;
        }
        return {};
    }
    // Lock origin synchronously on Press (covers fast clicks and KeyNav Press+Release before next paint).
    if (sliderOrigins_) {
        auto lockKey = [&](const std::string &k) {
            if (auto it = origins_.find(k); it != origins_.end() && it->second.set && !it->second.locked) it->second.locked = true;
        };
        lockKey(id);
        if (const size_t tk = id.rfind("/tick/"); tk != std::string::npos) lockKey(id.substr(0, tk));
    }
    return eventFor(Event::Press, *h, button);
}

Event Ui::drag() const {
    if (active_.empty()) return {};
    const Hit *h = find(active_);
    if (!h || !(h->flags & kDrag)) return {};
    return eventFor(Event::Drag, *h, activeButton_);
}

Event Ui::hold() {
    holdPending_ = false;
    if (active_.empty() || dragMoved_) return {};
    const Hit *h = find(active_);
    const std::string over = hot_.size() > 1 && hot_[0] == '#' ? hot_.substr(1) : hot_;
    if (!h || over != active_) return {};
    holdFired_ = true;
    dirty_ = true;
    return eventFor(Event::Hold, *h, activeButton_);
}

Event Ui::release(uint32_t button) {
    if (active_.empty() || button != activeButton_) return {};
    const std::string id = active_;
    active_.clear();
    holdPending_ = false;
    dirty_ = true;
    // Deliver alias Release even if the origin marker hid itself on the frame after Press.
    if (!pendingAlias_.empty()) {
        Event e;
        e.kind = Event::Release;
        e.id = std::move(pendingAlias_);
        pendingAlias_.clear();
        e.button = button;
        e.x = pendingAliasX_, e.y = pendingAliasY_;
        e.w = pendingAliasW_, e.h = pendingAliasH_;
        return e;
    }
    const Hit *h = find(id);
    if (!h) return {};
    if (h->flags & kDrag) return eventFor(Event::Release, *h, button);
    const std::string over = hot_.size() > 1 && hot_[0] == '#' ? hot_.substr(1) : hot_;
    if (holdFired_ || over != id) return {};
    lastClickId_ = id;
    lastClickX_ = px_;
    lastClickY_ = py_;
    lastClickFrame_ = frame_;
    return eventFor(Event::Click, *h, button);
}

bool Ui::lastClickIn(Box b, SkPoint *out) const {
    if (!lastClickId_.empty() && lastClickFrame_ + 1 >= frame_) {
        const float lx = lastClickX_ - ox_, ly = lastClickY_ - oy_;
        if (b.contains(lx, ly)) {
            if (out) *out = {lx, ly};
            return true;
        }
    } else if (!active_.empty()) {
        const float lx = pressX_ - ox_, ly = pressY_ - oy_;
        if (b.contains(lx, ly)) {
            if (out) *out = {lx, ly};
            return true;
        }
    }
    return false;
}

std::string Ui::under(uint32_t flags) const { return pointerIn_ ? topAt(px_, py_, flags) : std::string(); }

Event Ui::underEvent(uint32_t flags) const {
    const Hit *h = pointerIn_ ? topHit(px_, py_, flags) : nullptr;
    return h ? eventFor(Event::None, *h, 0) : Event{};
}

void Ui::cancelPress() {
    active_.clear();
    pendingAlias_.clear();
    holdPending_ = holdFired_ = dragMoved_ = false;
    dirty_ = true;
}

void Ui::reset() {
    hot_.clear();
    active_.clear();
    pendingAlias_.clear();
    lastClickId_.clear();
    holdPending_ = holdFired_ = dragMoved_ = false;
    live_.clear();
    eases_.clear();
    memos_.clear();
    origins_.clear();
    focusKey_.clear();
    ringId_.clear();
    focusLost_ = false;
    dirty_ = true;
}

}  // namespace stillwater::ui::kit
