#include "shell_ui/bar/menu_pill.hpp"

#include "shell_ui/base/hero.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/fx.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kRow = 36, kChip = 28, kChipPad = 10, kGap = 6, kRowPad = 4, kChipGap = 2;
constexpr float kItemH = 30, kSepH = 9, kListPad = 6, kListMin = 200, kListMax = 420;
constexpr float kMaxCanvasW = 920, kMaxList = 620;
constexpr float kShineRowMs = 700, kShineCardMs = 600;
constexpr uint32_t kDwellMs = 350, kGraceMs = 500, kBloomMs = 260;
constexpr int kAppEntry = -100;
constexpr int kNone = -1000;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kKpEnter = 0xff8d, kLeft = 0xff51, kUp = 0xff52, kRight = 0xff53, kDown = 0xff54;
// The shine's light: from above, a little left.
constexpr float kLightX = -0.35f, kLightY = -1.f;

bool pickable(const svc::MenuItem &it) { return it.type != "separator" && it.enabled; }

svc::MenuItem builtin(int id, const std::string &label, bool enabled = true, bool visible = true) {
    svc::MenuItem m;
    m.id = id, m.label = label, m.enabled = enabled, m.visible = visible;
    return m;
}
svc::MenuItem separator(bool visible = true) {
    svc::MenuItem m;
    m.id = -1, m.type = "separator", m.visible = visible;
    return m;
}
}  // namespace

MenuPill::MenuPill(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

MenuPill::~MenuPill() {
    for (ms_handle t : {dwellTimer_, graceTimer_, bloomTimer_})
        if (t) host_.timerCancel(t);
    destroyNode();
}

void MenuPill::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
}

// ---- geometry -------------------------------------------------------------------------------

float MenuPill::canvasW() const { return std::max(kListMin + 2 * kRowPad, std::min(kMaxCanvasW, float(cfg_.screenWidth) - cfg_.left - 8)); }

float MenuPill::canvasH() const {
    const float room = cfg_.screenHeight > 0 ? float(cfg_.screenHeight) - cfg_.top - kRow - kGap - 40 : kMaxList;
    return kRow + kGap + std::clamp(room, 120.f, kMaxList);
}

// Hidden: all of it above the screen's top edge, its shadow too.
float MenuPill::nodeY() const { return shown_ ? cfg_.top : -(canvasH() + 60.f); }

ms_rect MenuPill::box() const {
    const float cardH = lastCard_.h > 2 ? lastCard_.h + kGap : 0;
    return {int32_t(cfg_.left), int32_t(cfg_.top), int32_t(std::max(lastRow_.w, lastCard_.right())), int32_t(kRow + cardH)};
}

std::string MenuPill::layout() const {
    std::string out;
    const auto line = [&](const char *what, const std::string &label, float x, float y) {
        out += std::string(what) + ' ' + std::to_string(int(cfg_.left + x)) + ' ' + std::to_string(int(cfg_.top + y)) + ' ' + label + '\n';
    };
    for (size_t i = 0; i < titleBoxes_.size() && i < entries_.size(); ++i) line("title", entries_[i].label, titleBoxes_[i].cx(), titleBoxes_[i].cy());
    if (!open_) return out;
    const svc::MenuItem *menu = shownMenu();
    float y = lastCard_.y + kListPad - scroll_;
    if (menu && !stack_.empty() && menu->id != currentId_) y += kItemH + kSepH;
    for (const svc::MenuItem *it : shownItems()) {
        if (it->type != "separator") line("row", it->label, lastCard_.x + 60, y + kItemH / 2);
        y += it->type == "separator" ? kSepH : kItemH;
    }
    return out;
}

// ---- entries --------------------------------------------------------------------------------

void MenuPill::rebuildEntries() {
    std::vector<svc::MenuItem> out;
    svc::MenuItem app;
    app.id = kAppEntry;
    app.label = cfg_.appName.empty() ? "Desktop" : cfg_.appName;
    if (cfg_.windowId) {
        app.items = {builtin(-2, "New Window", cfg_.canNewWindow, !cfg_.isShell), separator(!cfg_.isShell), builtin(-3, "Minimize"),
                     builtin(-4, "Close Window"), separator(), builtin(-5, "Quit " + app.label)};
    } else {
        app.items = {builtin(-6, "Overview"), builtin(-7, "Settings…")};
    }
    app.submenu = true;
    out.push_back(std::move(app));
    for (const svc::MenuItem &m : cfg_.tree.menus)
        if (m.visible && m.type != "separator" && !m.label.empty()) out.push_back(m);
    entries_ = std::move(out);
}

