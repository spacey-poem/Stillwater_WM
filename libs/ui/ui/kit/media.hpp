// Content components: what a media or catalogue app (Watchlist, Music, a podcast or photo browser)
// shows besides the plain controls in controls.hpp. They are the MyShell repo's watchlist and music
// QML parts made generic: Art (a picture cut to its frame, a glyph until it arrives), a media tile
// (PosterTile, MediaTile), a shelf heading (PosterRow, Shelf), a hero banner (Home's featured card),
// a backdrop fading into the page, star ratings, a progress line, a media row (EpisodeRow,
// TrackRow), a disclosure header (SeasonSection), a page state (PageState: loading, empty, failed),
// a skeleton block and the window's card.
//
// Like controls.hpp they draw through a Ui frame and register where they take the pointer under
// `id`; a component with parts adds a suffix to it: a tile's menu button is id + "/menu", a row's
// trailing action id + "/" + its value, a shelf heading's buttons id + "/action", "/back", "/forward".
#pragma once

#include "ui/kit/controls.hpp"

#include <optional>
#include <string>
#include <vector>

namespace stillwater::ui::kit {

// ── Art ── (Music's Art.qml: a picture cut to its corners, cover-cropped to the box)
// Until there is an image, the box is a container colour with `placeholder` (a glyph) in it; an
// image that arrives fades in (when `fadeKey` is set: the key the fade is eased under).
struct ArtSpec {
    sk_sp<SkImage> image = nullptr;
    std::string placeholder = "image";
    float radius = radiusMd;
    bool round = false;               // a circle (a person, an artist)
    float opacity = 1;
    std::string fadeKey;
};
void art(Ui &ui, Box b, const ArtSpec &s);
// The part of an image of size (iw, ih) that covers a box of (bw, bh) when cropped about its centre
// (PreserveAspectCrop; `alignTop` keeps the top: a backdrop's faces).
SkRect coverSource(float iw, float ih, float bw, float bh, bool alignTop = false);

// ── MediaTile ── (a poster, cover or face over a title and a supporting line)
// The art is b.w wide and round(b.w * aspect) high; the title (2 lines) and subtitle (2 lines) go
// under it. A press shrinks the art a little; hovered, the tile's cell (8 px round it) lights and,
// with `menu`, a menu button shows at the art's top right (id + "/menu"; a right click asks too).
struct TileBadge {
    std::string icon;
    bool accent = true;               // primary; false: primaryContainer
};
struct MediaTileSpec {
    sk_sp<SkImage> image = nullptr;
    std::string title, subtitle;
    std::string placeholder = "image";
    float aspect = 1.5f;              // art height / width (1.5 posters, 1 covers, 0.5625 stills)
    bool round = false;
    std::vector<TileBadge> badges;    // stacked down the art's top left
    float progress = -1;              // 0..1: a line along the art's foot (< 0: none)
    bool menu = false;
    bool loading = false;             // a blank, breathing tile (the row is still loading)
    bool enabled = true;
    bool selected = false;
};
// The height a tile of this width takes with two lines of title and two of subtitle (the most).
float mediaTileHeight(Ui &ui, float width, float aspect);
void mediaTile(Ui &ui, const std::string &id, Box b, const MediaTileSpec &s);

// ── ShelfHeader ── (a heading over a horizontal row, with "See all" and arrows to page it)
struct ShelfHeaderSpec {
    std::string title;
    std::string action;               // a text button ("See all"; "" none): id + "/action"
    bool paging = false;              // show the arrows: id + "/back", id + "/forward"
    bool canBack = false, canForward = false;
    std::string subtitle;             // dimmer, after the title ("3 of 10 watched")
};
inline constexpr float kShelfHeaderH = 40;
void shelfHeader(Ui &ui, const std::string &id, Box b, const ShelfHeaderSpec &s);

// ── HeroBanner ── (a featured item: its picture under a scrim, the text and actions on it)
// Clicked as a whole (id); each action is a pill (id + "/" + its value, the first filled, the
// others tonal). The text column sits at the bottom left, up to 55 % of the width.
struct HeroAction {
    std::string value, label, icon;
};
struct HeroSpec {
    sk_sp<SkImage> image = nullptr;
    std::string eyebrow;              // a small capitalised line over the title ("TRENDING")
    std::string title, meta, body;
    std::vector<HeroAction> actions;
    float radius = -1;                // -1: the window radius
};
void heroBanner(Ui &ui, const std::string &id, Box b, const HeroSpec &s);

// ── Backdrop ── (a wide picture at the top of a page, fading into the window body below it)
void backdrop(Ui &ui, Box b, sk_sp<SkImage> image, float opacity = 0.55f, const std::string &fadeKey = {});

// ── Rating ── (five stars, half steps; `value` 0..10)
// Editable: the pointer previews the value under it and a click is the value there
// (ratingAt(); the owner may take a click on the value it has as "clear").
struct RatingSpec {
    float value = 0;
    bool editable = false;
    std::optional<Rgba> color;        // the lit stars (#F5C518)
    bool showValue = true;            // "4.5" after the stars
};
float ratingWidth(float starSize);
void rating(Ui &ui, const std::string &id, Box b, const RatingSpec &s);
// The value (1..10) a click at x across a rating of width w (its stars only) stands for.
int ratingAt(float x, float starsWidth);

// ── ProgressBar ── (a determinate line; eased to a new value when `key` is set)
struct ProgressSpec {
    float value = 0;                  // 0..1
    std::optional<Rgba> color;        // primary
    std::optional<Rgba> track;        // surfaceContainerHighest
    std::string key;
};
void progressBar(Ui &ui, Box b, const ProgressSpec &s);

// ── MediaRow ── (a still or cover, a title, a meta line, a line or two of text, trailing actions)
// Clicked as a whole (id; a right click is id + "/menu"); each action an icon button at the right
// (id + "/" + its value).
struct RowAction {
    std::string value, icon, tip;
    bool filled = false;              // a filled icon button (a done tick)
};
struct MediaRowSpec {
    sk_sp<SkImage> image = nullptr;
    std::string placeholder = "image";
    float artW = 128, artH = 72;      // 0 x 0: no art
    std::string title, meta, body;
    int bodyLines = 2;
    bool dimmed = false;              // not available yet: drawn faint, not clickable
    bool selected = false;
    std::vector<RowAction> actions;
};
// The height a row takes: the art's, or its text's when taller, and 10 px above and below.
float mediaRowHeight(Ui &ui, float width, const MediaRowSpec &s);
void mediaRow(Ui &ui, const std::string &id, Box b, const MediaRowSpec &s);

// ── Disclosure ── (a header that opens and closes what is under it: a chevron turns)
struct DisclosureSpec {
    std::string title, subtitle;
    bool expanded = false;
    float progress = -1;              // 0..1: a line under the subtitle (< 0: none)
    std::vector<RowAction> actions;
    float radius = -1;                // -1: the window radius less the inset
};
void disclosure(Ui &ui, const std::string &id, Box b, const DisclosureSpec &s);

// ── PageState ── (in place of a page's content: loading dots, or a glyph, a title, a message and
// an action: id + "/action"). Centred in the box, at most 420 px wide.
struct PageStateSpec {
    bool loading = false;
    std::string icon = "info", title, message, action;
};
float pageStateHeight(Ui &ui, float width, const PageStateSpec &s);
void pageState(Ui &ui, const std::string &id, Box b, const PageStateSpec &s);

// ── Skeleton ── (a block standing in for content still loading: a soft shimmer passes over it)
void skeleton(Ui &ui, Box b, float radius = radiusMd);

// ── Card ── (the window's card: Theme.windowCard, an outline in the light scheme)
void card(Ui &ui, Box b, float radius = -1);

}  // namespace stillwater::ui::kit
