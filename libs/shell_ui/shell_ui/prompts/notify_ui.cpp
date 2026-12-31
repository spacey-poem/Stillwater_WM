#include "shell_ui/prompts/notify_ui.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

namespace {
// NotificationCard.qml: 16 px in, 14 px down; rows 8 apart; an image 44 px.
constexpr float kPadX = 16, kPadY = 14, kRowGap = 8, kHeadH = 24, kImg = 44, kImgGap = 12;
constexpr float kBannerW = 400, kBannerGap = 10;
constexpr int kTickMs = 100, kLeaveMs = 420;
constexpr uint32_t kEscape = 0xff1b, kDelete = 0xffff, kKpDelete = 0xff9f, kHome = 0xff50, kLeft = 0xff51, kUp = 0xff52, kRight = 0xff53, kDown = 0xff54, kEnd = 0xff57;
constexpr Font kApp{11, 400}, kSummary{14, 600}, kBody{13, 400};

std::string pct(const std::string &p) {
    std::string o = "file://";
    for (char c : p) {
        if (c == '%') o += "%25";
        else o += c;
    }
    return o;
}

// The body's paragraphs wrapped to `w`, at most `maxLines` lines in all (0: all), the last elided.
std::vector<std::string> bodyLines(Ui &ui, const std::string &body, float w, int maxLines) {
    std::vector<std::string> out;
    const int cap = maxLines > 0 ? maxLines : 100000;
    size_t at = 0;
    while (at <= body.size() && int(out.size()) < cap) {
        size_t nl = body.find('\n', at);
        const std::string para = body.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        const int room = cap - int(out.size());
        std::vector<std::string> ls = wrap(ui, para, kBody, w, room);
        if (ls.empty()) ls.push_back("");
        for (auto &l : ls) out.push_back(std::move(l));
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    if (int(out.size()) > cap) out.resize(size_t(cap));
    return out;
}

struct Layout {
    float textW = 0, headY = 0, mainY = 0, mainH = 0, actionsY = 0, actionsH = 0, total = 0;
    std::vector<std::string> summary, body;
    std::vector<std::pair<float, float>> pills;  // x, y of each action (card-relative, width in PillSpec)
    std::vector<float> pillW;
    bool image = false;
};

Layout layoutOf(Ui &ui, const NoteCard &c, float width, int maxBody, bool image) {
    Layout L;
    L.image = image;
    const float inner = width - 2 * kPadX;
    L.textW = inner - (image ? kImg + kImgGap : 0);
    L.headY = kPadY;
    L.mainY = kPadY + kHeadH + kRowGap;
    if (!c.summary.empty()) L.summary = wrap(ui, c.summary, kSummary, L.textW, 2);
    if (!c.body.empty()) L.body = bodyLines(ui, c.body, L.textW, maxBody);
    const float sh = float(L.summary.size()) * lineHeight(ui, kSummary), bh = float(L.body.size()) * lineHeight(ui, kBody);
    const float textH = sh + bh + (sh > 0 && bh > 0 ? 3.f : 0.f);
    L.mainH = std::max(textH, image ? kImg : 0.f);
    float y = L.mainY + L.mainH;
    if (!c.actions.empty()) {
        y += kRowGap + 2;
        L.actionsY = y;
        float x = 0, row = 0;
        for (const auto &a : c.actions) {
            PillSpec ps;
            ps.text = a.text, ps.variant = PillVariant::Tonal;
            const float pw = pillWidth(ui, ps);
            if (x > 0 && x + pw > inner) x = 0, row += pillHeight(ps) + 8;
            L.pills.push_back({kPadX + x, row});
            L.pillW.push_back(pw);
            x += pw + 8;
            L.actionsH = row + pillHeight(ps);
        }
        y += L.actionsH;
    }
    L.total = y + kPadY;
    return L;
}

}  // namespace

NoteCard makeCard(const svc::NoteItem &it, const std::string &iconFile) {
    NoteCard c;
    c.id = it.note.id;
    c.app = it.note.appName;
    c.summary = it.note.summary;
    c.body = svc::NotifyStore::plainBody(it.note.body);
    c.time = svc::NotifyStore::timeOf(it.timestamp);
    c.imageFile = it.imageFile;
    c.iconFile = iconFile;
    c.urgency = it.note.urgency;
    for (const auto &a : it.note.actions) {
        if (a.key == "default") c.hasDefault = true;
        else c.actions.push_back(a);
    }
    return c;
}

sk_sp<SkImage> NotifyImages::get(const std::string &file) {
    if (file.empty() || file[0] != '/') return nullptr;
    auto it = cache_.find(file);
    if (it != cache_.end()) return it->second;
    if (cache_.size() > 64) cache_.clear();
    sk_sp<SkImage> img = loadArt(pct(file), 88);
    cache_[file] = img;
    return img;
}

float cardHeight(Ui &ui, NotifyImages &imgs, const NoteCard &c, float width, int maxBody) {
    return layoutOf(ui, c, width, maxBody, imgs.get(c.imageFile) != nullptr).total;
}

float drawCard(Ui &ui, NotifyImages &imgs, const std::string &id, float x, float y, float width, const NoteCard &c, int maxBody, Rgba fillColor) {
    const Palette &P = ui.pal();
    sk_sp<SkImage> pic = imgs.get(c.imageFile);
    const Layout L = layoutOf(ui, c, width, maxBody, pic != nullptr);
    const Box b{x, y, width, L.total};
    const float radius = ui.windowRadius();
    const bool urgent = c.urgency == 2;
    rect(ui, b, radius, fillColor, urgent ? 1.5f : 1.f, urgent ? P.errorColor : P.outlineVariant);
    // Behind the content: the rest of the card activates it.
    stateLayer(ui, id + "/card", b, radius, P.colorOnSurface);

    // App icon, name and time, ×.
    const float cy = y + L.headY + kHeadH / 2;
    if (sk_sp<SkImage> icon = imgs.get(c.iconFile)) {
        SkCanvas *cv = ui.canvas();
        cv->save();
        cv->clipRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(x + kPadX, cy - 9, 18, 18), 4, 4), true);
        cv->drawImageRect(icon, SkRect::MakeXYWH(x + kPadX, cy - 9, 18, 18), SkSamplingOptions(SkFilterMode::kLinear));
        cv->restore();
    } else {
        glyph(ui, "notifications", x + kPadX + 9, cy, 16, P.colorOnSurfaceVariant);
    }
    const std::string head = c.app + (c.time.empty() ? "" : "  ·  " + c.time);
    label(ui, head, {x + kPadX + 26, y + L.headY, width - 2 * kPadX - 26 - kHeadH - 8, kHeadH}, kApp, P.colorOnSurfaceVariant);
    IconButtonSpec xs;
    xs.icon = "close", xs.size = 24, xs.iconSize = 16;
    iconButton(ui, id + "/x", x + width - kPadX - 24, y + L.headY, xs);
    if (ui.access()) {
        std::string says = c.app + (c.time.empty() ? "" : ", " + c.time);
        if (!c.body.empty()) says += ", " + c.body;
        ui.describe(id + "/card", b, {.role = Role::ListItem, .name = c.summary.empty() ? c.app : c.summary, .description = says});
        ui.describe(id + "/x", {x + width - kPadX - 24, y + L.headY, 24, 24}, {.role = Role::Button, .name = "Dismiss"});
    }

    // Image, summary and body.
    float tx = x + kPadX;
    if (pic) {
        const Box ib{x + kPadX, y + L.mainY, kImg, kImg};
        SkCanvas *cv = ui.canvas();
        cv->save();
        cv->clipRRect(SkRRect::MakeRectXY(ib.sk(), 12, 12), true);
        cv->drawImageRect(pic, ib.sk(), SkSamplingOptions(SkFilterMode::kLinear));
        cv->restore();
        tx += kImg + kImgGap;
    }
    float ty = y + L.mainY;
    if (!L.summary.empty()) {
        ty = lines(ui, L.summary, tx, ty + (lineHeight(ui, kSummary) + 0.f) * 0.8f, lineHeight(ui, kSummary), kSummary, P.colorOnSurface);
        ty -= 0.f;
    }
    if (!L.body.empty()) {
        const float first = (L.summary.empty() ? y + L.mainY : ty + 3) + lineHeight(ui, kBody) * 0.8f;
        lines(ui, L.body, tx, first, lineHeight(ui, kBody), kBody, P.colorOnSurfaceVariant);
    }

    // The app's actions.
    for (size_t i = 0; i < c.actions.size(); ++i) {
        PillSpec ps;
        ps.text = c.actions[i].text, ps.variant = PillVariant::Tonal;
        ps.width = L.pillW[i];
        pillButton(ui, id + "/a" + std::to_string(i), x + L.pills[i].first, y + L.actionsY + L.pills[i].second, ps);
    }
    return L.total;
}

