// The plugin's Skia port of the SDK (MyShell.Ui, sdk/qml/MyShell/Ui in the
// MyShell repo): the frame context every component draws through.
//
// Immediate mode: a popout draws its whole content each frame by calling
// the components (controls.hpp) with its state; each component draws itself
// and registers where it takes the pointer (hit()). The pointer between
// frames is tested against the regions the last frame registered, so the
// layout is written once, in the drawing, never again in a separate hit
// table. What a click did comes back from the input calls as an Event with
// the region's id, for the popout to act on outside the paint.
//
// What QML keeps in Behaviors lives here too, keyed by a string: ease(key,
// target, curve) is a `Behavior on x { MotionAnimation {...} }` (the first
// call starts at the target, later ones animate to a new one from wherever
// the value is). A key not used for a frame is forgotten, as a delegate
// that went away.
//
// While anything eases (or a component asked with wake()), moving() is true
// after end(): the popout paints the next frame; at rest nothing is drawn.
#pragma once

#include "ui/bar_theme.hpp"
#include "ui/kit/access.hpp"
#include "ui/kit/palette.hpp"
#include "ui/motion.hpp"
#include "ui/style.hpp"

#include "include/core/SkMatrix.h"
#include "include/core/SkPoint.h"
#include "include/core/SkRect.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

class SkCanvas;

namespace stillwater::ui {
class Gpu;
}

namespace stillwater::ui::kit {

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float cx() const { return x + w / 2; }
    float cy() const { return y + h / 2; }
    Box inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
    Box inset(float dx, float dy) const { return {x + dx, y + dy, w - 2 * dx, h - 2 * dy}; }
    Box moved(float dx, float dy) const { return {x + dx, y + dy, w, h}; }
    // The box scaled about its centre.
    Box scaled(float k) const { return {x + w * (1 - k) / 2, y + h * (1 - k) / 2, w * k, h * k}; }
    SkRect sk() const { return SkRect::MakeXYWH(x, y, w, h); }
};

// How a region takes the pointer.
enum HitFlag : uint32_t {
    kClick = 1,      // left click (a press and a release over it)
    kRightClick = 2,      // the right button too (TapHandler acceptedButtons)
    kDrag = 4,       // a press holds the pointer until the release, wherever it goes (a slider)
    kHold = 8,       // a long press (the popout runs the timer: holdPending(), then hold())
    kWheel = 16,     // a scroll target (a list); never hovered, never pressed
    kNoHover = 32,   // takes presses but draws no hover (a list that follows its selection)
    kTrack = 64,     // every move over it repaints (what it draws follows the pointer: a chart's crosshair)
    kDrop = 128,     // takes a drag and drop (underEvent); alone, never hovered, never pressed
    // On a touchscreen a finger that moves scrolls; here it drags at once (a region that is kDrag alone does so anyway).
    kGrab = 256,
    kGrabX = 512,    // only if it moves to the side: a slider on a page that scrolls
};

struct Event {
    enum Kind { None, Press, Click, Hold, Drag, Release } kind = None;
    std::string id;
    uint32_t button = 0;     // BTN_LEFT 0x110, BTN_RIGHT 0x111
    float x = 0, y = 0;      // the pointer in the region's box (0,0 at its top-left)
    float w = 0, h = 0;      // the region's size
    float ratio() const { return w > 0 ? std::clamp(x / w, 0.f, 1.f) : 0.f; }
    bool is(const std::string &key) const { return id == key; }
    // id starts with `prefix`; the rest (a list index, ...) in `rest`.
    bool under(const std::string &prefix, std::string *rest = nullptr) const;
    explicit operator bool() const { return kind != None; }
};

// Between two frames of what moves for as long as it is seen (Ui::wakeIn): smooth enough for bars and breathing blocks.
constexpr uint64_t kSlowFrameMs = 40;

class Ui {
public:
    static constexpr uint32_t kLeftButton = 0x110, kRightButton = 0x111;
    Ui() = default;
    ~Ui() { if (pointed_ == this) pointed_ = nullptr; }

    // ── The frame (inside a paint) ──
    // `w`, `h`: the canvas in logical px (tooltips stay inside it).
    void begin(SkCanvas *canvas, Gpu &gpu, const Theme &theme, uint64_t now, float windowRadius, float w, float h);
    // Draws what floats over everything (a tooltip) and takes this frame's
    // regions for the input that comes before the next one.
    void end();

