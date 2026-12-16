// Pill: a sample bar style (stillwater/bar_style.hpp). A floating pill centred on the top edge:
// the start button, a dot per window of the active workspace (the focused one wide), the
// clock. Popouts drop out of it fused to its lower edge, like the built-in top bar's.
//
// What a style does, all of it here: lay itself out from the BarModel, keep one canvas node
// placed and sized, paint it with the kit, say what is under the pointer (the keys the host
// opens popouts and runs actions for: "start", "clock", "win:<id>", ...), and where each popout
// opens. Everything else (the popouts, the actions, the status icons' sheets) is the host's.
#include "stillwater/bar_style.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/ui.hpp"
#include "ui/skia_gpu.hpp"

#include "include/core/SkCanvas.h"

#include <cmath>
#include <optional>
#include <ctime>
#include <sstream>

namespace {

using namespace stillwater;
namespace kit = stillwater::ui::kit;

constexpr float kH = 36, kTop = 6, kPad = 4, kBtn = 28, kDot = 10, kDotWide = 26, kGap = 6, kClockW = 64;

class PillBar final : public ui::BarView {
public:
    PillBar(const Host &host, ui::Gpu &gpu) : host_(host), gpu_(gpu) {}
    ~PillBar() override {
        if (canvas_) host_.nodeDestroy(canvas_);
    }

    void update(const ui::BarModel &model, const ui::Theme &theme) override {
        const bool changed = !(model == model_) || !theme_ || !(*theme_ == theme);
        model_ = model;
        theme_ = theme;
        layout();
        if (!canvas_) canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
        if (!canvas_) return;
        host_.nodeSet(canvas_, Node().screen().rect(int32_t(x_), int32_t(kTop), int32_t(w_), int32_t(kH)).radius(kH / 2).z(model_.z)
                                   .shadow(true).rim(true).catchPointer(model_.catchInput).instant());
        host_.canvasSize(canvas_, int32_t(std::lround(w_ * model_.scale)), int32_t(std::lround(kH * model_.scale)), false);
        if (changed) host_.canvasDamage(canvas_);
    }

    // The clock moves on once a minute; the host ticks often enough.
    void tick() override {
        const std::string now = clock();
        if (now != shownClock_ && canvas_) host_.canvasDamage(canvas_);
    }

    void pointer(double x, double y) override {
        ui_.pointerMove(x - x_, y - kTop);
        std::string key;
        if (y >= kTop && y < kTop + kH && x >= x_ && x < x_ + w_)
            for (const Target &t : targets_)
                if (x - x_ >= t.x && x - x_ < t.x + t.w) key = t.key;
        if (key != hovered_ && canvas_) host_.canvasDamage(canvas_);
        hovered_ = key;
    }
    void button(bool pressed) override {
        if (pressed) ui_.press(kit::Ui::kLeftButton);
        else ui_.release(kit::Ui::kLeftButton);
        if (canvas_) host_.canvasDamage(canvas_);
    }

    void paint(const ms_canvas_target &t) override {
        ui::Gpu::Painting painting(gpu_, canvas_, t);
        SkCanvas *c = painting.canvas();
        if (!c || !theme_) return;
        c->save();
        c->drawColor(SK_ColorTRANSPARENT, SkBlendMode::kSrc);
        c->scale(float(t.width) / w_, float(t.width) / w_);
        ui_.begin(c, gpu_, *theme_, host_.timeMs(), model_.windowRadius, w_, kH);
        const kit::Palette &P = ui_.pal();
        kit::rect(ui_, {0, 0, w_, kH}, kH / 2, P.surfaceContainer, 1, kit::fade(P.outlineVariant, 0.5f));
        for (const Target &tg : targets_) {
            const bool hot = tg.key == hovered_;
            if (tg.key == "start") {
                if (hot) kit::circle(ui_, tg.x + tg.w / 2, kH / 2, kBtn / 2, kit::fade(P.colorOnSurface, 0.08f));
                kit::glyph(ui_, model_.startOpen ? "close" : "apps", tg.x + tg.w / 2, kH / 2, 20, P.colorOnSurface);
            } else if (tg.key == "clock") {
                shownClock_ = clock();
                kit::label(ui_, shownClock_, {tg.x, 0, tg.w, kH}, kit::type::labelLarge.tnum(), hot ? P.primary : P.colorOnSurface,
                           kit::Align::Center);
            } else {  // a window
                const bool focused = tg.focused;
                kit::rect(ui_, {tg.x, (kH - kDot) / 2, tg.w, kDot}, kDot / 2,
                          focused ? P.primary : kit::fade(P.colorOnSurface, hot ? 0.7f : 0.4f));
            }
        }
        ui_.end();
        c->restore();
        painting.done();
        if (ui_.moving()) host_.canvasDamage(canvas_);
    }

