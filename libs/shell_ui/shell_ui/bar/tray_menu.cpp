#include "shell_ui/bar/tray_menu.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/glyphs.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkFont.h"

#include <algorithm>
#include <cmath>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace stillwater::ui {

namespace {
constexpr float kMinW = 200.f, kMaxW = 340.f, kMaxH = 440.f;
constexpr float kPadX = 8.f, kPadY = 8.f, kSepH = 9.f, kBackH = 36.f, kGap = 6.f;
constexpr uint32_t kCloseMs = 350;

float measureStr(Gpu &gpu, const std::string &s, float size, int weight = 400) {
    if (s.empty()) return 0.f;
    SkFont f(gpu.ui(weight), size);
    return f.measureText(s.data(), s.size(), SkTextEncoding::kUTF8);
}
}  // namespace

TrayMenu::TrayMenu(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu), heroSheet_(host) {}

TrayMenu::~TrayMenu() {
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

void TrayMenu::destroyNode() {
    if (!canvas_) return;
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    closing_ = false;
    heroSheet_.reset();
}

void TrayMenu::damage() {
    if (canvas_) host_.canvasDamage(canvas_);
}

const svc::MenuItem *TrayMenu::findItem(const std::vector<svc::MenuItem> &items, int id) const {
    for (const svc::MenuItem &it : items) {
        if (it.id == id) return &it;
        if (const svc::MenuItem *sub = findItem(it.items, id)) return sub;
    }
    return nullptr;
}

std::vector<const svc::MenuItem *> TrayMenu::currentItems() const {
    std::vector<const svc::MenuItem *> out;
    const std::vector<svc::MenuItem> *src = &tree_.menus;
    if (!stack_.empty()) {
        const svc::MenuItem *sub = findItem(tree_.menus, stack_.back());
        if (!sub) return out;
        src = &sub->items;
    }
    for (const svc::MenuItem &it : *src) {
        if (it.visible) out.push_back(&it);
    }
    return out;
}

std::string TrayMenu::currentTitle() const {
    if (stack_.empty()) return title_;
    if (const svc::MenuItem *sub = findItem(tree_.menus, stack_.back())) return sub->label;
    return title_;
}

void TrayMenu::computeGeometry(float &outX, float &outY, float &outW, float &outH) {
    const auto items = currentItems();
    float w = kMinW;
    for (const svc::MenuItem *it : items) {
        if (it->type == "separator") continue;
        float rowW = 2 * kPadX + 28.f + measureStr(gpu_, it->label, 13.f, 500) + 28.f;
        if (!it->shortcut.empty()) rowW += 16.f + measureStr(gpu_, it->shortcut, 11.f, 400);
        if (it->submenu || !it->items.empty()) rowW += 18.f;
        w = std::max(w, rowW);
    }
    if (!stack_.empty()) {
        w = std::max(w, 2 * kPadX + 32.f + measureStr(gpu_, currentTitle(), 13.f, 600) + 16.f);
    }
    const float W = float(cfg_.screenWidth > 0 ? cfg_.screenWidth : 1280);
    const float H = float(cfg_.screenHeight > 0 ? cfg_.screenHeight : 800);
    outW = std::round(std::clamp(w, kMinW, std::min(kMaxW, W - 2 * kGap)));

    float content = kPadY * 2;
    if (!stack_.empty()) content += kBackH;
    if (items.empty()) {
        content += rowH();
    } else {
        for (const svc::MenuItem *it : items) {
            content += (it->type == "separator") ? kSepH : rowH();
        }
    }
    content_ = content;
    const float maxH = menuBar_ ? H - 120.f : std::min(kMaxH, H - cfg_.top - 2 * kGap);
    outH = std::round(std::clamp(content, rowH() + 2 * kPadY, std::max(rowH() + 2 * kPadY, maxH)));

    const bool has = frame::hasOrigin(launch_);
    // Under the bar centred on the icon; beside the islands level with its top.
    const ms_rect r = frame::cardPlace(cfg_, outW, outH, launch_, !has ? (W - outW) / 2 : menuBar_ ? float(launch_.origin.x) : float(launch_.origin.x + launch_.origin.w / 2) - outW / 2,
                                       has ? float(launch_.origin.y + launch_.origin.h) + kGap : cfg_.top + kGap,
                                       has ? float(launch_.origin.y) : H - kGap - outH);
    outX = float(r.x), outY = float(r.y);
}

void TrayMenu::open(const std::string &key, const std::string &title, const hero::Launch &l) {
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    open_ = true;
    closing_ = false;
    itemKey_ = key;
    title_ = title;
    launch_ = l;
    tree_ = {};
    stack_.clear();
    selected_ = -1;
    scroll_ = 0;
    ui_.reset();

    computeGeometry(x_, y_, w_, h_);
    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) {
        open_ = false;
        return;
    }
    host_.nodeSet(canvas_, frame::cardNode(cfg_, {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)}, material_));
    host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    host_.canvasDamage(canvas_);
    heroSheet_.open(canvas_, frame::cardSpec(cfg_, {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)}), l);
    ui_.pointerMove(px_ - x_, py_ - y_);
    emit(TrayMenuAction::Opened, 0);
}