bool cardAction(const Event &e, const NoteCard &c, NotifyAction &out) {
    if (e.kind != Event::Click) return false;
    const std::string id = "c" + std::to_string(c.id);
    if (e.id.compare(0, id.size() + 1, id + "/") != 0) return false;
    const std::string rest = e.id.substr(id.size() + 1);
    out = {};
    out.id = c.id;
    if (rest == "card") out.kind = NotifyAction::Activate;
    else if (rest == "x") out.kind = NotifyAction::Dismiss;
    else if (rest.size() > 1 && rest[0] == 'a') {
        const size_t n = size_t(std::atoi(rest.c_str() + 1));
        if (n >= c.actions.size()) return false;
        out.kind = NotifyAction::Invoke, out.key = c.actions[n].key;
    } else return false;
    return true;
}

// ───────────────────────────── banners ─────────────────────────────

NotifyBanners::NotifyBanners(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

NotifyBanners::~NotifyBanners() {
    if (tick_) host_.timerCancel(tick_);
    for (auto &c : cards_) destroy(*c);
}

void NotifyBanners::destroy(Card &c) {
    if (!c.canvas) return;
    gpu_.forget(c.canvas);
    host_.nodeDestroy(c.canvas);
    c.canvas = 0;
}

float NotifyBanners::measure(const NoteCard &c) {
    SkBitmap bm;
    bm.allocN32Pixels(1, 1);
    SkCanvas cv(bm);
    measure_.begin(&cv, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kBannerW, 100);
    const float h = cardHeight(measure_, images_, c, kBannerW, 5);
    measure_.end();
    return h;
}

void NotifyBanners::makeCanvas(Card &c) {
    c.canvas = host_.nodeCreate(MS_NODE_CANVAS);
    if (!c.canvas) return;
    const float x = std::round((float(cfg_.screenWidth) - kBannerW) / 2);
    host_.nodeSet(c.canvas, Node().screen().rect(int32_t(x), int32_t(c.y - 24), int32_t(kBannerW), int32_t(c.h)).radius(cfg_.radius)
                                .z(cfg_.z).material(MS_MATERIAL_NONE).rim(true).shadow(true).catchPointer(true).opacity(0.f).instant());
    host_.canvasSize(c.canvas, int32_t(std::round(kBannerW * float(cfg_.scale))), int32_t(std::round(c.h * float(cfg_.scale))), false);
    host_.canvasDamage(c.canvas);
}

void NotifyBanners::damage(Card &c) {
    if (c.canvas) host_.canvasDamage(c.canvas);
}

// Every live card in its slot: the stack top down, in arrival order.
void NotifyBanners::layout(bool animate) {
    const float x = std::round((float(cfg_.screenWidth) - kBannerW) / 2);
    float y = std::max(cfg_.top + 8.f, cfg_.reservedTop > 0 ? cfg_.reservedTop + 10.f : 0.f);
    for (auto &up : cards_) {
        Card &c = *up;
        if (c.leaving || !c.canvas) continue;
        c.y = y;
        Node n;
        n.screen().rect(int32_t(x), int32_t(y), int32_t(kBannerW), int32_t(c.h)).opacity(1.f);
        if (animate) n.curve(MS_CURVE_WINDOW_MORPH);
        else n.instant();
        host_.nodeSet(c.canvas, n);
        y += c.h + kBannerGap;
    }
}

void NotifyBanners::show(const NoteCard &note, bool replaced, int timeoutMs, bool persistent, const svc::NotifySettings &s) {
    set_ = s;
    if (replaced) {
        for (auto &up : cards_) {
            if (up->note.id != note.id || up->leaving) continue;
            up->note = note;
            const float h = measure(note);
            if (std::fabs(h - up->h) > 0.5f) {
                up->h = h;
                host_.canvasSize(up->canvas, int32_t(std::round(kBannerW * float(cfg_.scale))), int32_t(std::round(h * float(cfg_.scale))), false);
                layout(true);
            }
            damage(*up);
            return;
        }
        for (auto &w : waiting_)
            if (w.first.id == note.id) {
                w.first = note;
                return;
            }
        return;  // not on screen any more: an update stays quiet
    }
    int live = 0;
    float used = 0;
    for (auto &up : cards_)
        if (!up->leaving) ++live, used += up->h + kBannerGap;
    const float room = float(cfg_.screenHeight) - std::max(cfg_.top + 8.f, cfg_.reservedTop + 10.f) - 10.f;
    const float h = measure(note);
    if (live >= set_.maxBanners || used + h > room) {
        waiting_.push_back({note, {timeoutMs, persistent}});
        return;
    }
    auto up = std::make_unique<Card>();
    up->note = note;
    up->h = h;
    up->timeoutMs = timeoutMs;
    up->persistent = persistent;
    up->shownAt = host_.timeMs();
    up->y = 0;
    cards_.push_back(std::move(up));
    Card &c = *cards_.back();
    makeCanvas(c);
    layout(true);
    if (!tick_) tick_ = host_.timerStart(kTickMs, true);
}

void NotifyBanners::leave(Card &c) {
    if (c.leaving) return;
    c.leaving = true;
    c.leftAt = host_.timeMs();
    c.ui.pointerLeave();
    if (c.canvas) {
        const float x = std::round((float(cfg_.screenWidth) - kBannerW) / 2);
        host_.nodeSet(c.canvas, Node().screen().rect(int32_t(x), int32_t(c.y - c.h - 12), int32_t(kBannerW), int32_t(c.h)).opacity(0.f)
                                    .catchPointer(false).curve(MS_CURVE_WINDOW_MORPH));
    }
    layout(true);
}

void NotifyBanners::withdraw(uint32_t id) {
    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(), [&](auto &w) { return w.first.id == id; }), waiting_.end());
    for (auto &up : cards_)
        if (up->note.id == id) leave(*up);
}