const svc::MenuItem *MenuPill::findItem(const std::vector<svc::MenuItem> &items, int id) const {
    for (const svc::MenuItem &it : items) {
        if (it.id == id) return &it;
        if (const svc::MenuItem *f = findItem(it.items, id)) return f;
    }
    return nullptr;
}

const svc::MenuItem *MenuPill::shownMenu() const {
    const svc::MenuItem *entry = nullptr;
    for (const svc::MenuItem &e : entries_)
        if (e.id == currentId_) entry = &e;
    if (!entry) return nullptr;
    if (stack_.empty()) return entry;
    const svc::MenuItem *sub = findItem(entry->items, stack_.back());
    return sub ? sub : entry;
}

std::vector<const svc::MenuItem *> MenuPill::shownItems() const {
    std::vector<const svc::MenuItem *> out;
    if (const svc::MenuItem *m = shownMenu())
        for (const svc::MenuItem &it : m->items)
            if (it.visible) out.push_back(&it);
    return out;
}

float MenuPill::listHeight(const std::vector<const svc::MenuItem *> &items, bool withBack) const {
    float h = 2 * kListPad + (withBack ? kItemH + kSepH : 0);
    for (const svc::MenuItem *it : items) h += it->type == "separator" ? kSepH : kItemH;
    return h;
}

float MenuPill::listWidth(const std::vector<const svc::MenuItem *> &items, const std::string &title) {
    float w = title.empty() ? 0 : textWidth(ui_, title, type::bodyMedium) + 64;
    for (const svc::MenuItem *it : items) {
        if (it->type == "separator") continue;
        w = std::max(w, 34 + textWidth(ui_, it->label, type::bodyMedium) + (it->shortcut.empty() ? 0 : 28 + textWidth(ui_, it->shortcut, type::labelMedium)) +
                            (it->submenu ? 28 : 0) + 14);
    }
    return std::clamp(std::ceil(w) + 2 * kListPad, kListMin, kListMax);
}

// ---- the node -------------------------------------------------------------------------------

void MenuPill::update(const MenuConfig &cfg) {
    const bool geom = cfg.screenWidth != cfg_.screenWidth || cfg.screenHeight != cfg_.screenHeight || cfg.scale != cfg_.scale || cfg.z != cfg_.z ||
                      cfg.left != cfg_.left || cfg.top != cfg_.top;
    const bool windowChanged = cfg.windowId != cfg_.windowId;
    const bool changed = !(cfg == cfg_);
    cfg_ = cfg;
    if (cfg_.screenWidth <= 0) return;
    gpu_.setUiFamily(cfg_.theme.font);
    if (windowChanged && open_) closeMenu();
    if (cfg_.suppressed && open_) closeMenu();
    rebuildEntries();
    if (open_ && !shownMenu()) closeMenu();  // its menu went away with a refetch
    if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS), placed_ = false;
    if (!canvas_) return;
    if (!placed_ || geom) {
        place(false);
        texW_ = int32_t(std::lround(canvasW() * float(cfg_.scale)));
        texH_ = int32_t(std::lround(canvasH() * float(cfg_.scale)));
        host_.canvasSize(canvas_, texW_, texH_, false);
        placed_ = true;
        shapesSent_.clear();
    }
    const bool was = shown_;
    evaluate();
    if (windowChanged && was && shown_ && handler_) handler_({MenuAction::Revealed, 0});
    if (changed) damageAll();
}

void MenuPill::place(bool animate) {
    if (!canvas_) return;
    Node n;
    n.screen().rect(int32_t(cfg_.left), int32_t(nodeY()), int32_t(canvasW()), int32_t(canvasH())).z(cfg_.z).material(material_).rim(true).shadow(true);
    if (!animate) n.instant();
    // Hidden, it takes nothing; shown, the shapes below say where.
    if (!shown_) n.catchPointer(false);
    host_.nodeSet(canvas_, n);
    atRest_ = shown_;
}