    SkCanvas *canvas() const { return canvas_; }
    // Draws into another canvas (an offscreen surface) until swapped back; returns the one it had.
    // Swap back with no Scope opened in between still open.
    SkCanvas *swapCanvas(SkCanvas *c) { SkCanvas *was = canvas_; canvas_ = c; return was; }
    // Text drawn while the canvas is being scaled (a grow/shrink): no hinting, no baseline snap,
    // so glyphs move on subpixel positions instead of stepping between pixel rows.
    void setSmoothText(bool on) { smoothText_ = on; }
    bool smoothText() const { return smoothText_; }
    // The scale the canvas is replayed at, when it records in logical units (FrameDamage's
    // picture: its matrix has no output scale). Snapping to device pixels multiplies it in.
    void setPixelScale(float s) { pixelScale_ = s > 0 ? s : 1.f; }
    float pixelScale() const { return pixelScale_; }
    Gpu &gpu() const { return *gpu_; }
    const Theme &theme() const { return *theme_; }
    const Palette &pal() const { return pal_; }
    const Style &style() const { return theme_->style ? *theme_->style : Style::builtin(); }
    // While it lives what is drawn has that theme's style and curves (a style being shown, not used). The rest is the frame's.
    class Styled {
    public:
        Styled(Ui &ui, const Theme &t) : ui_(ui), was_(ui.theme_) { ui.theme_ = &t; }
        ~Styled() { ui_.theme_ = was_; }
        Styled(const Styled &) = delete;
        Styled &operator=(const Styled &) = delete;

    private:
        Ui &ui_;
        const Theme *was_;
    };
    // What this frame drew goes with the pointer: a move repaints, though nothing else changed.
    void followPointer() { follows_ = true; }
    // Drawn without a style, whatever the theme has: a window that asks for a yes (Theme::plain()).
    bool plain = false;
    bool lifted = false;  // inside a kit::Lift (controls.hpp)
    uint64_t now() const { return now_; }
    float windowRadius() const { return windowRadius_; }
    float shapeRadius(float h) const { return kit::shapeRadius(windowRadius_, h); }

    // A clip (for the pointer, and for the drawing when `clipCanvas`) and an
    // offset for what is drawn inside it, until the scope ends: a scrolling
    // list is a Scope with the list's viewport and its scroll as dy.
    class Scope {
    public:
        Scope(Ui &ui, Box clip, float dx = 0, float dy = 0, bool clipCanvas = true);
        ~Scope();
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        Ui &ui_;
        bool canvas_;
    };

    // ── The pointer, as components see it ──
    // Registers where `id` takes the pointer, in the current scope's
    // coordinates. Later regions are over earlier ones. True while hovered.
    bool hit(const std::string &id, Box b, float radius = 0, uint32_t flags = kClick);
    // Like hit(), but Press and Release emit events targeting `targetId` with fixed local
    // coordinates (targetX, targetY) and targetId's size; Drag is suppressed. Not exported to
    // assistive tech (a pointer shortcut for an already-described control).
    bool hitAlias(const std::string &id, Box b, float radius, const std::string &targetId, float targetX, float targetY);
    bool hovered(const std::string &id) const { return !touchOnly_ && !hot_.empty() && hot_ == id; }
    // Pressed and not yet released (TapHandler.pressed: also while the
    // pointer has wandered off it).
    bool pressed(const std::string &id) const { return !active_.empty() && active_ == id; }
    // Pressed and moved past a few px (a drag, not a click).
    bool dragging(const std::string &id) const { return pressed(id) && dragMoved_; }
    // The pointer in the current scope's coordinates (it may be outside everything).
    SkPoint pointer() const { return {px_ - ox_, py_ - oy_}; }
    bool pointerIn() const { return pointerIn_; }
    // The region under the pointer ("" when none), a kNoHover one included.
    std::string over() const { return hot_.size() > 1 && hot_[0] == '#' ? hot_.substr(1) : hot_; }
    bool over(const std::string &id) const { return !id.empty() && (hot_ == id || (hot_.size() == id.size() + 1 && hot_[0] == '#' && hot_.compare(1, std::string::npos, id) == 0)); }