void NotifyBanners::promote() {
    while (!waiting_.empty()) {
        int live = 0;
        float used = 0;
        for (auto &up : cards_)
            if (!up->leaving) ++live, used += up->h + kBannerGap;
        const float room = float(cfg_.screenHeight) - std::max(cfg_.top + 8.f, cfg_.reservedTop + 10.f) - 10.f;
        auto next = waiting_.front();
        if (live >= set_.maxBanners || used + measure(next.first) > room) return;
        waiting_.erase(waiting_.begin());
        show(next.first, false, next.second.first, next.second.second, set_);
    }
}

void NotifyBanners::closeAll() {
    waiting_.clear();
    for (auto &up : cards_) leave(*up);
}

void NotifyBanners::update(const NotifyConfig &cfg, const svc::NotifySettings &s) {
    const bool redo = !(cfg == cfg_);
    cfg_ = cfg;
    set_ = s;
    if (!redo) return;
    for (auto &up : cards_) {
        if (!up->canvas) continue;
        host_.nodeSet(up->canvas, Node().z(cfg_.z).radius(cfg_.radius).instant());
        host_.canvasSize(up->canvas, int32_t(std::round(kBannerW * float(cfg_.scale))), int32_t(std::round(up->h * float(cfg_.scale))), false);
        host_.canvasDamage(up->canvas);
    }
    layout(false);
}

