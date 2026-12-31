#pragma once

#include <cstdint>
#include <vector>

namespace stillwater::ui::kit {

// Converts raw wl_touch finger events into high-level gestures (tap, double-tap
// snapping, long-press right-click or drag, immediate drag on grab regions,
// scroll with axis lock and momentum glide, two-finger tap/scroll/pinch) for
// kit windows that bind wl_touch directly and therefore receive no synthetic
// wl_pointer events from the compositor.
class TouchHand {
public:
    enum class Grab : uint8_t { No, Any, Sideways, TitleBar };

    struct Action {
        enum Kind : uint8_t {
            Tap,         // left press + release at (x, y)
            RightClick,  // right press + release at (x, y)
            DragStart,   // press at (fromX, fromY), then move to (x, y) (or xdg_toplevel_move if titleBar)
            DragMove,    // move drag to (x, y)
            DragEnd,     // release drag at (x, y)
            Scroll,      // axis scroll at (x, y) in Wayland pointer-axis sign (content follows finger)
            ScrollStop,  // finger-scroll ended at (x, y)
            PinchBegin,  // two-finger pinch started at (x, y)
            PinchUpdate, // two-finger pinch update (dx, dy, scale)
            PinchEnd,    // two-finger pinch ended
        } kind = Tap;
        double x = 0, y = 0;
        double fromX = 0, fromY = 0;
        double dx = 0, dy = 0;
        double scale = 1.0;
        uint32_t serial = 0;
        bool titleBar = false;
        bool cancelled = false;
    };

    using Out = std::vector<Action>;

    Out down(int32_t id, double x, double y, uint64_t nowMs, uint32_t serial, Grab grab);
    Out motion(int32_t id, double x, double y, uint64_t nowMs);
    Out up(int32_t id, uint64_t nowMs);
    Out cancel();
    Out tick(uint64_t nowMs);

    // Next monotonic timestamp (ms) when tick() should run, or 0 if idle.
    uint64_t nextMs() const;
    // True while fingers are down or a fling glide is active.
    bool active() const { return !fingers_.empty() || gliding_; }
    bool gliding() const { return gliding_; }
    void stopGlide(Out &out);

private:
    struct Finger {
        int32_t id = 0;
        double x = 0, y = 0;
    };
    enum class Mode : uint8_t { Rest, Ignore, Wait, Scroll, Drag, Two, Scroll2, Pinch };

    static double dist(double ax, double ay, double bx, double by);
    int find(int32_t id) const;
    void mid(double &mx, double &my) const;
    double apart() const;
    void pushTrail(uint64_t nowMs, double x, double y);
    void speed(uint64_t nowMs, double &vx, double &vy) const;
    Out leaveWait(uint64_t nowMs);

    std::vector<Finger> fingers_;
    std::vector<std::tuple<uint64_t, double, double>> trail_;
    Mode mode_ = Mode::Rest;
    uint64_t firstMs_ = 0;
    uint64_t downMs_ = 0;
    double fromX_ = 0, fromY_ = 0;
    double downX_ = 0, downY_ = 0;
    double twoApart_ = 1.0, twoMidX_ = 0, twoMidY_ = 0;
    double pinchApart_ = 1.0;
    double scrollAtX_ = 0, scrollAtY_ = 0;
    uint32_t downSerial_ = 0;
    Grab grab_ = Grab::No;
    uint8_t along_ = 0;  // 0 free, 1 vertical only, 2 horizontal only
    bool held_ = false;
    bool hasLastTap_ = false;
    uint64_t lastTapMs_ = 0;
    double lastTapX_ = 0, lastTapY_ = 0;

    // Momentum fling state.
    bool gliding_ = false;
    double glideVx_ = 0, glideVy_ = 0;
    uint64_t glideLastMs_ = 0;
};

}  // namespace stillwater::ui::kit
