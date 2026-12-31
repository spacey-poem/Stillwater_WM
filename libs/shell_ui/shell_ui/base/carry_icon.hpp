// The carried window (roles/tile_drag.cpp), drawn whole by the plugin with Skia on one canvas
// node: picked up, the window's captured picture zooms down to 85 % while it un-reveals into the
// card, and the app's symbolic fades in on top of it; then the card (body + symbolic) is carried.
// Everything is inside the one texture, so the node's rect moving with the pointer moves all of it
// together. The icon is the theme's SVG (AppIcons, parsed by Skia's svg module).
#pragma once

#include "stillwater/plugin.hpp"
#include "shell_ui/base/app_icons.hpp"
#include "shell_ui/base/glass_still.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkPicture.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace stillwater::ui {

class Gpu;

class CarryIcon {
public:
    enum Mode { Pickup, Icon, Hero };

    CarryIcon(const Host &host, Gpu &gpu, AppIcons::IconPath iconPath);
    ~CarryIcon();  // destroys every node it still owns
    CarryIcon(const CarryIcon &) = delete;
    CarryIcon &operator=(const CarryIcon &) = delete;

    // A canvas node showing only `appId`'s icon in a texture of `texPx` device px square.
    ms_handle create(const std::string &appId, int texPx);
    // A canvas node for the whole pick-up: `w` x `h` logical px (the window's box on screen),
    // texture at `scale`. `picture` (may be null) is the window as it was; the card is `cardPx`
    // square, its icon `iconPx`, rounded `radius`, filled `fill` (RGBA, straight).
    // (gx, gy): where in the window it was picked up; the symbolic starts there and the window
    // zooms about it. The node's glass, shadow, rim and bloom follow the window's clip.
    // The card it closes onto is `cardW` x `cardH`, rounded `cardRadius` at the end (the window's
    // `radius` at the start).
    // `snap`: a SNAPSHOT node (never shown) holding the window's picture on the GPU, sampled
    // straight from the core's texture (node_texture; no copy); the class owns it from here. Else
    // `picture`, a picture read back into memory (a core without node_texture).
    ms_handle createPickup(const std::string &appId, ms_handle snap, sk_sp<SkImage> picture, int w, int h, double scale, float gx, float gy,
                           float cardW, float cardH, float cardRadius, float iconPx, float radius, const float fill[4], bool liveBlur = false,
                           float picOpacity = 1.f);
    // The tile drag's pick-up as the original's HeroBox runs it (TileDrag::createCard): the box
    // springs from the window (`w` x `h`) to the card (`cardW` x `cardH`, centred on (gx, gy) in
    // the window's px: the pointer), the window's picture staying where it is (zooming 1 -> 0.92
    // about its centre) and fading out over the last third, the icon growing with the box and
    // fading in over the last 30 %; the card's body comes over the picture as it goes (heroBody). The node is the union of the window and the card (the card
    // can stick out past the window's edge): heroOrigin() says where the card's centre is in it.
    ms_handle createHero(const std::string &appId, ms_handle snap, sk_sp<SkImage> picture, int w, int h, double scale, float gx, float gy,
                         float cardW, float cardH, float cardRadius, float iconPx, float radius, const float fill[4], float picOpacity = 1.f);
    // The titlebar the shell draws over that window (roles/decoration.cpp): `h` px at the top of the node's
    // window are it, the rest the picture. `bar`, asked once at the first paint, draws it `width` wide.
    void titlebar(ms_handle node, float h, float width, std::function<sk_sp<SkPicture>()> bar);
    // The node's rect is `k` times its own size (the caller's: a window carried small unfolds at the size it will
    // have): its glass, shadow and heroNow() go by it.
    void setZoom(ms_handle node, float k);
    // Where a Hero node's box and the window's picture (all of it, zoomed) are now, in node px.
    bool heroNow(ms_handle node, ms_frect &box, ms_frect &picture) const;
    // A Hero node's size (logical) and the card's centre in it.
    bool heroOrigin(ms_handle node, float &cx, float &cy, int &w, int &h) const;
    // A new card to close onto (a minimize whose tray tile the dock has just placed); repaints.
    void retarget(ms_handle node, float cardW, float cardH, float cardRadius, float iconPx);
    // At `hero` (1 the window, 0 the card): how much of the window's content shows, and of the card's
    // body over it. The landing (tile_drag.cpp) has the same, the other way.
    static float heroContent(float hero);
    static float heroBody(float hero);
    // How far the pick-up is (0 the window, 1 the card; a Hero node: the spring's position); repaints.
    void setProgress(ms_handle node, float t);
    // The node shows just the icon from now on, in a `texPx` square texture (the drop).
    void toIcon(ms_handle node, int texPx);

    void destroy(ms_handle node);
    bool owns(ms_handle node) const { return nodes_.count(node) != 0 || still(node); }
    void paint(ms_handle node, const ms_canvas_target &t);

private:
    struct State {
        std::string app;
        Mode mode = Icon;
        sk_sp<SkImage> picture;
        ms_handle snap = 0;  // the picture's SNAPSHOT node (its GL texture borrowed each paint)
        float w = 0, h = 0;  // logical size of the node
        float gx = 0, gy = 0;  // the anchor: the symbolic's centre, in node px
        float cardW = 0, cardH = 0, cardRadius = 0, iconPx = 0, radius = 0;
        float fill[4] = {0, 0, 0, 0};
        float t = 0;
        float zoom = 1;  // the node's rect over (nw, nh)
        float ox = 0, oy = 0;  // Hero: the window's top-left in the node
        float nw = 0, nh = 0;  // Hero: the node's size
        bool liveBlur = false; // Pickup: keep live blur behind the minimizing window
        float picOpacity = 1.f;
        bool painted = false;  // its outline goes with each paint from then on
        float barH = 0, barW = 0;  // its titlebar: px of the window's top, and the width it is drawn for
        std::function<sk_sp<SkPicture>()> bar;
        sk_sp<SkPicture> barPicture;
        std::unique_ptr<GlassStill> still;  // it in the bars' glass, while it is carried past them
    };
    const State *still(ms_handle node) const;  // whose stand-in that node is
    void outline(ms_handle node, const State &s);  // the glass, shadow and rim round it as it is now
    void paintStill(const State &s, const ms_canvas_target &t);
    // The window whole over `at`: its picture (at `opacity`), its titlebar over that.
    static void drawWindow(SkCanvas *cv, const State &s, const sk_sp<SkImage> &picture, const SkRect &at, float alpha, float opacity);
    void paintHero(SkCanvas *cv, const State &s, const sk_sp<SkImage> &picture, const ms_canvas_target &t);
    void paintPickup(SkCanvas *cv, const State &s, const sk_sp<SkImage> &picture, const ms_canvas_target &t);
    sk_sp<SkImage> snapImage(SkCanvas *cv, ms_handle snap) const;
    void dropSnap(State &s);

    const Host &host_;
    Gpu &gpu_;
    AppIcons icons_;
    std::map<ms_handle, State> nodes_;
};

}  // namespace stillwater::ui