NotifyBanners::Card *NotifyBanners::at(double x, double y) {
    const float cx = std::round((float(cfg_.screenWidth) - kBannerW) / 2);
    for (auto &up : cards_)
        if (!up->leaving && x >= cx && x < cx + kBannerW && y >= up->y && y < up->y + up->h) return up.get();
    return nullptr;
}

void NotifyBanners::pointer(double x, double y) {
    px_ = x, py_ = y;
    const float cx = std::round((float(cfg_.screenWidth) - kBannerW) / 2);
    Card *over = at(x, y);
    for (auto &up : cards_) {
        Card &c = *up;
        if (c.leaving) continue;
        const bool on = &c == over;
        if (on) c.ui.pointerMove(x - cx, y - c.y);
        else if (c.hovered || c.ui.pointerIn()) c.ui.pointerLeave();
        c.hovered = on;
        if (c.ui.takeDirty()) damage(c);
    }
}

bool NotifyBanners::button(uint32_t button, bool pressed) {
    Card *c = at(px_, py_);
    if (pressed) {
        if (!c) return false;
        c->ui.press(button);
        c->ui.takeDirty();
        damage(*c);
        return true;
    }
    // A release ends the press that began on a card, wherever it is now.
    for (auto &up : cards_) {
        Card &k = *up;
        if (k.leaving) continue;
        const Event e = k.ui.release(button);
        NotifyAction a;
        const bool mine = &k == c;
        if (e.kind == Event::Click && cardAction(e, k.note, a)) {
            if (handler_) handler_(a);
            return true;
        }
        if (k.ui.takeDirty()) damage(k);
        if (mine) return true;
    }
    return false;
}