    // ── Touch (kit/touch_areas.hpp for our windows, the interface answers MS_ASK_TOUCH) ──
    // Where a finger drags at once, lowest first: a `No` covers what is under it. `titleH`: the top of the window moves it,
    // unless something lies there that `under` doesn't name.
    struct TouchArea {
        enum Kind : uint8_t { No, Any, Sideways } kind;
        int x, y, w, h;
        bool operator==(const TouchArea &) const = default;
    };
    std::vector<TouchArea> touchAreas(float titleH = 0, const std::function<bool(const std::string &)> &under = {}) const;
    TouchArea::Kind touchGrabAt(double x, double y, float titleH = 0) const;
    bool grabs() const;  // where the pointer is
    // Exclusive touch mode: hover visuals and tooltips stay off until a real mouse/trackpad moves.
    // Returns true if the mode changed.
    static bool setTouchOnly(bool on) {
        const bool changed = touchOnly_ != on;
        touchOnly_ = on;
        return changed;
    }
    static bool touchOnly() { return touchOnly_; }
    // The Ui the pointer is on, of all in this process.
    static const Ui *pointed() { return pointed_; }

    struct Hit {
        std::string id;
        Box box;            // canvas logical px
        Box clip;
        float radius = 0;
        uint32_t flags = 0;
        std::string alias;
        float aliasX = 0, aliasY = 0;
    };
    size_t hitCount() const { return building_.size(); }
    std::vector<Hit> takeHitsFrom(size_t mark);
    void replayHits(const std::vector<Hit> &hits, Box clip, float dx, float dy);

    // ── What QML's Behaviors keep ──
    // The value easing to `target` on a named curve (Theme.motion; "quick",
    // "fade", "standard", "emphasized", ...). The first call for a key
    // starts at the target. `durationScale` stretches the curve's duration for a move that
    // starts now (a ripple across a long row: the same speed, not the same time).
    float ease(const std::string &key, float target, const char *curve = "standard", bool firm = false,
               float durationScale = 1.f);
    // The system hero's glide: the window hero spring at the theme's "hero" rate.
    float easeHero(const std::string &key, float target);
    // NumberAnimation { duration: ms; easing.type: Easing.Linear }.
    float easeLinear(const std::string &key, float target, float ms);
    // Jumps a key to `v`, with no animation (Behavior disabled for a moment).
    void snap(const std::string &key, float v);
    // Scratch a component keeps between frames, alive while it is used.
    struct Memo {
        std::string s[2];
        float f[4] = {0, 0, 0, 0};
        int i[2] = {0, 0};
        uint64_t t = 0;
        bool init = false;
    };
    Memo &memo(const std::string &key);

    // Optional per-Ui origin memory for track sliders (seekBar, levelSlider; thinSlider opts out).
    // Disabled by default. Unlike memos_, entries survive end() across scrolling/page switches and
    // are cleared only on reset() or clearOrigins().
    struct Origin {
        float value = 0;
        bool set = false;
        bool locked = false;
    };
    void setSliderOrigins(bool on) { sliderOrigins_ = on; }
    bool sliderOrigins() const { return sliderOrigins_; }
    Origin *origin(const std::string &key);
    void clearOrigins() { origins_.clear(); }

    // Another frame, please (a caret, a spinner, a delay counting down).
    void wake() { wake_ = true; }
    // The same, not sooner than `ms` from now: for what goes on for as long as it is seen (the playing bars), or waits for a time
    // it knows. At a monitor's full rate a glyph like that has the whole window painted 60 to 165 times a second.
    void wakeIn(uint64_t ms) { wakeAt_ = wakeAt_ ? std::min(wakeAt_, now_ + ms) : now_ + ms; }
    // The same for something named as ease() keys are ("spin:status:wifi"): only its place is redrawn.
    void wakeFor(const std::string &key) { moving_ = true, movingKeys_.push_back(key); }
    // After end(): something is still on its way.
    bool moving() const { return moving_ || wake_ || wakeAt_; }
    // When to paint again, if moving(): 0 at the next frame, else then (now()'s clock). Who doesn't ask paints at the next frame.
    uint64_t movingAt() const { return moving_ || wake_ ? 0 : wakeAt_; }
    const std::vector<std::string> &movingKeys() const { return movingKeys_; }

    // Drawn at end(), over everything, with the canvas back at the frame's
    // origin: a pill that must not be clipped by a list. origin() maps the
    // current scope's coordinates there (add it to what the lambda draws).
    void later(std::function<void()> draw) { later_.push_back(std::move(draw)); }
    SkPoint origin() const { return {ox_, oy_}; }
    float width() const { return w_; }
    float height() const { return h_; }

