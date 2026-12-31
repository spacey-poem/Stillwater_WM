#include "shell_ui/launcher/switcher_ui.hpp"

#include "shell_ui/base/hero.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace stillwater::ui {

using namespace kit;

namespace {
constexpr float kTileW = 108.f;
constexpr float kTileH = 106.f;
constexpr float kTileGap = 8.f;
constexpr float kIconSize = 52.f;
constexpr float kTilePadTop = 14.f;
constexpr float kTileLabelGap = 8.f;
constexpr float kPadX = 16.f;
constexpr float kPadTop = 16.f;
constexpr float kFooterGap = 10.f;
constexpr float kFooterH = 26.f;
constexpr float kPadBottom = 14.f;
constexpr float kMaxCardW = 920.f;
constexpr float kScreenMargin = 48.f;
}  // namespace

SwitcherUi::SwitcherUi(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath)
    : host_(host), gpu_(gpu), icons_(host, gpu, std::move(iconPath)) {}

SwitcherUi::~SwitcherUi() {
    if (node_) {
        gpu_.forget(node_);
        host_.nodeDestroy(node_);
    }
}

void SwitcherUi::computeLayout() {
    const int n = static_cast<int>(items_.size());
    if (n <= 0 || cfg_.screenWidth <= 0 || cfg_.screenHeight <= 0) {
        w_ = h_ = 0;
        cols_ = rows_ = 1;
        return;
    }
    const float availW = std::max(kTileW + 2 * kPadX, std::min(kMaxCardW, float(cfg_.screenWidth) - kScreenMargin));
    const int maxCols = std::max(1, static_cast<int>(std::floor((availW - 2 * kPadX + kTileGap) / (kTileW + kTileGap))));
    cols_ = std::min(n, maxCols);
    rows_ = (n + cols_ - 1) / cols_;

    w_ = 2 * kPadX + float(cols_) * kTileW + float(std::max(0, cols_ - 1)) * kTileGap;
    const float gridH = float(rows_) * kTileH + float(std::max(0, rows_ - 1)) * kTileGap;
    h_ = kPadTop + gridH + kFooterGap + kFooterH + kPadBottom;
}

ms_rect SwitcherUi::box() const {
    if (w_ <= 0 || h_ <= 0 || cfg_.screenWidth <= 0 || cfg_.screenHeight <= 0) return {};
    const int32_t x = int32_t(std::round((float(cfg_.screenWidth) - w_) / 2.f));
    const int32_t y = int32_t(std::round((float(cfg_.screenHeight) - h_) / 2.f));
    return {x, y, int32_t(std::ceil(w_)), int32_t(std::ceil(h_))};
}

void SwitcherUi::ensureNode() {
    if (!node_) node_ = host_.nodeCreate(MS_NODE_CANVAS);
}

void SwitcherUi::place(bool animate) {
    if (!node_) return;
    const ms_rect b = box();
    if (b.w <= 0 || b.h <= 0) return;
    const float cardRadius = shapeRadius(cfg_.windowRadius, float(b.h));
    Node n;
    n.screen()
        .rect(b.x, b.y, b.w, b.h)
        .z(cfg_.z)
        .radius(cardRadius)
        .material(shown_ ? static_cast<decltype(MS_MATERIAL_NONE)>(material_) : MS_MATERIAL_NONE)
        .opacity(shown_ ? 1.f : 0.f)
        .rim(true)
        .shadow(true)
        .catchPointer(shown_);
    if (!animate) n.instant();
    host_.nodeSet(node_, n);
}

void SwitcherUi::update(const SwitcherConfig &cfg) {
    const bool geom = cfg.screenWidth != cfg_.screenWidth || cfg.screenHeight != cfg_.screenHeight ||
                      cfg.scale != cfg_.scale || cfg.z != cfg_.z || cfg.windowRadius != cfg_.windowRadius;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (!shown_ || cfg_.screenWidth <= 0 || cfg_.screenHeight <= 0 || !node_) return;
    if (geom) {
        computeLayout();
        const int32_t tw = int32_t(std::lround(w_ * float(cfg_.scale)));
        const int32_t th = int32_t(std::lround(h_ * float(cfg_.scale)));
        if (tw != texW_ || th != texH_) {
            texW_ = tw;
            texH_ = th;
            host_.canvasSize(node_, texW_, texH_, false);
        }
        place(false);
    }
    if (geom || themed) host_.canvasDamage(node_);
}

void SwitcherUi::setGlass(uint32_t material) {
    if (material == material_) return;
    material_ = material;
    if (node_ && shown_) host_.nodeSet(node_, Node().material(material));
}

void SwitcherUi::show(std::vector<SwitcherItem> items, int index) {
    if (cfg_.screenWidth <= 0 || cfg_.screenHeight <= 0 || items.empty()) return;
    ensureNode();
    if (!node_) return;

    items_ = std::move(items);
    index_ = std::clamp(index, 0, static_cast<int>(items_.size()) - 1);

    const float prevW = w_, prevH = h_;
    computeLayout();
    const int32_t tw = int32_t(std::lround(w_ * float(cfg_.scale)));
    const int32_t th = int32_t(std::lround(h_ * float(cfg_.scale)));
    if (tw != texW_ || th != texH_) {
        texW_ = tw;
        texH_ = th;
        host_.canvasSize(node_, texW_, texH_, false);
    }

    if (!shown_) {
        ui_.reset();
        place(false);
        shown_ = true;
        place(true);
    } else if (prevW != w_ || prevH != h_) {
        place(true);
    }
    host_.canvasDamage(node_);
}

void SwitcherUi::hide() {
    if (!shown_) return;
    shown_ = false;
    pointerIn_ = false;
    ui_.pointerLeave();
    place(true);
}