bool NotifyBanners::owns(ms_handle node) const {
    for (auto &up : cards_)
        if (up->canvas == node) return true;
    return false;
}

bool NotifyBanners::timer(ms_handle t) {
    if (!t || t != tick_) return false;
    const uint64_t now = host_.timeMs();
    bool changed = false;
    for (auto &up : cards_) {
        Card &c = *up;
        if (c.leaving) continue;
        if (c.hovered) {
            c.shownAt += kTickMs;  // hovering pauses it
            continue;
        }
        if (c.persistent) continue;
        const uint64_t life = c.timeoutMs > 0 ? uint64_t(c.timeoutMs) : uint64_t(set_.bannerTimeout) * 1000;
        if (now - c.shownAt >= life) leave(c), changed = true;
    }
    for (size_t i = 0; i < cards_.size();) {
        Card &c = *cards_[i];
        if (c.leaving && now - c.leftAt >= uint64_t(kLeaveMs)) {
            destroy(c);
            cards_.erase(cards_.begin() + long(i));
            changed = true;
        } else ++i;
    }
    if (changed) promote();
    if (cards_.empty() && waiting_.empty()) host_.timerCancel(tick_), tick_ = 0;
    return true;
}

void NotifyBanners::paint(ms_handle node, const ms_canvas_target &t) {
    for (auto &up : cards_) {
        Card &c = *up;
        if (c.canvas != node) continue;
        Gpu::Painting painting(gpu_, c.canvas, t);
        if (!painting.canvas()) return;
        SkCanvas *cv = painting.canvas();
        cv->save();
        cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
        const float s = float(t.width) / kBannerW;
        cv->scale(s, s);
        c.ui.begin(cv, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kBannerW, c.h);
        drawCard(c.ui, images_, "c" + std::to_string(c.note.id), 0, 0, kBannerW, c.note, 5, c.ui.pal().windowCard);
        c.ui.end();
        cv->restore();
        painting.done();
        if (c.ui.moving()) host_.canvasDamage(c.canvas);
        return;
    }
}

