#include "ui/kit/scroll_box.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkMatrix.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui::kit {

void ScrollBox::wheel(double dy, int32_t v120, uint32_t source) {
    const float d = float(scrollDelta(dy, v120, source));
    if (d == 0.f) return;
    if (source == 0 && v120 != 0) {
        target_ = std::clamp(target_ + d, 0.f, std::max(0.f, maxScroll_));
        animating_ = std::abs(target_ - scroll_) > 0.001f;
        wheelUsed_ = true;
    } else {
        target_ = std::clamp(scroll_ + d, 0.f, std::max(0.f, maxScroll_));
        scroll_ = target_;
        animating_ = false;
        wheelUsed_ = false;
    }
}

void ScrollBox::scrollBy(float px) {
    if (px == 0.f) return;
    target_ = std::clamp(target_ + px, 0.f, std::max(0.f, maxScroll_));
    animating_ = std::abs(target_ - scroll_) > 0.001f;
    wheelUsed_ = true;
}

void ScrollBox::jumpTo(float px) {
    target_ = std::clamp(px, 0.f, std::max(0.f, maxScroll_));
    scroll_ = target_;
    animating_ = false;
    wheelUsed_ = false;
}

float ScrollBox::step(Ui &ui, const std::string &id, Box view, float contentH, bool drawBar) {
    maxScroll_ = std::max(0.f, contentH - view.h);
    target_ = std::clamp(target_, 0.f, maxScroll_);
    if (!wheelUsed_ && !animating_) {
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
        target_ = scroll_;
    }

    if (animating_) {
        scroll_ = ui.ease(id + "#scroll", target_, "quick", true);
        if (std::abs(scroll_ - target_) <= 0.05f) {
            scroll_ = target_;
            ui.snap(id + "#scroll", scroll_);
            animating_ = false;
        } else {
            ui.wake();
        }
    } else {
        scroll_ = std::clamp(scroll_, 0.f, maxScroll_);
        ui.snap(id + "#scroll", scroll_);
    }

    ui.hit(id, view, 0, kWheel);

    if (drawBar && contentH > view.h + 1.f) {
        const Box barBox{view.right() - 6.f, view.y + 4.f, 4.f, std::max(0.f, view.h - 8.f)};
        scrollBar(ui, id + "#bar", barBox, {scroll_, contentH, view.h, false, true});
    }

    return pixelOffset(ui, scroll_);
}

void ScrollBox::draw(Ui &ui, const std::string &id, Box view, float contentH, uint64_t contentHash,
                     const std::function<void(Ui &tileUi)> &drawContent, bool drawBar) {
    if (view.w <= 0.f || view.h <= 0.f) return;

    const float sy = step(ui, id, view, contentH, false);
    const bool scrollingNow = animating_ || std::abs(sy - prevScroll_) > 0.001f;
    prevScroll_ = sy;

    SkCanvas *c = ui.canvas();
    const SkMatrix m = deviceMatrix(ui);
    const float devScale = std::max(0.5f, float(std::hypot(m.getScaleX(), m.getSkewY())));

    const float totalH = std::max(1.f, contentH);
    const float visTop = std::max(0.f, sy);
    const float visBot = std::min(totalH, sy + view.h);
    const int firstTile = std::max(0, int(std::floor(visTop / kTileH)));
    const int lastTile = std::max(firstTile, int(std::floor(std::max(0.f, visBot - 0.001f) / kTileH)));

    ++frame_;
    c->save();
    c->clipRect(view.sk());

    for (int t = firstTile; t <= lastTile; ++t) {
        const float tileTopY = float(t) * kTileH;
        const float tileH = std::min(kTileH, std::max(1.f, totalH - tileTopY));
        const int pxW = std::max(1, int(std::ceil(view.w * devScale)));
        const int pxH = std::max(1, int(std::ceil(tileH * devScale)));
        const SkPoint at = devicePoint(ui, view.x, view.y + tileTopY - sy);
        const SkRect dst = SkRect::MakeXYWH(at.fX, at.fY, float(pxW) / devScale, float(pxH) / devScale);

        auto it = tiles_.find(t);
        if (it == tiles_.end() || it->second.hash != contentHash || !it->second.image ||
            std::abs(it->second.w - view.w) >= 0.5f || std::abs(it->second.h - tileH) >= 0.5f ||
            std::abs(it->second.scale - devScale) >= 0.01f) {
            const SkImageInfo info = SkImageInfo::MakeN32Premul(pxW, pxH);
            sk_sp<SkSurface> off = c->makeSurface(info);
            if (!off) off = SkSurfaces::Raster(info);
            if (off) {
                SkCanvas *oc = off->getCanvas();
                oc->clear(SK_ColorTRANSPARENT);
                oc->scale(devScale, devScale);
                Ui tileUi;
                tileUi.begin(oc, ui.gpu(), ui.theme(), ui.now(), ui.windowRadius(), view.w, tileH);
                {
                    Ui::Scope sc(tileUi, {0.f, 0.f, view.w, tileH}, 0.f, -tileTopY, false);
                    drawContent(tileUi);
                }
                tileUi.end();
                tiles_[t] = {contentHash, view.w, tileH, devScale, off->makeImageSnapshot(), frame_};
                it = tiles_.find(t);
            }
        }

        if (it != tiles_.end() && it->second.image) {
            it->second.lastUsedFrame = frame_;
            const SkRect src = SkRect::MakeWH(float(pxW), float(pxH));
            const SkSamplingOptions sampling(scrollingNow ? SkFilterMode::kLinear : SkFilterMode::kNearest);
            c->drawImageRect(it->second.image, src, dst, sampling, nullptr, SkCanvas::kFast_SrcRectConstraint);
        }
    }

    c->restore();

    // Evict stale tiles far outside the active window to keep FBO memory bounded.
    if (tiles_.size() > 16) {
        for (auto it = tiles_.begin(); it != tiles_.end();) {
            if (frame_ - it->second.lastUsedFrame > 120) it = tiles_.erase(it);
            else ++it;
        }
    }

    if (drawBar && contentH > view.h + 1.f) {
        const Box barBox{view.right() - 6.f, view.y + 4.f, 4.f, std::max(0.f, view.h - 8.f)};
        scrollBar(ui, id + "#bar", barBox, {sy, contentH, view.h, false, true});
    }
}

}  // namespace stillwater::ui::kit
