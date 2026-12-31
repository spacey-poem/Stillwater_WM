#pragma once
// The core drives the popouts' hero: a canvas is painted once at its final
// size and the compositor shows it through a box that springs (item_reveal
// on a canvas node), its shadow, glass and rim following the box and its
// outline's fillets joining it to the bar it hangs from. Nothing repaints
// while it flies.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "shell_ui/base/emerge.hpp"

namespace stillwater::ui::hero {

// A popout's hero, the way protocols/hero.cpp draws the Qt popouts': every
// hero is a box (item_reveal on the canvas) springing from the button's rect
// to the panel's, the content uncovered in place, the shadow, rim and fill
// following it. Under the compact bar it is a drop: no box over the button,
// the strip's edge sags under it and becomes the panel: the box grows down out
// of the edge (zero height there) and out to the panel's width, its top
// corners square, its bottom corners and the fillets joining it to the strip
// (the strip a cut join) growing to the panel's radius; closing draws it back
// into the edge. Opening from the strip while another drop there is closing
// takes that sheet over: it starts at its shape and the other is gone at once.
// The sidebar's bar a popout drops out of (Bar style): its inner edge, fused to the bar the way
// the top bar's drops are (square at the bar, the far corners and the fillets growing).
enum { kEdgeNone = 0, kEdgeRight = 1, kEdgeLeft = 2, kEdgeBottom = 3 };
struct BarEdge {
    int edge = kEdgeNone;  // the bar's edge of the screen (none: not a bar)
    float line = -1;       // its inner edge: x (right, left) or y (bottom), screen px
    float along = 0;       // where the sheet goes along it: its top (right, left), its centre x (bottom)
    float thickness = 0;   // the bar's: the join the fillets borrow
    bool operator==(const BarEdge &) const = default;
};

// The surface a sheet emerges from and fuses back into (emerge.hpp): the bar's node, where that
// node is on the screen, the body on the screen it is drawn as (the bar, or one island of the
// sidebar's) and that body's corner radius (0: a strip along the screen's edge; its outline reaches
// past the screen, so it has no edge there). Node 0: none (the sheet drops the older way, the core
// springing its box).
struct Attach {
    ms_handle node = 0;
    float nodeX = 0, nodeY = 0;
    float x = 0, y = 0, w = 0, h = 0;
    float radius = 0;
    bool operator==(const Attach &) const = default;
};

// A sheet `w` x `h` hanging from that edge (the right bar's: left of it, its right edge on the
// line), kept on the screen.
ms_rect barPlace(const BarEdge &b, float w, float h, int32_t screenW, int32_t screenH);

struct Spec {
    ms_rect panel{};         // the canvas on the screen: the box it ends as
    ms_rect origin{};        // the button it grows out of (screen px); w 0: none (a strip along the panel)
    float radius = 0;        // the panel's corner radius
    float originRadius = -1; // detached: the button's (< 0: the panel's own, kept through the morph)
    float strip = 34;        // drop: the bar's height (the canvas hangs from its lower edge)
    float boxH = 0;          // the box's height at rest; <= 0: the canvas's (a sheet that follows its content)
    bool detached = false;   // a card of its own beside the sidebar's islands: all four corners, no join
    int edge = kEdgeNone;    // a drop out of the sidebar's bar (BarEdge): from that side, `strip` thick
    Attach attach;           // what it emerges from (not detached), or breaks out of (detached, with an
                             // origin): driven here frame by frame
    bool island = false;     // out of an island (attach): detached again where it can't emerge (an older core)
    float fill[4] = {0, 0, 0, 0};  // the sheet's colour under the content (straight RGBA; the bar's, for a drop)
    // The canvas is a window's surface (its item: an app opened from a bar button), not a node:
    // only the break-out drives it (breaksOut()). The item rides in the drop (its rect moved with
    // the body's centre) and is back at `panel` once landed.
    bool item = false;
    // An item's content opacity at rest (its look's): its picture fades in from 0 up to this as the
    // drop grows into it, so the drop is the bar's colour and the icon while small. < 0: left alone.
    float contentOpacity = -1;
    // Breaking out: an ICON node (the owner's: made, given its icon and z, destroyed by it) the
    // drop carries, centred on it, `iconPx` big at most; it fades as the drop grows into the card
    // (and in as the card rounds back into a drop).
    ms_handle icon = 0;
    float iconPx = 0;
    // Breaking out: the screen (its px), which the body keeps within while it flies and grows (w 0:
    // anywhere).
    ms_rect screen{};
    // Breaking out: a window's picture (its item, or a snapshot node closing) stays where it is,
    // zoomed from kTileZoom about the button (`origin`) to 100 % as the drop grows into it and back
    // as it shrinks, uncovered by the drop (the tray's restore and minimize), not carried in it.
    bool inPlace = false;
    // Breaking out: how many times longer than its BreakParams each of its eases runs (a window's
    // drop takes its time; a popout card's is quick).
    float pace = 1;
    // Breaking back in (a window minimizing to its tile): the drop lines up with the button and
    // comes straight at the bar, slowing to it (emerge::BreakParams::straightIn), and the icon goes
    // on into the bar with it, to the button's own icon (`origin`'s centre, `iconPx`), and stays
    // there until the owner takes it away (the bar's own icon in its place by then).
    bool straightIn = false;
    // Breaking out: > 0, the z the canvas is at. Its shadow is cast from lower as it nears the bar
    // and from nothing while it is fused with it (the bar casts its own; the clipboard popout's
    // low bump casts none either), the canvas still drawn at this z (order).
    float shadowZ = 0.f;
    // Beside the islands: no fusing, no break-out; the card comes up in place as if out of water
    // (shell_ui/bar/water.hpp), drawn by the Water the interface layer set (setWater).
    struct WaterLook {
        bool on = false;
        float scale = 1.f;       // the output's
        float z = 2.f;           // the popout's height (the overlay goes just over it)
        float tint[3] = {0, 0, 0};  // the glass's tint: the water's colour
        bool glass = false;      // the card shows the blurred backdrop under it
        float from[2] = {-1, -1};   // no button: where it comes from (the island's centre; < 0 none)
        int clipSide = 0;        // the islands' side (1 right, 2 left): nothing drawn past clipX
        float clipX = 0;
        int material = -1;       // the overlay's glass (MS_MATERIAL_*); -1: the popouts' rule (glassOf)
        float picW = 0, picH = 0;  // the picture's own size (logical px, from the panel's top-left): a
                                   // window's buffer as the core draws it in its box; 0: the panel
        bool picFit = true;        // a tiled window's: no larger than the panel (the core squeezes a
                                   // window bigger than its tile into it); false: a floating one's own size
    } water;
};

// What draws the water reveal (shell_ui/bar/water.hpp's Stage; set by the interface layer). Lives on the
// plugin's thread; one run per canvas.
class Water {
public:
    virtual ~Water() = default;
    // Starts a run for `canvas` (its node at `spec.panel`, hidden while the run draws it), or turns
    // one round where it is. False where it can't (no GPU, no compose canvases).
    virtual bool run(ms_handle canvas, const Spec &spec, bool open) = 0;
    // The box changed (its height, the fill): the same run, the new card.
    virtual void update(ms_handle canvas, const Spec &spec) = 0;
    // -1 no run, 0 on its way, 1 at rest open (the node shown), 2 at rest shut (the node hidden).
    virtual int state(ms_handle canvas) const = 0;
    // The run let go (the node gone, or placed by its owner): shown again unless it was shutting.
    virtual void stop(ms_handle canvas) = 0;
    virtual void step(uint64_t nowUs) = 0;
};
void setWater(Water *w);
Water *water();

// Whether a sheet opened with `spec` breaks out of its bar (detached, a bar and a button, off the
// bar on one side, a core that can): what an owner asks before handing a window's item over.
bool breaksOut(const Host &host, const Spec &spec);

// Where another sheet got to when it was taken over (screen px; k: its corners' share, 0..1).
struct Taken {
    ms_rect box{};
    float k = 1.f;
};

// What opening one popout knows of how it was reached.
struct Launch {
    ms_rect origin{};
    bool hasOrigin = false;
    // The button's corner radius (detached: the card morphs from its shape); < 0: unknown, the
    // panel's own (the sidebar's islands share the theme's window radius with the popouts).
    float originRadius = -1;
    Taken taken{};
    bool hasTaken = false;
    // The button's key where it hangs from the bar's: it comes once the bar is all there (Gate). Empty: at once.
    std::string key;
};

// A bar that hides over a covering window comes out first, then the popout out of it: until `out(key)` a sheet opened
// with a key waits, nothing of it showing (its popout is open already: keys are its own). 1.2 s at most.
// A bar that slides by its own frames is not waited for (`slid`: how far off its place it is now): what comes out of it
// is that far off its own place too, so the two come in as one piece (Sheet::rides_).
struct Gate {
    std::function<bool(const std::string &key)> out;
    std::function<bool(float &dx, float &dy)> slid;
    std::function<void()> ready;  // before the ones that waited start: where the bar is now goes to their popouts (replace())
};
void setGate(Gate gate);
// Whether what opens from `key` is to wait, asked since `sinceMs`.
bool gated(const std::string &key, uint64_t sinceMs, uint64_t nowMs);
void gateReady();
// A sheet waits on that canvas: what the core says of its (empty) box coming to rest is no news of the popout.
bool parked(ms_handle canvas);

class Sheet {
public:
    explicit Sheet(const Host &host);
    ~Sheet();
    Sheet(const Sheet &) = delete;
    Sheet &operator=(const Sheet &) = delete;
    // Toward the panel: from the origin, or from another sheet's shape when one is
    // taken over; a run in flight (a reopen mid-close) turns round where it is.
    // False on a core without canvas reveals.
    bool open(ms_handle canvas, const Spec &spec, const Launch &launch);
    // Back into the origin.
    void close();
    // The box held at `progress` (0 shut, 1 open) by a gesture, no animation; let() runs it on from here.
    void scrub(float progress);
    void settleOpen();
    // The box's rest height changed (a tab with more content): it springs there.
    void setBoxHeight(float h);
    // The sheet's colour changed (the theme): the same run, the new fill.
    void setFill(const float fill[4]);
    // The same run again placed at once (the canvas was laid out anew).
    void replace(ms_handle canvas, const Spec &spec);
    // A sheet already open in the core (the plugin reloaded; the core kept its reveal): this one owns it now.
    void adopt(ms_handle canvas, const Spec &spec);
    // A card shut by its owner (which let the sheet go once it landed, or still has it): breaks it
    // back into the bar it came from (the button of its last open, unless `spec` has one). False
    // where it can't (no bar, an older core): the owner closes it its own way.
    bool breakClose(ms_handle canvas, const Spec &spec);
    // Where a closing run has got to, for the sheet opening next to take over (while
    // it is still within the window of the same click).
    bool shape(Taken &out) const;
    bool closing() const { return state_ == Closing; }
    bool live() const { return state_ != Idle; }
    // A break-out run that has told its end (landed open, or shut): settles the core reports
    // for the canvas before that are its own instant steps, not the end.
    bool breaking() const;
    // Breaking back in, the button it goes to moved (screen px): the drop and its icon aim there.
    void retarget(const ms_rect &origin);
    bool breakDone() const { return break_ && breakReported_; }
    // Closing by breaking back in, the drop has touched the bar (it drains in from here).
    bool breakJoined() const {
        using Ph = emerge::Breakout::Phase;
        return break_ && state_ == Closing && (brk_.phase() == Ph::Joining || brk_.phase() == Ph::Hidden);
    }
    // Its node is gone (or let go): nothing more of it, the bar it hung from its own shape again.
    void reset();
    float progress() const { return progress_; }
    bool isScrubbing() const { return scrubbing_; }

private:
    enum State { Idle, Opening, Closing } state_ = Idle;
    // Waiting for the bar (Gate): `launch_` is what open() was given; shut meanwhile, the next frame tells it.
    void park();
    void begin();
    uint64_t waiting_ = 0;  // since (ms), 0: not
    bool shutUnseen_ = false;
    Launch launch_{};
    // Opened out of a bar still on its way (Gate::slid): all of it that far off its place, until the bar is there.
    // What it declares in its canvas's px stays as it is: the bar's node is off by as much.
    bool canRide() const;
    emerge::V2 ride() const;
    bool rides_ = false;
    uint64_t rideTill_ = 0;
    emerge::V2 rode_{0.f, 0.f};  // as last placed
    void place(float progress, bool instant);
    // The node's rect at `progress`: 85% -> 100% about the point the sheet grows from (the bar's
    // edge under its button, a card's button), the box scaling with it (node_reveal_size).
    void zoom(float progress, bool instant);
    bool zooms_ = false;  // the core keeps the box in the texture's px (node_reveal_size)
    ms_rect fromBox() const;
    ms_rect toBox() const;
    ms_frect toBoxF() const;  // toBox() at the content's own height, fractions kept

