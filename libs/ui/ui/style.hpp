// The style: how the kit's controls look and move, as data (docs/styles.md). What hover, press and selection do, the
// curves, the corners, each button's colours: a JSON file, checked word by word, never code, a path or a picture. The
// built-in one is Style's defaults (data/styles/stillwater.json says them all). A style never changes a size, a place, a
// text or what takes the pointer. The lock, the login screen and the cards that ask for a password or a yes have none
// (Theme::plain()).
//
// The shipped ones are in $PREFIX/share/stillwater/styles, a person's own in ~/.local/share/stillwater/styles, a package's
// (id "ext-<package>_<its id>") is copied to ~/.local/state/stillwater/package-styles as the person says yes to it; which one
// is in force is TelemetryService.conf's [Style] name=<the file's name without .json>.
#pragma once

#include "ui/kit/palette.hpp"
#include "util/window_buttons.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::ui {

struct Style {
    // A colour: a role of the theme, a fixed one, or none; one for light and one for dark.
    struct One {
        Rgba kit::Palette::*role = nullptr;
        Rgba fixed{0, 0, 0, 0};
        float alpha = 1;
        bool operator==(const One &) const = default;
    };
    struct Colour {
        One by[2];  // [1] dark
        Colour() = default;
        Colour(Rgba kit::Palette::*r) { by[0].role = by[1].role = r; }
        // `destructive`: primary's colours become error's.
        Rgba of(const kit::Palette &p, bool destructive = false) const;
        bool none() const { return !by[0].role && by[0].fixed.a <= 0 && !by[1].role && by[1].fixed.a <= 0; }
        bool operator==(const Colour &) const = default;
    };
    // One control in one state.
    struct Look {
        Colour ground, ink, line;
        float width = 1;             // the line's, px
        Colour glyph, wash;          // none: the ink
        Colour edge;                 // the light its edge catches, most at the top; none: no such edge
        float hover = -1, press = -1;  // the wash's strength here; -1: `states`
        bool own = false;            // not the built-in one: its ink is checked against its ground
        bool operator==(const Look &) const = default;
    };
    struct Colours { Rgba ground, ink, line, glyph, wash, edge; };
    // As drawn; an own look's ink that couldn't be read on its ground is replaced.
    static Colours colours(const Look &l, const kit::Palette &p, bool destructive = false);

    struct States {
        float hover = 0.08f, focus = 0.10f, press = 0.10f, drag = 0.16f, selected = 0.12f;
        bool operator==(const States &) const = default;
    } states;

    struct Hover {
        enum Effect : uint8_t { Ripple, Fade, Grow, None } effect = Ripple;
        enum From : uint8_t { Pointer, Centre } from = Pointer;
        enum Leave : uint8_t { Hole, Out, Back } leave = Hole;
        bool follow = true;     // the ripple's middle goes with the pointer until it has filled the control
        float soft = 0;         // its edge: 0 sharp .. 1
        float over = 1.15f;     // how far past the corners it goes as it leaves
        float spot = 0;         // px: a light of this radius under the pointer in place of the filling; 0: none
        float base = 0;         // with a spot: how much of the wash is all over
        float line = 0;         // the control's outline lit, 0..1
        float scale = 1;        // the control's size under the pointer
        std::string curve = "standard", leaveCurve = "standard";
        float time = 1, leaveTime = 1;  // times the curve's
        bool operator==(const Hover &) const = default;
    } hover;

    struct Press {
        float scale = 1;
        std::string curve = "quick";
        float time = 1;
        bool operator==(const Press &) const = default;
    } press;

    // What is chosen in a list or grid, and a button turned on.
    struct Select {
        enum Effect : uint8_t { Ripple, Fade, None } effect = Ripple;
        Hover::From from = Hover::Pointer;  // where it was clicked
        std::string curve = "standard";
        float time = 1;
        bool operator==(const Select &) const = default;
    } select;

    struct Corner {
        enum Kind : uint8_t { Full, Shape, Px } kind = Full;  // half the height, the windows' own, or `px`
        float px = 0;
        float of(float windowRadius, float h) const;
        bool operator==(const Corner &) const = default;
    };
    struct Corners {
        Corner button, iconButton, chip{Corner::Px, 8}, segmented, tools;
        bool operator==(const Corners &) const = default;
    } corners;