// ───────────────────────────── the center ─────────────────────────────

namespace {
constexpr float kPanelW = 420, kPanelH = 560, kHeaderH = 56, kListPad = 12, kListGap = 10, kGap = 8;
constexpr uint32_t kCenterCloseMs = 400;
}  // namespace

NotifyCenter::NotifyCenter(const Host &host, Gpu &gpu)
    : host_(host), gpu_(gpu), heroSheet_(host),
      keys_(host, ui_, {"list", "head"}, "list",
            {.button = [this](uint32_t b, bool down) { down ? void(ui_.press(b)) : void(onEvent(ui_.release(b))); }, .reveal = [this](const AccessNode &n) { reveal(n); },
             .damage = [this] { damage(); }, .way = [this](const AccessNode &n, uint32_t sym) { return way(n, sym); }}) {}

size_t NotifyCenter::cardOf(const std::string &id) const {
    size_t i = 0;
    while (i < cards_.size() && id.rfind("c" + std::to_string(cards_[i].id) + "/", 0) != 0) ++i;
    return i;
}

// Up and down go from one notification to the next, left and right through its buttons.
std::optional<std::string> NotifyCenter::way(const AccessNode &n, uint32_t sym) const {
    const size_t i = cardOf(n.id);
    if (i == cards_.size()) return {};
    const auto card = [&](size_t k) { return "c" + std::to_string(cards_[k].id) + "/"; };
    const bool up = sym == kUp, down = sym == kDown, home = sym == kHome, end = sym == kEnd;
    if (up || home || down || end) {
        if (home) return card(0) + "card";
        // As far as is drawn: one more at a time.
        if (end) {
            size_t last = i;
            for (const AccessNode &o : ui_.accessNodes())
                if (const size_t k = cardOf(o.id); k < cards_.size()) last = std::max(last, k);
            return card(last) + "card";
        }
        if (up ? i == 0 : i + 1 == cards_.size()) return std::string();
        return card(up ? i - 1 : i + 1) + "card";
    }
    if (sym != kLeft && sym != kRight) return {};
    std::vector<std::string> parts{card(i) + "card"};
    for (size_t a = 0; a < cards_[i].actions.size(); ++a) parts.push_back(card(i) + "a" + std::to_string(a));
    parts.push_back(card(i) + "x");
    size_t at = size_t(std::find(parts.begin(), parts.end(), n.id) - parts.begin()) + (sym == kRight ? 1 : size_t(-1));
    return at < parts.size() ? parts[at] : std::string();
}

// The whole card of the control.
void NotifyCenter::reveal(const AccessNode &of) {
    AccessNode n = of;
    if (const size_t i = cardOf(of.id); i < cards_.size())
        for (const AccessNode &o : ui_.accessNodes())
            if (o.id == "c" + std::to_string(cards_[i].id) + "/card") n = o;
    const float top = kHeaderH + 6, bottom = h_ - kListPad - 6;
    scroll_ = std::max(0.f, scroll_ + (n.y < top ? n.y - top : n.y + n.h > bottom ? std::min(n.y + n.h - bottom, n.y - top) : 0.f));  // paint() holds it to the end
}

NotifyCenter::~NotifyCenter() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

void NotifyCenter::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    heroSheet_.reset();
}

void NotifyCenter::damage() {
    if (canvas_) host_.canvasDamage(canvas_);
}