void MenuPill::setGlass(uint32_t material) {
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

// The row and the card are the canvas's two bodies: each its own shadow, glass and rim.
void MenuPill::syncShapes() {
    if (!canvas_ || !placed_) return;
    std::vector<ms_shape> shapes;
    std::vector<ms_rect> rects;
    auto add = [&](const Box &b, float r) {
        const ms_rect q{int32_t(std::floor(b.x)), int32_t(std::floor(b.y)), int32_t(std::ceil(b.w)), int32_t(std::ceil(b.h))};
        shapes.push_back({q, r, 0});
        rects.push_back(q);
    };
    add(lastRow_, std::min(cfg_.radius, kRow / 2));
    if (lastCard_.h >= 4 && lastCard_.w >= 4) add(lastCard_, std::min(cfg_.radius, 16.f));
    bool same = shapes.size() == shapesSent_.size() && catchSent_.size() == rects.size();
    for (size_t i = 0; same && i < shapes.size(); ++i)
        same = std::memcmp(&shapes[i].rect, &shapesSent_[i].rect, sizeof(ms_rect)) == 0 && shapes[i].radius == shapesSent_[i].radius &&
               std::memcmp(&rects[i], &catchSent_[i], sizeof(ms_rect)) == 0;
    if (same) return;
    shapesSent_ = shapes;
    catchSent_ = rects;
    host_.nodeSet(canvas_, Node().shapes(shapes.data(), uint32_t(shapes.size())));
    if (shown_) host_.nodeSet(canvas_, Node().catchRects(rects.data(), uint32_t(rects.size())));
}

void MenuPill::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

// A short swell of the edge bloom: up, then back to the global look.
void MenuPill::pulse() {
    if (!canvas_ || !host_.canBloom()) return;
    host_.nodeBloom(canvas_, 2.2f, 12.f);
    if (bloomTimer_) host_.timerCancel(bloomTimer_);
    bloomTimer_ = host_.timerStart(kBloomMs, false);
}

// ---- reveal ---------------------------------------------------------------------------------

void MenuPill::edge(bool in) {
    edgeIn_ = in;
    if (in) {
        if (!called_ && !dwellTimer_) dwellTimer_ = host_.timerStart(kDwellMs, false);
    } else if (dwellTimer_) {
        host_.timerCancel(dwellTimer_);
        dwellTimer_ = 0;
    }
    evaluate();
}

void MenuPill::requested(int id) {
    for (size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].id == id) {
            called_ = true;
            openMenu(int(i));
            evaluate();
            return;
        }
}

void MenuPill::evaluate() {
    const bool want = !cfg_.suppressed && (called_ || hover_ || open_);
    if (want != shown_) {
        shown_ = want;
        place(true);
        if (shown_) {
            ui_.reset();
            ui_.pointerMove(px_ - cfg_.left, py_ - nodeY());
            shineRow_ = host_.timeMs();
            pulse();
            if (handler_) handler_({MenuAction::Revealed, 0});
        } else {
            lastCard_ = {};
            shapesSent_.clear();
        }
        damageAll();
    }
    const bool idle = shown_ && called_ && !edgeIn_ && !hover_ && !open_;
    if (idle) {
        if (!graceTimer_) graceTimer_ = host_.timerStart(kGraceMs, false);
    } else if (graceTimer_) {
        host_.timerCancel(graceTimer_);
        graceTimer_ = 0;
    }
    if (!shown_ && called_ && !edgeIn_) called_ = false;
}

bool MenuPill::timer(ms_handle t) {
    if (!t) return false;
    if (t == dwellTimer_) {
        dwellTimer_ = 0;
        if (edgeIn_ && !cfg_.suppressed) called_ = true;
        evaluate();
        return true;
    }
    if (t == graceTimer_) {
        graceTimer_ = 0;
        if (!edgeIn_ && !hover_ && !open_) called_ = false;
        evaluate();
        return true;
    }
    if (t == bloomTimer_) {
        bloomTimer_ = 0;
        if (canvas_ && host_.canBloom()) host_.nodeBloom(canvas_, -1.f, 0.f);
        return true;
    }
    return false;
}

// ---- menus ----------------------------------------------------------------------------------

void MenuPill::send(MenuAction::Kind k, int id, bool picked) {
    // The shell's own entries (ids below zero) are nobody's to tell.
    if (handler_ && id >= 0) handler_({k, id, picked});
}