    void fuseFoot(uint32_t side, float fillet);

    // Emerging (Spec::attach on a core with node_edge_outline): the shape is declared each frame
    // (emerge::Bubble), the box, the zoom and the outlines placed at once, frame by frame.
    friend std::vector<ms_handle> frameAll(uint64_t nowUs);
    friend bool parked(ms_handle);
    bool emerging() const;
    void emergeSetup();
    void emergeApply();
    void emergePark();
    void barClear();
    bool frame(uint64_t nowUs);  // true: it came to rest now (the core's settled() for it)
    // The water reveal (Spec::water, shell_ui/bar/water.hpp): run by water(), its rest told once per run.
    bool water_ = false;
    bool waterReported_ = false;
    bool waterStart(bool open);
    void waterRest();
    bool emerge_ = false;
    bool shadowOff_ = false;  // emerging: the canvas's shadow taken off while it is a low bump (emergeShadow)
    void emergeShadow(bool on);
    // Breaking out (a detached card with Spec::attach and a button, on a core with
    // node_edge_outline): it leaves the bar as a drop that pinches off and flies into the card
    // (emerge::Breakout), frame by frame; at rest it is a plain card again.
    bool breakSetup();
    void edgeOutline(const ms_outline_piece *pieces, uint32_t n, const ms_fshape *cut, const ms_frect &bound, float gap, uint32_t flags);
    void breakApply();
    void breakRest();
    void breakIcon(const emerge::Field *f, float nx, float ny);  // f nullptr: hidden
    bool breakFrame(uint64_t nowUs);
    bool break_ = false;
    bool breakRested_ = false;   // landed: the plain card, the outlines gone
    void breakShadowZ(float share);  // share of Spec::shadowZ its shadow is cast from (1: its own)
    float shadowShare_ = -1.f;
    bool breakReported_ = false; // this run's rest handed out (frameAll)
    emerge::Breakout brk_;
    emerge::Bubble bubble_;
    emerge::Edge edge_;
    emerge::Rect barModel_;
    emerge::Spring boxH_;  // the box's rest height, springing to a new one (setBoxHeight)
    uint64_t lastUs_ = 0;