    // The buttons. `other`: a filled or tonal icon button turned off, a standard or outlined one turned on.
    enum { Standard, Filled, Tonal, Outlined };          // icon[], as kit::Variant
    enum { PillFilled, PillTonal, PillOutlined, PillText, PillElevated };  // pill[], as kit::PillVariant
    Look icon[4], iconOther[4], pill[5];
    Look chip, chipOn;
    Look switchOff, switchOn;                            // ink: the handle
    float switchHandle = 14;                             // px across, turned off (20 turned on)
    Look row;                                            // a list's chosen row: ground, ink and edge
    Look segments, segment;                              // the row (its ink: what isn't chosen), the chosen one

    // Glass, as the core makes it for one surface (plugin.h ms_glass_look), and how much of the ground lies over it.
    struct Glass {
        float band = 14, bend = 10, curve = 2.2f;  // the lens at its edge
        float split = 0, light = 1, blur = 1, brightness = 1, saturation = 1;
        float tint = 0.6f;
        Glass towards(const Glass &o, float t) const;  // on the way to `o`
        bool operator==(const Glass &) const = default;
    };
    // What a right click opens: the desktop's menu, the launcher's, Files' (kit/menu_motion.hpp).
    struct Menu {
        enum Effect : uint8_t { Reveal, Pop } effect = Reveal;
        float scale = 0.85f;                          // its content's size as it starts
        float corner = -1;                            // px; -1: each menu's own
        std::string open = "hero", close = "hero";    // curves; "hero": the spring windows open on
        float openTime = 1, closeTime = 1;            // times a curve's
        // Real glass, where the shell draws the menu (an app's is part of its window); none: a plain ground.
        std::optional<Glass> glass, from;             // at rest; as it starts (none: the same)
        std::string setting;                          // a package's: glass only while this setting of it is on
        bool operator==(const Menu &) const = default;
    } menu;

    // The windows' own buttons (kit/window_chrome.hpp), drawn alike by the apps and the shell. None of its own: the built-in ones.
    struct WindowButtons {
        float size = 28, pitch = 36;  // px across, and from one's middle to the next one's; the bar's whole height is pressed
        bool marksOnHover = false;    // their marks only while the pointer is at any of them
        bool drawnMarks = false;      // small strokes and arrows in place of the icons
        std::optional<Look> look[3];  // as winbuttons::Button
        std::optional<Look> away;     // all of them, in a window without the focus and the pointer
        bool operator==(const WindowButtons &) const = default;
    } buttons;
    // The bar over a window; what it doesn't say is the theme's.
    struct TitleBar {
        std::optional<Colour> ground, away, line;  // away: without the focus
        bool operator==(const TitleBar &) const = default;
    } titleBar;
    // The bar's ground, opaque. One the theme's text couldn't be read on is the theme's own.
    Rgba barGround(const kit::Palette &p, bool focused) const;

    std::map<std::string, Motion> motion;  // curves in place of the theme's, and the style's own names
    // Where it wants the windows' buttons: written into the person's own setting as it is chosen, theirs put back after it
    // (style::choose). Nothing that draws looks here.
    std::optional<winbuttons::Layout> windowButtons;
    std::string name, description;

    Style();
    bool operator==(const Style &) const = default;
    static const Style &builtin();
};

namespace style {
constexpr size_t kMost = 64 * 1024;  // a file's bytes
constexpr const char *kBuiltin = "stillwater";

// A file's text as a style; null and `why` if it isn't one.
std::shared_ptr<const Style> parse(std::string_view text, std::string *why = nullptr);

struct Found {
    std::string id, name, description, path;
    bool own = false;  // the person's, not shipped
    bool packaged = false;  // a package's, as copied
    std::string why;   // it can't be used: what is wrong with it
    std::shared_ptr<const Style> style;  // (null then)
};
// All there are, the shipped ones first; one of a person's own by a shipped one's name isn't there.
std::vector<Found> all();
std::string pathOf(const std::string &id);  // "" if there is no such one
// The one of that id, read again when its file changed; null: the built-in one (also when it can't be used: said on stderr).
std::shared_ptr<const Style> load(const std::string &id);
// The file load() was last asked for, to watch ("": the built-in one), and its stamp (0).
std::string file();
int64_t stamp();

// The id of a package's style, and whether an id is one's.
std::string packageId(const std::string &package, const std::string &local);
bool isPackageId(const std::string &id);
std::string packageFile(const std::string &id);  // where its copy is, there or not
// That one from now on, for everything that follows the settings file ("" or kBuiltin: the built-in one). A style that says where
// the windows' buttons go puts them there, and the next one puts them back unless the person has moved them since. False: not
// written. (style_choice.cpp: in the kit, not in sw_theme.)
bool choose(const std::string &id);
}  // namespace style

}  // namespace stillwater::ui
