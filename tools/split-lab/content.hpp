// What the interface draws: a bar and a popout made with the shell's own kit (libs/ui), the same code whoever paints it. State
// is all the core tells it per frame; the clock in it is the frame's, so every painter draws the same pictures.
#pragma once

#include "gfx.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkPicture.h"
#include "include/core/SkRegion.h"
#include "include/core/SkSurface.h"
#include "ui/bar_theme.hpp"
#include "ui/kit/controls.hpp"
#include "ui/kit/frame_damage.hpp"
#include "ui/kit/paint.hpp"
#include "ui/kit/ui.hpp"
#include "ui/skia_gpu.hpp"

#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace splitlab {

namespace kit = stillwater::ui::kit;

enum Canvas : int32_t { kBar = 0, kPopout = 1, kCanvases = 2 };
inline constexpr float kBarH = 48, kPopW = 400, kPopH = 640;

struct State {
    uint64_t ms = 0;    // the frame's clock
    uint32_t frame = 0;
    float px = -1, py = -1;  // the pointer, in the canvas
    float level = 0.4f, scroll = 0;
    uint32_t stallMs = 0;    // the interface hangs in this paint
    uint32_t crash = 0;      // it dies in this paint
};

inline std::unique_ptr<stillwater::ui::Gpu> makeGpu() {
    return std::make_unique<stillwater::ui::Gpu>(stillwater::ui::GpuEnv{
        [](const char *name) { return reinterpret_cast<void *>(eglGetProcAddress(name)); },
        [](int level, const std::string &m) {
            if (level < 2) std::fprintf(stderr, "split-lab/skia: %s\n", m.c_str());
        }});
}

// One canvas's drawing: records a frame, works out what changed for a buffer of some age.
class Content {
public:
    Content(Canvas which, float w, float h, float scale) : which_(which), w_(w), h_(h), scale_(scale) {}

    // The frame as a picture; region(): what of it a buffer `age` paints old lacks (0: a new one). False: nothing changed.
    bool record(stillwater::ui::Gpu &gpu, const stillwater::ui::Theme &theme, const State &s, int age) {
        if (s.crash) abort();
        if (s.stallMs) usleep(s.stallMs * 1000);
        if (s.px >= 0) ui_.pointerMove(s.px, s.py);
        SkCanvas *c = fd_.begin(w_, h_, scale_);
        ui_.begin(c, gpu, theme, s.ms, 18, w_, h_);
        ui_.setPixelScale(scale_);
        if (which_ == kBar) bar(s);
        else popout(s);
        ui_.end();
        region_ = fd_.end(age);
        return !region_.isEmpty();
    }
    const SkRegion &region() const { return region_; }
    sk_sp<SkPicture> picture() const { return fd_.lastPicture(); }
    float scale() const { return scale_; }

    static void replay(SkSurface *surface, const sk_sp<SkPicture> &picture, const SkRegion &region, float scale) {
        SkCanvas *c = surface->getCanvas();
        c->save();
        c->clipRegion(region);
        c->clear(SK_ColorTRANSPARENT);
        c->scale(scale, scale);
        c->drawPicture(picture);
        c->restore();
    }

private:
    void bar(const State &s) {
        const auto &p = ui_.pal();
        float x = 8;
        static const char *apps[] = {"apps", "home", "folder", "terminal", "language", "mail", "music_note", "photo_library", "edit_note", "code"};
        for (const char *a : apps) {
            kit::IconButtonSpec b;
            b.icon = a;
            b.checked = b.checkable = std::string(a) == "terminal";
            kit::iconButton(ui_, std::string("app/") + a, x, 4, b);
            x += 46;
        }
        kit::text(ui_, "Split lab", x + 12, kit::midBaseline(ui_, kit::type::bodyMedium, 0, h_), kit::type::bodyMedium, p.colorOnSurface);
        // Something of the bar moves on every frame: a level that follows the sound.
        for (int i = 0; i < 24; ++i) {
            const float k = 0.5f + 0.5f * std::sin(float(s.ms) * 0.006f + float(i) * 0.7f);
            const float h = 4 + 24 * k;
            kit::fill(ui_, {w_ / 2 + 60 + float(i) * 7, (h_ - h) / 2, 4, h}, 2, p.primary);
        }
        char clock[32];
        std::snprintf(clock, sizeof clock, "%02d:%02d:%02d", 13, int(s.ms / 60000 % 60), int(s.ms / 1000 % 60));
        kit::text(ui_, clock, w_ - 16, kit::midBaseline(ui_, kit::type::titleSmall, 0, h_), kit::type::titleSmall, p.colorOnSurface, kit::Align::Right);
        x = w_ - 100;
        for (const char *g : {"battery_full", "wifi", "bluetooth", "volume_up", "notifications"}) {
            x -= 36;
            kit::glyph(ui_, g, x, h_ / 2, 20, p.colorOnSurfaceVariant, 1);
        }
    }

    void popout(const State &s) {
        const auto &p = ui_.pal();
        kit::text(ui_, "Quick settings", 20, kit::midBaseline(ui_, kit::type::titleMedium, 12, 40), kit::type::titleMedium, p.colorOnSurface);
        kit::IconButtonSpec gear;
        gear.icon = "settings";
        kit::iconButton(ui_, "gear", w_ - 52, 12, gear);
        const char *names[] = {"Volume", "Brightness", "Microphone"};
        const char *icons[] = {"volume_up", "brightness_6", "mic"};
        for (int i = 0; i < 3; ++i) {
            const float y = 64 + float(i) * 48;
            const float v = std::fmod(s.level + float(i) * 0.23f, 1.f);
            kit::glyph(ui_, icons[i], 32, y + 14, 20, p.colorOnSurfaceVariant, 1);
            kit::LevelSliderSpec l;
            l.range.value = v * 100;
            kit::levelSlider(ui_, names[i], {56, y, w_ - 130, 28}, l);
            kit::text(ui_, std::to_string(int(v * 100)) + " %", w_ - 20, kit::midBaseline(ui_, kit::type::labelLarge, y, 28), kit::type::labelLarge, p.colorOnSurface, kit::Align::Right);
        }
        // A list on the move: most of the popout is new on every frame.
        const kit::Box view{8, 216, w_ - 16, h_ - 224};
        constexpr int kRows = 40;
        constexpr float kRowH = 60;
        const float off = kit::pixelOffset(ui_, s.scroll);
        kit::Ui::Scope clip(ui_, view, 0, -off);
        static const char *rowIcons[] = {"wifi", "bluetooth", "dark_mode", "do_not_disturb_on", "vpn_key", "print"};
        for (int i = int(off / kRowH); i < kRows && float(i) * kRowH < off + view.h; ++i) {
            kit::ListRowSpec r;
            r.icon = rowIcons[i % 6];
            r.text = "Network and device " + std::to_string(i + 1);
            r.supportingText = i % 3 ? "Connected, 5 GHz, signal " + std::to_string(40 + i) + " %" : "Saved, not in range";
            r.checked = i % 4 == 0;
            r.trailingWidth = 64;
            const std::string id = "row/" + std::to_string(i);
            const kit::Box t = kit::listRow(ui_, id, {view.x, view.y + float(i) * kRowH, view.w, 56}, r);
            kit::toggleSwitch(ui_, id + "/sw", t.x + t.w - kit::kSwitchW - 8, t.y + (t.h - kit::kSwitchH) / 2, i % 4 == 0, true, false);
        }
    }

    Canvas which_;
    float w_, h_, scale_;
    kit::Ui ui_;
    kit::FrameDamage fd_;
    SkRegion region_;
};

}  // namespace splitlab
