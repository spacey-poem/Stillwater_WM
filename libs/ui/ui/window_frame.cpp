#include "ui/window_frame.hpp"

#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "util/icons.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#include <algorithm>
#include <cmath>

namespace stillwater::ui {

using namespace kit;

struct WindowFrame::State {
    FrameSpec spec;
    int32_t texW = 0, texH = 0;
    sk_sp<SkImage> icon;
    std::string iconFor;  // the appId `icon` was loaded for
    bool iconTried = false;
    uint64_t iconEpoch = 0;  // iface::iconEpoch() at the try: a miss looks again after an agent's answer
    bool painted = false;
};

namespace {
constexpr int kIconRaster = 64;  // px the app's icon is rasterized at, once
// Material Symbols names of the three buttons (the maximized one restores).
const char *const kGlyphs[3] = {"remove", "crop_square", "close"};
const char *const kGlyphRestore = "filter_none";

float outerW(const FrameSpec &s) { return float(s.contentW + 2 * frame::kEdge); }
float outerH(const FrameSpec &s) { return float(s.contentH + frame::kBar + frame::kEdge); }
}  // namespace

WindowFrame::WindowFrame(const Host &host, Gpu &gpu) : host_(host), gpu_(gpu) {}

WindowFrame::~WindowFrame() {
    for (auto &[node, s] : states_) {
        gpu_.forget(node);
        host_.nodeDestroy(node);
    }
}

ms_handle WindowFrame::create() {
    const ms_handle node = host_.nodeCreate(MS_NODE_CANVAS);
    if (node) states_[node] = std::make_unique<State>();
    return node;
}

void WindowFrame::destroy(ms_handle node) {
    if (!node) return;
    states_.erase(node);
    gpu_.forget(node);
    host_.nodeDestroy(node);
}

void WindowFrame::configure(ms_handle node, const FrameSpec &spec) {
    auto it = states_.find(node);
    if (it == states_.end()) return;
    State &s = *it->second;
    const bool same = s.painted && s.spec.contentW == spec.contentW && s.spec.contentH == spec.contentH && s.spec.scale == spec.scale &&
                      s.spec.appId == spec.appId && s.spec.title == spec.title && s.spec.island == spec.island &&
                      s.spec.maximized == spec.maximized;
    if (same) return;
    const bool resized = s.texW == 0 || s.spec.contentW != spec.contentW || s.spec.contentH != spec.contentH || s.spec.scale != spec.scale;
    if (s.spec.appId != spec.appId) {
        s.icon.reset();
        s.iconTried = false;
    }
    s.spec = spec;
    s.painted = true;
    if (resized) {
        s.texW = std::max(1, int32_t(std::lround(outerW(spec) * float(spec.scale))));
        s.texH = std::max(1, int32_t(std::lround(outerH(spec) * float(spec.scale))));
        host_.canvasSize(node, s.texW, s.texH, false);  // damages it whole
    }
    // The bar is all there is to draw.
    const int32_t barH = std::min(s.texH, int32_t(std::ceil(float(frame::kBar) * float(spec.scale))));
    host_.canvasDamage(node, ms_rect{0, 0, s.texW, barH});
}

void WindowFrame::paint(ms_handle node, const ms_canvas_target &t) {
    auto it = states_.find(node);
    if (it == states_.end() || t.width <= 0) return;
    State &s = *it->second;
    if (const int64_t stamp = themeStamp(); stamp != themeStamp_) {
        themeStamp_ = stamp;
        Theme th;
        if (loadTheme(th)) theme_ = th;
    }
    Gpu::Painting painting(gpu_, node, t);
    if (!painting.canvas()) return;
    SkCanvas *cv = painting.canvas();
    // The bounds of what is damaged (the bar; all of it when fresh).
    int32_t x0 = t.width, y0 = t.height, x1 = 0, y1 = 0;
    for (uint32_t i = 0; i < t.ndamage; ++i) {
        x0 = std::min(x0, t.damage[i].x);
        y0 = std::min(y0, t.damage[i].y);
        x1 = std::max(x1, t.damage[i].x + t.damage[i].w);
        y1 = std::max(y1, t.damage[i].y + t.damage[i].h);
    }
    if (t.fresh || t.ndamage == 0) x0 = 0, y0 = 0, x1 = t.width, y1 = t.height;
    cv->save();
    cv->clipRect(SkRect::MakeLTRB(x0, y0, x1, y1));
    cv->clear(SK_ColorTRANSPARENT);
    const float k = float(t.width) / outerW(s.spec);
    cv->scale(k, k);
    ui_.begin(cv, gpu_, theme_, host_.timeMs(), 12.f, outerW(s.spec), outerH(s.spec));
    draw(s);
    ui_.end();
    cv->restore();
    painting.done();
}

void WindowFrame::draw(State &s) {
    Ui &ui = ui_;
    SkCanvas *cv = ui.canvas();
    const Palette &P = ui.pal();
    const FrameSpec &f = s.spec;
    const float W = outerW(f);

    // The island: the three buttons on the decoration palette's colour.
    const float islandX = W - frame::kEdge - frame::kIslandW, islandY = float(frame::kBar - frame::kButton) / 2;
    const Rgba island = f.island;
    fill(ui, {islandX, islandY, float(frame::kIslandW), float(frame::kButton)}, frame::kButton / 2.f, island);
    for (int i = 0; i < 3; ++i) {
        const float cx = islandX + frame::kIslandPad + float(i * frame::kButton) + frame::kButton / 2.f;
        glyph(ui, i == 1 && f.maximized ? kGlyphRestore : kGlyphs[i], cx, islandY + frame::kButton / 2.f, frame::kGlyph, P.colorOnSurface, 0, 500);
    }

    // The app's icon at the left.
    const float iconX = float(frame::kEdge + 4), iconY = float(frame::kBar - frame::kIcon) / 2;
    if (!s.iconTried || (!s.icon && s.iconEpoch != iface::iconEpoch())) {
        s.iconTried = true;
        s.iconEpoch = iface::iconEpoch();
        const std::string path = iface::iconPathFor(f.appId);
        if (!path.empty()) {
            SkBitmap bm;
            bm.allocPixels(SkImageInfo::Make(kIconRaster, kIconRaster, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
            if (host_.iconRgba(path, kIconRaster, static_cast<uint8_t *>(bm.getPixels()))) s.icon = bm.asImage();
        }
    }
    if (s.icon)
        cv->drawImageRect(s.icon, SkRect::MakeXYWH(iconX, iconY, frame::kIcon, frame::kIcon), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear));

    // The title between the icon and the island.
    const float tx0 = iconX + frame::kIcon + 8, tx1 = islandX - 8;
    if (!f.title.empty() && tx1 > tx0) label(ui, f.title, {tx0, 0, tx1 - tx0, float(frame::kBar)}, type::labelLarge, P.colorOnSurface, Align::Center);
}

}  // namespace stillwater::ui