void TrayMenu::close() {
    if (!open_) return;
    open_ = false;
    ui_.pointerLeave();
    emit(TrayMenuAction::Closed, 0);
    itemKey_.clear();
    if (!canvas_) return;
    host_.nodeSet(canvas_, Node().catchPointer(false).instant());
    if (heroSheet_.live()) heroSheet_.close();
    else host_.nodeSet(canvas_, Node().opacity(0.f).curve(MS_CURVE_WINDOW_FADE));
    closing_ = true;
    if (closeTimer_) host_.timerCancel(closeTimer_);
    closeTimer_ = host_.timerStart(kCloseMs, false);
}

void TrayMenu::setTree(const svc::MenuTree &tree) {
    tree_ = tree;
    if (!open_ || !canvas_) return;
    place(false);
    damage();
}

void TrayMenu::place(bool animate) {
    if (!canvas_ || closing_) return;
    float nx = x_, ny = y_, nw = w_, nh = h_;
    computeGeometry(nx, ny, nw, nh);
    const float maxScroll = std::max(0.f, content_ - nh);
    scroll_ = std::clamp(scroll_, 0.f, maxScroll);
    if (nx != x_ || ny != y_ || nw != w_ || nh != h_) {
        x_ = nx, y_ = ny, w_ = nw, h_ = nh;
        host_.nodeSet(canvas_, Node().rect(int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)).instant());
        host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
        heroSheet_.replace(canvas_, frame::cardSpec(cfg_, {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)}));
    }
    (void)animate;
}

void TrayMenu::update(const TrayMenuConfig &cfg) {
    const bool redo = cfg.scale != cfg_.scale || cfg.z != cfg_.z;
    const bool repaint = redo || !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (!canvas_ || closing_) return;
    if (redo) {
        host_.nodeSet(canvas_, Node().z(cfg_.z).instant());
        host_.canvasSize(canvas_, int32_t(std::round(w_ * float(cfg_.scale))), int32_t(std::round(h_ * float(cfg_.scale))), false);
    }
    if (repaint) damage();
}

ms_rect TrayMenu::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(w_), int32_t(h_)};
}

void TrayMenu::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    const bool fill = (material == MS_MATERIAL_NONE) != (material_ == MS_MATERIAL_NONE);
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
    if (fill) damage();
}

bool TrayMenu::contains(double x, double y) const {
    return open_ && x >= x_ && x < x_ + w_ && y >= y_ && y < y_ + h_;
}

void TrayMenu::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    ui_.pointerMove(x - x_, y - y_);
    if (ui_.takeDirty()) damage();
}

void TrayMenu::activateItem(const svc::MenuItem &it) {
    if (!it.enabled) return;
    if (it.submenu || !it.items.empty()) {
        stack_.push_back(it.id);
        selected_ = -1;
        scroll_ = 0;
        emit(TrayMenuAction::AboutToShow, it.id);
        place(false);
        damage();
        return;
    }
    emit(TrayMenuAction::Activate, it.id);
    close();
}