    ms_handle canvas() const override { return canvas_; }
    const std::string &hovered() const override { return hovered_; }
    bool full() const override { return true; }
    bool catchesInput() const override { return model_.catchInput; }

    // A plugin reload hands the canvas on: the new version adopts it instead of making another.
    std::string stash() const override { return std::to_string(canvas_); }
    void adopt(std::string_view s) override {
        std::istringstream in{std::string(s)};
        in >> canvas_;
    }
    void release() override { canvas_ = 0; }

    bool targetRect(const std::string &key, ms_rect &out) const override {
        for (const Target &t : targets_)
            if (t.key == key) {
                out = {int32_t(x_ + t.x), int32_t(kTop + (kH - kBtn) / 2), int32_t(t.w), int32_t(kBtn)};
                return true;
            }
        return false;
    }
    float targetRadius(const std::string &) const override { return kBtn / 2; }

    // Every popout drops from the pill's lower edge (fused: hero::Spec's drop, `top` the strip).
    ui::PopoutAnchor anchor(const char *, float) const override {
        ui::PopoutAnchor a;
        a.top = kTop + kH;
        return a;
    }

private:
    struct Target {
        std::string key;
        float x = 0, w = 0;
        bool focused = false;
    };

    static std::string clock() {
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
        localtime_r(&t, &tm);
        char b[8];
        std::strftime(b, sizeof b, "%H:%M", &tm);
        return b;
    }

    void layout() {
        targets_.clear();
        float x = kPad;
        targets_.push_back({"start", x, kBtn});
        x += kBtn + kGap * 2;
        for (const ui::BarGroup &g : model_.groups) {
            if (!g.active) continue;
            for (const ui::BarCell &cell : g.cells) {
                const float w = cell.focused ? kDotWide : kDot;
                targets_.push_back({"win:" + std::to_string(cell.window), x, w, cell.focused});
                x += w + kGap;
            }
        }
        x += kGap;
        targets_.push_back({"clock", x, kClockW});
        x += kClockW + kPad;
        w_ = std::round(x);
        x_ = std::round((float(model_.width) - w_) / 2);
    }

    const Host &host_;
    ui::Gpu &gpu_;
    kit::Ui ui_;
    ms_handle canvas_ = 0;
    ui::BarModel model_;
    std::optional<ui::Theme> theme_;
    std::vector<Target> targets_;
    std::string hovered_, shownClock_;
    float x_ = 0, w_ = 200;
};

class PillStyle final : public bar::BarStylePlugin {
public:
    bar::BarStyleSpec spec() const override {
        bar::BarStyleSpec s;
        s.id = "pill";
        s.title = "Pill";
        s.description = "A floating pill on the top edge: start, the windows, the clock.";
        s.edge = bar::StyleEdge::Top;
        s.frame = bar::PopoutFrame::Fused;
        s.horizontalWorkspaces = true;
        s.thickness = int(kTop + kH);
        s.position = 50;
        return s;
    }
    ui::BarView *create(const bar::BarStyleContext &ctx) override { return new PillBar(ctx.host, ctx.gpu); }
};

}  // namespace

STILLWATER_BAR_STYLE_PLUGIN(PillStyle)