void MenuPill::openMenu(int index) {
    if (index < 0 || index >= int(entries_.size())) return;
    const svc::MenuItem &e = entries_[size_t(index)];
    if (open_ && currentId_ == e.id) return;
    for (size_t i = stack_.size(); i-- > 0;) send(MenuAction::Closed, stack_[i]);
    stack_.clear();
    if (open_) send(MenuAction::Closed, currentId_);
    currentId_ = e.id;
    highlighted_ = -1;
    scroll_ = 0;
    send(MenuAction::AboutToShow, e.id);
    send(MenuAction::Opened, e.id);
    if (!open_) {
        open_ = true;
        shineCard_ = host_.timeMs();
        pulse();
    }
    evaluate();
    damageAll();
}

void MenuPill::closeMenu(bool picked) {
    if (!open_) return;
    for (size_t i = stack_.size(); i-- > 0;) send(MenuAction::Closed, stack_[i], picked);
    stack_.clear();
    send(MenuAction::Closed, currentId_, picked);
    open_ = false;
    evaluate();
    damageAll();
}

void MenuPill::close() { closeMenu(); }

void MenuPill::pick(const svc::MenuItem &it) {
    if (!pickable(it)) return;
    if (it.submenu) {
        send(MenuAction::AboutToShow, it.id);
        send(MenuAction::Opened, it.id);
        stack_.push_back(it.id);
        highlighted_ = -1;
        scroll_ = 0;
        damageAll();
        return;
    }
    const bool own = currentId_ == kAppEntry;
    const int id = it.id;
    closeMenu(true);
    if (handler_) handler_({own ? MenuAction::Builtin : MenuAction::Activate, id});
}

bool MenuPill::back() {
    if (stack_.empty()) return false;
    send(MenuAction::Closed, stack_.back());
    stack_.pop_back();
    highlighted_ = -1;
    scroll_ = 0;
    damageAll();
    return true;
}

// The keyboard's row: the next one that can be picked, wrapping.
void MenuPill::step(int delta) {
    const auto items = shownItems();
    const int n = int(items.size());
    if (n == 0) return;
    int i = highlighted_;
    for (int tries = 0; tries < n; ++tries) {
        i = ((i + delta) % n + n) % n;
        if (pickable(*items[size_t(i)])) {
            highlighted_ = i;
            damageAll();
            return;
        }
    }
}

bool MenuPill::key(uint32_t sym) {
    if (!open_) return false;
    const auto items = shownItems();
    int cur = -1;
    for (size_t i = 0; i < entries_.size(); ++i)
        if (entries_[i].id == currentId_) cur = int(i);
    switch (sym) {
    case kEscape:
        if (!back()) closeMenu();
        return true;
    case kDown: step(+1); return true;
    case kUp: step(-1); return true;
    case kRight:
        if (highlighted_ >= 0 && highlighted_ < int(items.size()) && items[size_t(highlighted_)]->submenu) pick(*items[size_t(highlighted_)]);
        else if (stack_.empty() && cur >= 0) openMenu((cur + 1) % int(entries_.size()));
        return true;
    case kLeft:
        if (!back() && cur >= 0) openMenu((cur + int(entries_.size()) - 1) % int(entries_.size()));
        return true;
    case kReturn:
    case kKpEnter:
        if (highlighted_ >= 0 && highlighted_ < int(items.size())) pick(*items[size_t(highlighted_)]);
        return true;
    default: return false;
    }
}

// ---- the pointer ----------------------------------------------------------------------------

void MenuPill::pointer(double x, double y) {
    px_ = x, py_ = y;
    const float lx = float(x) - cfg_.left, ly = float(y) - nodeY();
    if (shown_) ui_.pointerMove(lx, ly);
    const bool was = hover_;
    hover_ = shown_ && (lastRow_.contains(lx, ly) || (lastCard_.h > 2 && lastCard_.contains(lx, ly)));
    // A menu bar: with one open, a pass over another title opens that one.
    if (open_ && shown_) {
        const std::string over = ui_.over();
        if (over.rfind("t/", 0) == 0) openMenu(std::atoi(over.c_str() + 2));
    }
    if (hover_ != was) evaluate();
    if (shown_ && ui_.takeDirty()) damageAll();
}