void NotifyCenter::open(const hero::Launch &l, bool byKey) {
    if (open_) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    open_ = true;
    ui_.reset();
    keys_.opened(byKey);
    scroll_ = 0;
    const float W = float(cfg_.screenWidth), H = float(cfg_.screenHeight);
    w_ = std::min(kPanelW, W - 2 * kGap);
    h_ = std::min(kPanelH, H - cfg_.top - 2 * kGap);
    const bool has = frame::hasOrigin(l);
    // Under the bar centred on the button; beside the islands, its bottom on the button's.
    const ms_rect r = frame::cardPlace(cfg_, w_, h_, l, has ? float(l.origin.x + l.origin.w / 2) - w_ / 2 : (W - w_) / 2,
                                       has ? float(l.origin.y + l.origin.h) + 6 : cfg_.top + kGap,
                                       has ? float(l.origin.y + l.origin.h) - h_ : H - kGap - h_);
    x_ = float(r.x), y_ = float(r.y);
    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        open_ = false;
        return;
    }
    host_.nodeSet(canvas_, frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
    heroSheet_.open(canvas_, frame::cardSpec(cfg_, r), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void NotifyCenter::close() {
    if (!open_) return;
    open_ = false;
    keys_.closed();
    ui_.pointerLeave();
    if (!canvas_) return;
    host_.nodeSet(canvas_, Node().catchPointer(false).instant());
    if (heroSheet_.live()) heroSheet_.close();
    else host_.nodeSet(canvas_, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
    closing_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(kCenterCloseMs, false);
}

void NotifyCenter::setCards(std::vector<NoteCard> cards) {
    cards_ = std::move(cards);
    if (open_) damage();
}

void NotifyCenter::update(const NotifyConfig &cfg) {
    const bool redo = cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool repaint = redo || !(cfg.theme == cfg_.theme) || cfg.dnd != cfg_.dnd;
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (redo) {
        host_.nodeSet(canvas_, Node().z(cfg_.z).instant());
        host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    }
    if (repaint) damage();
}

ms_rect NotifyCenter::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)};
}

void NotifyCenter::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

bool NotifyCenter::contains(double x, double y) const { return open_ && x >= x_ && x < x_ + w_ && y >= y_ && y < y_ + h_; }

void NotifyCenter::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - x_, y - y_);
    if (ui_.takeDirty()) damage();
}

bool NotifyCenter::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    if (pressed) {
        if (!contains(px_, py_)) {
            close();
            return false;
        }
        keys_.pointer();
        ui_.press(button);
        ui_.takeDirty();
        damage();
        return true;
    }
    const bool mine = contains(px_, py_);
    if (onEvent(ui_.release(button))) return true;
    if (ui_.takeDirty()) damage();
    return mine;
}

// What a click does; true: something.
bool NotifyCenter::onEvent(const Event &e) {
    if (e.kind == Event::Click) {
        if (e.is("markall")) return emit({NotifyAction::MarkAll, 0, {}}), damage(), true;
        if (e.is("dnd")) return emit({NotifyAction::Dnd, 0, {}}), damage(), true;
        if (e.is("clearall")) return emit({NotifyAction::ClearAll, 0, {}}), damage(), true;
        for (const NoteCard &c : cards_) {
            NotifyAction a;
            if (!cardAction(e, c, a)) continue;
            if (a.kind == NotifyAction::Dismiss) a.kind = NotifyAction::Remove;  // × deletes the saved one too
            emit(a);
            damage();
            return true;
        }
    }
    return false;
}

bool NotifyCenter::axis(double dy, int32_t v120y, uint32_t source) {
    if (!contains(px_, py_)) return false;
    const double d = kit::scrollDelta(dy, v120y, source);
    const float maxScroll = std::max(0.f, content_ - (h_ - kHeaderH - kListPad));
    scroll_ = std::clamp(scroll_ + float(d), 0.f, maxScroll);
    damage();
    return true;
}

bool NotifyCenter::key(uint32_t sym, uint32_t mods) {
    if (!open_) return false;
    // Delete: the notification the keyboard is on.
    if (const auto n = sym == kDelete || sym == kKpDelete ? keys_.held() : std::nullopt)
        if (const size_t i = cardOf(n->id); i < cards_.size()) {
            emit({NotifyAction::Remove, cards_[i].id, {}});
            damage();
            return true;
        }
    if (sym != kEscape) return keys_.key(sym, mods);
    close();
    return true;
}