    const Host &host_;
    ms_handle canvas_ = 0;
    Spec spec_{};
    ms_rect from_{};     // canvas-local, where this run started
    float fromRound_ = 0.f;
    float progress_ = 0.f;
    bool scrubbing_ = false;
    int64_t closeAt_ = 0;
    bool openLanded_ = false;
public:
    // The core's settled(): the open sheet is landed (it keeps its outline; nothing to do).
    void landed() { if (state_ == Opening) openLanded_ = true; }
};

// A detached card `w` x `h` beside that bar, `gap` off its inner edge, level with the button it
// opens from (`origin`, w 0: none: the middle of the edge).
ms_rect barCard(const BarEdge &b, float gap, const ms_rect &origin, float w, float h, int32_t screenW, int32_t screenH);

// The spec dropping out of that bar instead (nothing with no bar).
void fuse(Spec &s, const BarEdge &b);

// The canvas drawn whole again (no reveal).
void release(const Host &host, ms_handle canvas);

// Every emerging sheet one frame on (Plugin::onFrame): the canvases that came to rest now, to be
// handed to the popouts as the core's settled() would be.
std::vector<ms_handle> frameAll(uint64_t nowUs);
// STILLWATER_SHEET_SLOW=N: the sheets' own springs, and the bar's slide, N times slower (tests film them).
double slowdown();

// A sheet's card: its alpha (the theme's card opacity while the popouts are
// glass islands, else opaque), and what shows through it. Opaque cards need
// no material at all (nothing of it shows). Translucent: the cached blurred
// desktop (one picture for every sheet, no per-frame work) while no window is
// under the box; a window under it needs what is really there, blurred each
// frame (MS_MATERIAL_LIVE).
float cardAlpha(const Theme &theme);

inline bool translucentBar(const Theme &theme) {
    return theme.glassBar;
}

// The top bar is the horizontal dock: its tint over the glass is the dock's
// opacity (Settings > Appearance > Surface opacity > Dock), as the side dock's is.
inline float barOpacity(const Theme &theme) {
    return theme.dockOpacity;
}

// The bar's material, one for every bar style and everything that leaves the bar as part of it (its
// popouts, a widget's card, the scratchpad's or a window's drop): its tint, alpha included (the
// surface colour at the bar's opacity on a translucent bar, else the card colour)...
inline Rgba barFill(const Theme &theme) {
    if (translucentBar(theme)) {
        const Rgba c = theme.windowShelf();
        return alpha(c, c.a * barOpacity(theme));
    }
    const Rgba c = theme.windowCard();
    return alpha(c, c.a * cardAlpha(theme));
}
inline void barFill(const Theme &theme, float out[4]) {
    const Rgba c = barFill(theme);
    out[0] = c.r, out[1] = c.g, out[2] = c.b, out[3] = c.a;
}
// ...and its glass: live (what is really under it, blurred: a drop flies over windows) on a
// translucent bar, none on an opaque one.
inline uint32_t barGlass(const Theme &theme) {
    return translucentBar(theme) ? uint32_t(MS_MATERIAL_LIVE) : uint32_t(MS_MATERIAL_NONE);
}

// The glass rule every bar style and popout shares. `windows`: every drawn window's box on
// screen as the view will settle (BarModel::windows; the host's windowsOnScreen). Live where one
// of them is under `box` (screen px) or while a gesture moves things under it; else the cached
// desktop picture, which stays exact zoomed out too (the core reads it back through the camera
// and fades it at the picture's edge, over the overview's backdrop).
uint32_t backdropMaterial(const std::vector<ms_rect> &windows, const ms_rect &box, bool gestureActive = false);
// The same for a popout's cards: none while they are opaque.
uint32_t glassMaterial(const Theme &theme, const std::vector<ms_rect> &windows, const ms_rect &box, bool gestureActive = false);

// A shared element between two canvases: part of one (a bar button, drawn
// in the bar's canvas) flying to part of another (the popout's header), the
// two views crossfading while their rect springs on the core's hero curve.
// The plugin starts it and forgets it: the core animates, nothing repaints.
// Both canvases must have been painted with the element in place.
class Fly {
public:
    explicit Fly(const Host &host) : host_(host) {}
    ~Fly() { stop(); }
    Fly(const Fly &) = delete;
    Fly &operator=(const Fly &) = delete;

    struct End {
        ms_handle canvas = 0;
        ms_rect crop{};    // the element in that canvas's texture px
        ms_rect screen{};  // where it is on the screen, logical px
        float radius = 0;
    };

    // False on a core without VIEW nodes. A run in flight is replaced.
    bool start(const End &from, const End &to, float z);
    void stop();
    bool active() const { return to_ != 0; }
    // The core's settled(): true for our node, the run ending (the views gone).
    bool settled(ms_handle node);

private:
    const Host &host_;
    ms_handle from_ = 0, to_ = 0;
};

}  // namespace stillwater::ui::hero
