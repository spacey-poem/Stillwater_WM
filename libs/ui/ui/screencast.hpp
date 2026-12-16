// The screencast's overlay drawn by the plugin with Skia: the shell's
// RecordRegionOverlay.qml, in two phases.
//
//   select     everything outside the region dimmed; drag it, resize it from
//              any corner, a click outside centres it there; a toolbar under
//              it: Fit to app, Cancel, Audio, Record. Keys: Esc cancels,
//              Enter records, A toggles audio, the arrows move it (Shift: 10
//              px). It starts at the last size, centred on the focused window.
//   recording  only a red frame just outside the region and a pill (a dot,
//              the time, Stop) beside it; the pointer and the keyboard go
//              back to the apps (the pill alone takes clicks). Nothing of it
//              is inside the region (but for a whole-screen one, where the
//              pill has nowhere else to go).
//
// The recording itself is the glue's (ui/screencast_glue.cpp: the core's
// record_start with an ffmpeg command): the overlay asks (CastAction) and is
// told it started (recording()) or ended (ended()).
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <string>

namespace stillwater::ui {

class Gpu;

struct CastConfig {
    Theme theme;
    int32_t x = 0, y = 0, w = 0, h = 0;  // the output (logical px)
    double scale = 1.0;
    float z = 3.0f;
    float radius = 18.0f;
    bool operator==(const CastConfig &) const = default;
};

// record (the region, audio), stop, cancel (it closed without recording).
struct CastAction {
    std::string verb;
    ms_rect region{};
    bool audio = false;
};

class ScreencastOverlay {
public:
    ScreencastOverlay(const Host &host, Gpu &gpu);
    ~ScreencastOverlay();
    void setHandler(std::function<void(const CastAction &)> h) { handler_ = std::move(h); }
    void update(const CastConfig &cfg);

    // Placing a region: `size` the last one recorded, centred on `focus` (w 0: the screen's
    // centre), which Fit to app takes too.
    void begin(ms_rect focus, int32_t w, int32_t h, bool audio);
    void cancel();
    // The glue started it (startMs: when) or it ended (the encoder is gone).
    void recording(ms_rect region, uint64_t startMs);
    void ended();

    bool selecting() const { return phase_ == Phase::Select; }
    bool isRecording() const { return phase_ == Phase::Recording; }
    bool audio() const { return audio_; }
    ms_rect region() const { return {rx_, ry_, rw_, rh_}; }
    uint64_t startMs() const { return startMs_; }

    void pointer(double x, double y);
    bool button(uint32_t button, bool pressed);
    bool key(uint32_t sym, uint32_t mods);
    bool timer(ms_handle t);
    void paint(ms_handle node, const ms_canvas_target &t);
    bool owns(ms_handle node) const { return node && (node == select_ || node == frame_ || node == pill_); }
    // For tests (msg plugin cast ...).
    void setRegion(int32_t x, int32_t y, int32_t w, int32_t h);
    void record();
    std::string describe() const;

private:
    enum class Phase { Idle, Select, Recording };
    enum class Drag { None, Move, Resize };
    void clamp();
    kit::Box toolbarBox();
    kit::Box pillBox();
    void place();
    void destroyAll();
    void damage(ms_handle n) const {
        if (n) host_.canvasDamage(n);
    }
    void onEvent(const kit::Event &e);
    void drawSelect();
    void drawPill(float w, float h);

    const Host &host_;
    Gpu &gpu_;
    CastConfig cfg_;
    kit::Ui ui_, pillUi_;
    std::function<void(const CastAction &)> handler_;
    Phase phase_ = Phase::Idle;
    ms_handle select_ = 0, frame_ = 0, pill_ = 0, tick_ = 0;
    int32_t rx_ = 0, ry_ = 0, rw_ = 1280, rh_ = 720;
    ms_rect focus_{};
    bool audio_ = false;
    uint64_t startMs_ = 0;
    double px_ = -1e4, py_ = -1e4;
    // The press.
    Drag drag_ = Drag::None;
    bool atLeft_ = false, atTop_ = false;
    float grabX_ = 0, grabY_ = 0, fixedX_ = 0, fixedY_ = 0;
    uint64_t lastPress_ = 0;
    kit::Box pill_box_{};
};

}  // namespace stillwater::ui