bool TrayMenu::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    if (pressed) {
        if (!contains(px_, py_)) {
            close();
            return false;
        }
        ui_.press(button);
        ui_.takeDirty();
        damage();
        return true;
    }
    const bool mine = contains(px_, py_);
    const kit::Event e = ui_.release(button);
    if (e.kind == kit::Event::Click) {
        if (e.is("back")) {
            if (!stack_.empty()) leave();
            return true;
        }
        if (e.id.rfind("item:", 0) == 0) {
            try {
                const int id = std::stoi(e.id.substr(5));
                if (const svc::MenuItem *it = findItem(tree_.menus, id)) {
                    activateItem(*it);
                }
            } catch (...) {}
            return true;
        }
    }
    if (ui_.takeDirty()) damage();
    return mine;
}

bool TrayMenu::axis(double dy, int32_t v120y, uint32_t source) {
    if (!contains(px_, py_)) return false;
    const double d = kit::scrollDelta(dy, v120y, source);
    const float maxScroll = std::max(0.f, content_ - h_);
    scroll_ = std::clamp(scroll_ + float(d), 0.f, maxScroll);
    damage();
    return true;
}

void TrayMenu::leave() {
    const int id = stack_.back();
    stack_.pop_back();
    selected_ = -1;
    scroll_ = 0;
    emit(TrayMenuAction::Left, id);
    place(false);
    damage();
}

void TrayMenu::setEmptyText(const std::string &t) {
    if (t == empty_) return;
    empty_ = t;
    damage();
}

std::string TrayMenu::layout() const {
    std::string out;
    if (!open_) return out;
    float y = y_ + kPadY - scroll_ + (stack_.empty() ? 0.f : kBackH);
    for (const svc::MenuItem *it : currentItems()) {
        const float h = it->type == "separator" ? kSepH : rowH();
        if (it->type != "separator")
            out += "row " + std::to_string(int(x_ + w_ / 2)) + ' ' + std::to_string(int(y + h / 2)) + ' ' + it->label + (it->submenu || !it->items.empty() ? " >" : "") + (it->enabled ? "" : " (off)") + '\n';
        y += h;
    }
    return out;
}

void TrayMenu::step(int delta) {
    const auto items = currentItems();
    std::vector<int> pickable;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i]->type != "separator" && items[i]->enabled) pickable.push_back(int(i));
    }
    if (pickable.empty()) return;
    int pos = -1;
    for (int i = 0; i < int(pickable.size()); ++i) {
        if (pickable[i] == selected_) pos = i;
    }
    pos = (pos < 0) ? (delta > 0 ? 0 : int(pickable.size()) - 1)
                    : (pos + delta + int(pickable.size())) % int(pickable.size());
    selected_ = pickable[pos];
    damage();
}

bool TrayMenu::key(uint32_t sym) {
    if (!open_) return false;
    if (sym == XKB_KEY_Escape) {
        if (!stack_.empty()) leave();
        else close();
        return true;
    }
    if (sym == XKB_KEY_Up) return step(-1), true;
    if (sym == XKB_KEY_Down) return step(1), true;
    if (sym == XKB_KEY_Left && !stack_.empty()) return leave(), true;
    const auto items = currentItems();
    if (selected_ >= 0 && selected_ < int(items.size())) {
        const svc::MenuItem &it = *items[selected_];
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            activateItem(it);
            return true;
        }
        if (sym == XKB_KEY_Right && (it.submenu || !it.items.empty())) {
            activateItem(it);
            return true;
        }
    }
    return false;
}

bool TrayMenu::timer(ms_handle t) {
    if (!t || t != closeTimer_) return false;
    closeTimer_ = 0;
    destroyNode();
    return true;
}

bool TrayMenu::settled(ms_handle node) {
    if (!node || node != canvas_) return false;
    if (closing_) {
        if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
        destroyNode();
        return true;
    }
    heroSheet_.landed();
    return true;
}