bool MenuPill::button(uint32_t button, bool pressed) {
    if (!shown_) return false;
    const float lx = float(px_) - cfg_.left, ly = float(py_) - nodeY();
    const bool inside = lastRow_.contains(lx, ly) || (lastCard_.h > 2 && lastCard_.contains(lx, ly));
    if (pressed) {
        if (!inside) {
            if (open_) closeMenu();
            return false;
        }
        onEvent(ui_.press(button));
    } else {
        onEvent(ui_.release(button));
    }
    if (ui_.takeDirty()) damageAll();
    return inside;
}

bool MenuPill::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !shown_ || !hover_) return false;
    const float ly = float(py_) - nodeY(), lx = float(px_) - cfg_.left;
    if (!(lastCard_.h > 2 && lastCard_.contains(lx, ly))) return false;
    const double px = kit::scrollDelta(dy, v120y, source);
    scroll_ = std::clamp(scroll_ + float(px), 0.f, std::max(0.f, contentH_ - viewH_));
    damageAll();
    return true;
}

void MenuPill::onEvent(const Event &e) {
    if (!e || e.kind != Event::Click || e.button != Ui::kLeftButton) return;
    std::string rest;
    if (e.under("t/", &rest)) {
        const int i = std::atoi(rest.c_str());
        if (i < 0 || i >= int(entries_.size())) return;
        if (open_ && entries_[size_t(i)].id == currentId_) closeMenu();
        else openMenu(i);
    } else if (e.is("back")) {
        back();
    } else if (e.under("r/", &rest)) {
        if (const svc::MenuItem *m = shownMenu()) {
            const int id = std::atoi(rest.c_str());
            for (const svc::MenuItem &it : m->items)
                if (it.id == id) {
                    pick(it);
                    return;
                }
        }
    }
}

// ---- drawing --------------------------------------------------------------------------------