bool NotifyCenter::timer(ms_handle t) {
    if (keys_.timer(t)) return true;
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    if (!open_) destroyNode();
    return true;
}

bool NotifyCenter::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (open_) heroSheet_.landed();
    return true;
}

void NotifyCenter::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    const float s = float(t.width) / w_;
    cv->save();
    cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    cv->scale(s, s);
    keys_.before();
    ui_.begin(cv, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w_, h_);
    const Palette &P = ui_.pal();
    rect(ui_, {0, 0, w_, h_}, cfg_.radius, fade(P.surfaceContainerHigh, hero::cardAlpha(cfg_.theme)), 1, P.outlineVariant);
    // Header.
    {
    Ui::Group head(ui_, "head", Role::ToolBar, "Notifications");
    label(ui_, "Notifications", {16, 0, w_ - 140, kHeaderH}, type::titleMedium, P.colorOnSurface);
    IconButtonSpec q;
    q.size = 32, q.icon = "do_not_disturb_on", q.tip = cfg_.dnd ? "Turn off do not disturb" : "Do not disturb";
    q.variant = Variant::Tonal, q.checkable = true, q.checked = cfg_.dnd, q.centerFill = true;
    const Box dnd{w_ - 12 - 32 - (cards_.empty() ? 0 : 2 * (32 + 4)), (kHeaderH - 32) / 2, 32, 32};
    iconButton(ui_, "dnd", dnd.x, dnd.y, q);
    if (ui_.access()) ui_.describe("dnd", dnd, {.role = Role::Toggle, .name = "Do not disturb", .states = kAccCheckable | accIf(cfg_.dnd, kAccChecked)});
    if (!cards_.empty()) {
        IconButtonSpec b;
        b.size = 32, b.tip = "Clear all", b.icon = "clear_all";
        iconButton(ui_, "clearall", w_ - 12 - 32, (kHeaderH - 32) / 2, b);
        b.tip = "Mark all read", b.icon = "done_all";
        iconButton(ui_, "markall", w_ - 12 - 32 * 2 - 4, (kHeaderH - 32) / 2, b);
    }
    }
    // The list.
    Ui::Group list(ui_, "list", Role::List, "Notifications");
    const Box view{kListPad, kHeaderH, w_ - 2 * kListPad, h_ - kHeaderH - kListPad};
    if (cards_.empty()) {
        label(ui_, cfg_.dnd ? "No notifications · Do not disturb is on" : "No notifications", view, type::bodyMedium, P.colorOnSurface, Align::Center);
    } else {
        content_ = 0;
        {
            Ui::Scope scope(ui_, view, view.x, view.y - scroll_);
            float y = 0;
            const float beyond = ui_.access() ? view.h : 4;  // the keyboard goes on to the next one
            for (const NoteCard &c : cards_) {
                const float ch = cardHeight(ui_, images_, c, view.w, 0);
                if (y + ch >= scroll_ - beyond && y <= scroll_ + view.h + beyond)
                    drawCard(ui_, images_, "c" + std::to_string(c.id), 0, y, view.w, c, 0, fade(P.windowCard, 1.f));
                y += ch + kListGap;
            }
            content_ = std::max(0.f, y - kListGap);
        }
        const float maxScroll = std::max(0.f, content_ - view.h);
        if (scroll_ > maxScroll) scroll_ = maxScroll;
        if (maxScroll > 0) {
            const float th = std::max(24.f, view.h * view.h / content_), ty = view.y + (view.h - th) * (scroll_ / maxScroll);
            fill(ui_, {w_ - 6, ty, 3, th}, 1.5f, fade(P.colorOnSurface, 0.25f));
        }
    }
    ui_.end();
    cv->restore();
    painting.done();
    keys_.after();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