void SwitcherUi::pointer(double x, double y) {
    if (!shown_ || !node_) return;
    const ms_rect b = box();
    const bool inside = x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
    if (inside) {
        pointerIn_ = true;
        if (ui_.pointerMove(x - b.x, y - b.y)) host_.canvasDamage(node_);
    } else if (pointerIn_) {
        pointerIn_ = false;
        ui_.pointerLeave();
        if (ui_.takeDirty()) host_.canvasDamage(node_);
    }
}

bool SwitcherUi::button(uint32_t button, bool pressed) {
    if (!shown_ || !node_) return false;
    if (!pointerIn_) return false;
    const Event ev = pressed ? ui_.press(button) : ui_.release(button);
    if (ui_.takeDirty()) host_.canvasDamage(node_);
    std::string rest;
    if (ev.kind == Event::Click && ev.under("tile:", &rest)) {
        const int idx = std::atoi(rest.c_str());
        if (idx >= 0 && idx < static_cast<int>(items_.size()) && onSelect_) onSelect_(idx);
    }
    return true;
}

void SwitcherUi::paint(const ms_canvas_target &t) {
    if (w_ <= 0 || h_ <= 0) return;
    Gpu::Painting painting(gpu_, node_, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    const float s = float(t.width) / w_;
    cv->save();
    cv->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    cv->scale(s, s);

    const float cardRadius = shapeRadius(cfg_.windowRadius, h_);
    ui_.begin(cv, gpu_, cfg_.theme, host_.timeMs(), cfg_.windowRadius, w_, float(t.height) / s);
    const Palette &P = ui_.pal();

    Rgba body = hero::barFill(cfg_.theme);
    if (cfg_.theme.glass && body.a >= 0.999f) {
        const float a = cfg_.theme.cardOpacity < 0.999f ? cfg_.theme.cardOpacity : 0.72f;
        body = alpha(P.windowCard, P.windowCard.a * a);
    }
    fill(ui_, {0, 0, w_, h_}, cardRadius, body);

    icons_.frame(12);
    const float tileRadius = shapeRadius(cfg_.windowRadius, kTileH);

    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        const int row = i / cols_;
        const int col = i % cols_;
        // Center the last row if it has fewer items than cols_
        const int rowCount = (row == rows_ - 1) ? (static_cast<int>(items_.size()) - row * cols_) : cols_;
        const float rowW = float(rowCount) * kTileW + float(std::max(0, rowCount - 1)) * kTileGap;
        const float rowStartX = (w_ - rowW) / 2.f;

        const float tx = rowStartX + float(col) * (kTileW + kTileGap);
        const float ty = kPadTop + float(row) * (kTileH + kTileGap);
        const Box tile{tx, ty, kTileW, kTileH};

        const std::string hitId = "tile:" + std::to_string(i);
        const bool hovered = ui_.hit(hitId, tile, tileRadius, kClick);
        const bool selected = (i == index_);
        const bool pressed = ui_.pressed(hitId);

        if (selected) {
            fill(ui_, tile, tileRadius, fade(P.primaryContainer, 0.85f));
            stroke(ui_, tile, tileRadius, 1.5f, fade(P.primary, 0.75f));
        } else if (pressed) {
            fill(ui_, tile, tileRadius, fade(P.colorOnSurface, ui_.style().states.press));
        } else if (hovered) {
            fill(ui_, tile, tileRadius, fade(P.colorOnSurface, ui_.style().states.hover));
        }

        const Box iconBox{tx + (kTileW - kIconSize) / 2.f, ty + kTilePadTop, kIconSize, kIconSize};
        const std::string &iconKey = items_[i].icon.empty() ? items_[i].appId : items_[i].icon;
        if (!icons_.draw(ui_, iconKey, iconBox.sk(), AppIcons::Fx{})) ui_.wake();

        const float labelY = iconBox.bottom() + kTileLabelGap;
        const Box labelBox{tx + 6.f, labelY, kTileW - 12.f, kTileH - (labelY - ty) - 6.f};
        const std::string &appLabel = items_[i].appName.empty()
                                          ? (!items_[i].appId.empty() ? items_[i].appId : items_[i].title)
                                          : items_[i].appName;
        const Rgba labelCol = selected ? P.colorOnPrimaryContainer : P.colorOnSurface;
        kit::label(ui_, appLabel, labelBox, selected ? type::labelMedium.bold(600) : type::labelMedium, labelCol, Align::Center);
    }

    if (index_ >= 0 && index_ < static_cast<int>(items_.size())) {
        const SwitcherItem &sel = items_[index_];
        const std::string &title = !sel.title.empty() ? sel.title : (!sel.appName.empty() ? sel.appName : sel.appId);
        const float footerY = h_ - kPadBottom - kFooterH;
        const Box sepBox{kPadX, footerY - kFooterGap / 2.f, w_ - 2 * kPadX, 1.f};
        fill(ui_, sepBox, 0.f, fade(P.outlineVariant, 0.35f));
        const Box titleBox{kPadX, footerY, w_ - 2 * kPadX, kFooterH};
        kit::label(ui_, title, titleBox, type::bodyMedium, P.colorOnSurfaceVariant, Align::Center);
    }

    ui_.end();
    if (ui_.moving()) host_.canvasDamage(node_);
    cv->restore();
    painting.done();
}

std::string SwitcherUi::describe() const {
    std::ostringstream o;
    const ms_rect b = box();
    o << (shown_ ? "up" : "down") << " items " << items_.size() << " index " << index_
      << " at " << b.x << "," << b.y << " " << b.w << "x" << b.h;
    return o.str();
}

}  // namespace stillwater::ui