void MenuPill::draw() {
    const Palette &P = ui_.pal();
    SkCanvas *c = ui_.canvas();
    const uint64_t now = ui_.now();
    Rgba body = P.windowCard;
    body.a *= hero::cardAlpha(cfg_.theme);
    const float R = std::min(cfg_.radius, kRow / 2);

    // The row: the titles, the open one in the tonal well.
    titleBoxes_.clear();
    float x = kRowPad;
    for (size_t i = 0; i < entries_.size(); ++i) {
        const Font f = i == 0 ? type::labelLarge.bold(700) : type::labelLarge;
        const float w = std::ceil(textWidth(ui_, entries_[i].label, f)) + 2 * kChipPad;
        titleBoxes_.push_back({x, (kRow - kChip) / 2, w, kChip});
        x += w + kChipGap;
    }
    const Box row{0, 0, std::max(kChip, x - kChipGap + kRowPad), kRow};
    lastRow_ = row;
    fill(ui_, row, R, body);
    for (size_t i = 0; i < entries_.size(); ++i) {
        const Box &b = titleBoxes_[i];
        const std::string id = "t/" + std::to_string(i);
        const bool isOpen = open_ && entries_[i].id == currentId_;
        const float r = kChip / 2;
        centerFill(ui_, id + "#sel", b, isOpen, P.secondaryContainer, r);
        Layer layer;
        stateLayer(ui_, id, b, r, isOpen ? P.colorOnSecondaryContainer : P.colorOnSurface, layer);
        const Font f = i == 0 ? type::labelLarge.bold(700) : type::labelLarge;
        text(ui_, entries_[i].label, b.x + kChipPad, midBaseline(ui_, f, b.y, b.h), f, isOpen ? P.colorOnSecondaryContainer : P.colorOnSurface);
    }

    // The card: where the open title is, the size of its list, eased as the menu changes.
    const auto items = shownItems();
    const svc::MenuItem *menu = shownMenu();
    const bool drilled = open_ && menu && !stack_.empty() && menu->id != currentId_;
    if (open_ && menu) {
        listH_ = listHeight(items, drilled);
        listW_ = listWidth(items, drilled ? menu->label : std::string());
        int idx = 0;
        for (size_t i = 0; i < entries_.size(); ++i)
            if (entries_[i].id == currentId_) idx = int(i);
        listX_ = std::clamp(titleBoxes_.empty() ? 0.f : titleBoxes_[size_t(idx)].x - kRowPad, 0.f, std::max(0.f, ui_.width() - listW_));
    }
    const float maxH = canvasH() - kRow - kGap;
    viewH_ = std::min(listH_, maxH);
    const bool fresh = ui_.ease("card/h", open_ ? viewH_ : 0.f, "standard") < 1.f;
    if (fresh && open_) ui_.snap("card/w", listW_), ui_.snap("card/x", listX_);
    const float cardH = ui_.ease("card/h", open_ ? viewH_ : 0.f, "standard");
    const float cardW = ui_.ease("card/w", listW_, "standard");
    const float cardX = ui_.ease("card/x", listX_, "standard");
    const Box card{cardX, kRow + kGap, cardW, cardH};
    lastCard_ = cardH >= 1 ? card : Box{};
    if (cardH < 1 && !open_ && currentId_ != kNone) currentId_ = kNone;

    if (cardH >= 1) {
        const float r = std::min(cfg_.radius, 16.f);
        fill(ui_, card, r, body);
        const float o = ui_.ease("card/o", open_ ? 1.f : 0.f, "fade");
        const SkRect cr = card.sk();
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(cr, r, r), true);
        if (o < 0.999f) c->saveLayerAlphaf(&cr, o);
        scroll_ = std::clamp(scroll_, 0.f, std::max(0.f, listH_ - viewH_));
        {
            Ui::Scope scope(ui_, card, 0, -scroll_);
            float y = card.y + kListPad;
            const float rx = card.x + kListPad, rw = listW_ - 2 * kListPad;
            bool anyToggle = false;
            for (const svc::MenuItem *it : items) anyToggle |= !it->toggleType.empty();
            if (drilled) {
                ListRowSpec s;
                s.icon = "arrow_back", s.text = menu->label, s.radius = radiusSm;
                listRow(ui_, "back", {rx, y, rw, kItemH}, s);
                y += kItemH;
                fill(ui_, {rx, y + kSepH / 2, rw, 1}, 0, fade(P.outlineVariant, 0.8f));
                y += kSepH;
            }
            for (size_t i = 0; i < items.size(); ++i) {
                const svc::MenuItem &it = *items[i];
                if (it.type == "separator") {
                    fill(ui_, {rx, y + kSepH / 2, rw, 1}, 0, fade(P.outlineVariant, 0.8f));
                    y += kSepH;
                    continue;
                }
                ListRowSpec s;
                s.text = it.label, s.trailingText = it.shortcut, s.trailingIcon = it.submenu ? "chevron_right" : "";
                s.enabled = it.enabled, s.selected = int(i) == highlighted_, s.radius = radiusSm;
                if (it.toggleState == 1) s.icon = it.toggleType == "radio" ? "radio_button_checked" : "check";
                else if (anyToggle) s.leftPadding = space3 + 20 + space3;
                listRow(ui_, "r/" + std::to_string(it.id), {rx, y, rw, kItemH}, s);
                y += kItemH;
            }
            contentH_ = y - card.y + kListPad;
        }
        if (o < 0.999f) c->restore();
        c->restore();
        // Past the room there is, the list scrolls: a thin bar says so.
        if (contentH_ > viewH_ + 1) {
            const float bh = std::max(24.f, viewH_ * viewH_ / contentH_), by = card.y + (viewH_ - bh) * (scroll_ / (contentH_ - viewH_));
            fill(ui_, {card.right() - 5, by, 3, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.5f));
        }
    }

    // The shine: a band over the row as it comes down, over the card as it opens.
    const Rgba glint = {1.f, 1.f, 1.f, P.dark ? 0.22f : 0.40f};
    auto sweep = [&](uint64_t at, float ms, const Box &b, float r) {
        if (!at || b.w < 4 || b.h < 4) return;
        const float t = float(now - at) / ms;
        if (t < 0.f || t >= 1.f) return;
        fx::shine(ui_, SkRRect::MakeRectXY(b.sk(), r, r), t, glint, kLightX, kLightY, 0.4f);
        ui_.wake();
    };
    sweep(shineRow_, kShineRowMs, row, R);
    if (cardH >= 8) sweep(shineCard_, kShineCardMs, card, std::min(cfg_.radius, 16.f));
}

void MenuPill::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    const uint64_t now = host_.timeMs();
    const float s = float(t.width) / canvasW(), texH = float(t.height) / s;
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i) clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, now, cfg_.radius, canvasW(), texH);
    draw();
    ui_.end();
    c->restore();
    painting.done();
    // The bodies follow what was drawn (the card eases open and shut).
    syncShapes();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

}  // namespace stillwater::ui