    // A tooltip for `id` (ToolTip.text with ToolTip.delay 500): shown once the region has been
    // hovered that long, on `side` of it (the other side when there's no room). Each '\n' starts a
    // line: the first is the title, the rest are dimmer.
    enum class TipSide { Above, Below, Right, Left };
    void tip(const std::string &id, const std::string &text, TipSide side = TipSide::Above);

    // ── What assistive technology is told (kit/access.hpp) ──
    // On while someone reads the window, or the keyboard goes through its controls (setFocus): frames
    // note what they draw. Takes effect with the next one.
    enum AccessFor : uint32_t { kForReader = 1, kForKeyboard = 2 };
    void setAccess(bool on, AccessFor who = kForReader);
    // Ask before making an Access for describe(): off, nothing is to be made.
    bool access() const { return log_ && log_->quiet == 0; }
    bool accessOn() const { return log_ != nullptr; }
    // What the region `id` is. After its hit(), or without one (a disabled control). The last said counts.
    // `part`: it is drawn in another region that takes its press (a row's switch), and says it of that one.
    void describe(const std::string &id, Box b, Access a, bool part = false);
    // The nodes of the frame that end() finished.
    std::vector<AccessNode> accessNodes() const;
    // What is drawn while it lives belongs together: a sidebar, a dialog. `key` stays the same between frames.
    class Group {
    public:
        Group(Ui &ui, const char *key, Role role, const std::string &name = {});
        ~Group();
        Group(const Group &) = delete;
        Group &operator=(const Group &) = delete;

    private:
        Ui &ui_;
        int was_ = -1;
        bool on_ = false;
    };
    // Where a part of the window is (its side pane, its content), before anything is drawn in it: what lies there and is in no
    // group belongs to that one. For a window whose parts are drawn by somebody else, an app's (tools/app-host).
    void area(const char *key, const std::string &name, Box b);
    // What the control `id` is called, and what more there is to say, where nothing drawn says it.
    void call(const std::string &id, const std::string &name, const std::string &says = {});
    // What is drawn while it lives isn't told: a component that said it all in describe().
    class Quiet {
    public:
        explicit Quiet(Ui &ui) : log_(ui.log_.get()) { if (log_) ++log_->quiet; }
        ~Quiet() { if (log_) --log_->quiet; }
        Quiet(const Quiet &) = delete;
        Quiet &operator=(const Quiet &) = delete;

    private:
        AccessLog *log_;
    };
    // The next text drawn is a heading.
    void nextIsHeading() { if (log_) log_->heading = true; }
    // For paint.cpp: text drawn (in the current scope's coordinates, through the canvas's matrix), a
    // glyph by its name, and what an elided text was cut from.
    void noteText(const std::string &s, float x, float baseline, float w, float size);
    void noteGlyph(const std::string &name, float cx, float cy, float size);
    void noteCut(const std::string &shown, const std::string &from);

    // A press that comes from no pointer: puts the pointer on `id` (`along`: 0..1 between an
    // AccessRange's ends) so that press() and release() are about it, wherever it is: scrolled out of
    // view too. Its place in canvas px in `where`. False: the last frame had no such region.
    bool aim(const std::string &id, SkPoint *where, float along = -1.f, const AccessRange &r = {});
    // The pointer back where it was.
    void unaim();

    // ── The keyboard's place (kit/focus_map.hpp says where it goes; needs setAccess) ──
    // The control with this AccessNode key has the keyboard: end() draws the ring around it. "": none does.
    void setFocus(const std::string &key);
    // The app moves the keyboard through its controls: they are told as focusable.
    void setFocusable(bool on) { focusable_ = on; }
    // It has the ring now: what hovering shows (a tip, a cut label unfurled) shows for it too.
    bool ringed(const std::string &id) const { return !ringId_.empty() && ringId_ == id; }
    // After end(): the control wasn't in that frame.
    bool focusLost() const { return focusLost_; }