void TrayMenu::paint(const ms_canvas_target &t) {
    if (!canvas_) return;
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    SkCanvas *c = painting.canvas();
    c->save();
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    const float s = float(t.width) / std::max(1.f, w_);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, w_, h_);
    const kit::Palette &P = ui_.pal();

    // Base card fill (compositor provides glass/rim/shadow; fill tints cleanly).
    // With none behind it (an opaque card's look), what is under it isn't to be read through it.
    kit::fill(ui_, {0, 0, w_, h_}, cfg_.radius, alpha(P.windowCard, cfg_.theme.glass && material_ != MS_MATERIAL_NONE ? 0.55f : 0.96f));

    {
        kit::Ui::Scope clip(ui_, {0, 0, w_, h_}, 0, -scroll_);
        float y = kPadY;

        if (!stack_.empty()) {
            const kit::Box row{kPadX, y, w_ - 2 * kPadX, kBackH};
            kit::stateLayer(ui_, "back", row, 10.f, P.colorOnSurface, {.flags = kit::kClick});
            kit::glyph(ui_, "chevron_left", row.x + 16.f, row.cy(), 18.f, P.colorOnSurface);
            kit::text(ui_, kit::elided(ui_, currentTitle(), {13.f, 600}, row.w - 40.f),
                      row.x + 32.f, kit::midBaseline(ui_, {13.f, 600}, row.y, row.h), {13.f, 600}, P.colorOnSurface, kit::Align::Left);
            y += kBackH;
        }

        const auto items = currentItems();
        if (items.empty()) {
            kit::text(ui_, empty_, w_ / 2, kit::midBaseline(ui_, {12.5f, 400}, y, rowH()), {12.5f, 400},
                      P.colorOnSurfaceVariant, kit::Align::Center);
        } else {
            for (size_t i = 0; i < items.size(); ++i) {
                const svc::MenuItem &it = *items[i];
                if (it.type == "separator") {
                    kit::fill(ui_, {kPadX + 6.f, y + kSepH / 2 - 0.5f, w_ - 2 * kPadX - 12.f, 1.f}, 0.f, P.outlineVariant);
                    y += kSepH;
                    continue;
                }
                const kit::Box row{kPadX, y, w_ - 2 * kPadX, rowH()};
                if (int(i) == selected_) {
                    kit::fill(ui_, row, 10.f, alpha(P.primary, 0.16f));
                }
                if (it.enabled) {
                    kit::stateLayer(ui_, "item:" + std::to_string(it.id), row, 10.f, P.colorOnSurface, {.flags = kit::kClick});
                }
                const Rgba fg = it.enabled ? P.colorOnSurface : P.colorOnSurfaceVariant;
                const float alphaMul = it.enabled ? 1.f : 0.45f;

                if (it.toggleState == 1) {
                    const char *g = it.toggleType == "radio" ? "radio_button_checked" : "check";
                    kit::glyph(ui_, g, row.x + 14.f, row.cy(), 16.f, kit::fade(P.primary, alphaMul));
                } else if (it.toggleType == "radio") {
                    kit::glyph(ui_, "radio_button_unchecked", row.x + 14.f, row.cy(), 16.f, kit::fade(P.colorOnSurfaceVariant, alphaMul));
                }

                const float textLeft = row.x + 28.f;
                const float shortcutW = it.shortcut.empty() ? 0.f : kit::textWidth(ui_, it.shortcut, {11.f, 400}) + 12.f;
                const bool hasSub = it.submenu || !it.items.empty();
                const float rightReserve = (hasSub ? 22.f : 10.f) + shortcutW;
                const std::string label = kit::elided(ui_, it.label, {13.f, 500}, std::max(40.f, row.w - 28.f - rightReserve));
                kit::text(ui_, label, textLeft, kit::midBaseline(ui_, {13.f, 500}, row.y, row.h), {13.f, 500}, kit::fade(fg, alphaMul), kit::Align::Left);

                if (!it.shortcut.empty()) {
                    kit::text(ui_, it.shortcut, row.right() - (hasSub ? 22.f : 10.f), kit::midBaseline(ui_, {11.f, 400}, row.y, row.h),
                              {11.f, 400}, kit::fade(P.colorOnSurfaceVariant, alphaMul), kit::Align::Right);
                }
                if (hasSub) {
                    kit::glyph(ui_, "chevron_right", row.right() - 12.f, row.cy(), 16.f,
                               kit::fade(P.colorOnSurfaceVariant, alphaMul));
                }
                y += rowH();
            }
        }
    }

    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) damage();
}

}  // namespace stillwater::ui