    // ── Input (between frames; canvas logical px) ──
    // The pointer moved. True: a repaint is due (the hover changed, a drag moved).
    bool pointerMove(double x, double y);
    void pointerLeave();
    // A button. A press over nothing returns None, and so does a release
    // that wasn't a click; a press on a kDrag region returns Press, its
    // moves Drag (from drag()), its release Release, wherever it lands.
    Event press(uint32_t button);
    Event release(uint32_t button);
    // While a kDrag region is held: the move as an Drag event (None otherwise).
    Event drag() const;
    // The press is on a kHold region: start a timer and call hold() when it fires.
    bool holdPending() const { return holdPending_; }
    // The long press: a Hold for the region still held (the release then isn't a click).
    Event hold();
    // The top region under the pointer that takes `flags` (a scroll: kWheel or kDrag).
    std::string under(uint32_t flags) const;
    // The same, with the pointer in that region's box (kind None, id "" when there is none).
    Event underEvent(uint32_t flags) const;
    // Forgets the press in progress: its release isn't a click (it became a drag and drop).
    void cancelPress();
    // The pointer (or the frame) gave cause to repaint since the last call.
    bool takeDirty() {
        const bool d = dirty_;
        dirty_ = false;
        return d;
    }
    // True if a click (or active press) occurred in `b` for this frame; writes scope-local coords to `out`.
    bool lastClickIn(Box b, SkPoint *out = nullptr) const;
    // Forgets the pointer, the press and every eased value (the popout closed).
    void reset();

private:
    struct Ease {
        Anim anim;
        uint64_t frame = 0;
    };
    struct MemoSlot {
        Memo memo;
        uint64_t frame = 0;
    };
    struct Tip {
        std::string id, text;
        Box box;
        TipSide side = TipSide::Above;
        uint64_t since = 0;
    };
    const Hit *find(const std::string &id) const;
    const Hit *topHit(float x, float y, uint32_t want) const;
    std::string topAt(float x, float y, uint32_t want) const;
    void rehover();
    Event eventFor(Event::Kind kind, const Hit &h, uint32_t button) const;
    void drawTip();
    void drawRing();

    SkCanvas *canvas_ = nullptr;
    bool smoothText_ = false;
    float pixelScale_ = 1.f;
    Gpu *gpu_ = nullptr;
    const Theme *theme_ = nullptr;
    Theme themeSeen_, plainTheme_;
    Palette pal_;
    bool palReady_ = false;
    uint64_t now_ = 0, frame_ = 0;
    float windowRadius_ = 12, w_ = 0, h_ = 0;

    // The scope stack.
    float ox_ = 0, oy_ = 0;
    Box clip_{-1e9f, -1e9f, 2e9f, 2e9f};
    std::vector<std::pair<SkPoint, Box>> scopes_;

    std::vector<Hit> building_, live_;
    static uint32_t grabOf(uint32_t flags);  // kGrab, kGrabX or 0
    static inline Ui *pointed_ = nullptr;
    static inline bool touchOnly_ = false;
    std::unordered_map<std::string, Ease> eases_;
    std::unordered_map<std::string, MemoSlot> memos_;
    std::unordered_map<std::string, Origin> origins_;
    bool sliderOrigins_ = false;
    std::string pendingAlias_;
    float pendingAliasX_ = 0, pendingAliasY_ = 0, pendingAliasW_ = 0, pendingAliasH_ = 0;

    float px_ = -1e9f, py_ = -1e9f;
    bool pointerIn_ = false;
    std::string hot_, active_;
    uint32_t activeButton_ = 0;
    float pressX_ = 0, pressY_ = 0;
    std::string lastClickId_;
    float lastClickX_ = 0, lastClickY_ = 0;
    uint64_t lastClickFrame_ = 0;
    bool dragMoved_ = false, holdPending_ = false, holdFired_ = false;
    uint64_t hotSince_ = 0;

    std::vector<Tip> tips_;
    std::vector<std::function<void()>> later_;
    std::vector<std::string> movingKeys_;
    bool moving_ = false, wake_ = false, dirty_ = false, follows_ = false;
    uint64_t wakeAt_ = 0;  // wakeIn()

    std::unique_ptr<AccessLog> log_;
    uint32_t accessWanted_ = 0;
    std::string focusKey_, ringId_;
    uint64_t ringSince_ = 0;
    bool focusable_ = false, focusLost_ = false;
    SkMatrix accessBase_;
    struct Aimed {
        bool on = false, in = false;
        float x = 0, y = 0;
    } aimed_;
};

// Converts a compositor / Wayland pointer axis event into logical scroll pixels.
// `source == 0` matches both MS_AXIS_WHEEL and WL_POINTER_AXIS_SOURCE_WHEEL;
// `v120` is in 1/120-notch units (already scaled by the compositor's scroll speed).
inline double scrollDelta(double dy, int32_t v120, uint32_t source) {
    return source == 0 && v120 != 0 ? double(v120) / 120.0 * 48.0 : dy;
}

}  // namespace stillwater::ui::kit
