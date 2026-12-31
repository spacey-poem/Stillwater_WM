// The SDK's controls (sdk/qml/MyShell/Ui in the MyShell repo) drawn with
// Skia, to the same measures, colours and motion: each function is the QML
// component of the same name, its properties a spec struct. They draw
// through a Ui frame (ui.hpp) and register where they take the pointer
// under `id`; what a click did comes back from Ui's input calls as an Event
// carrying that id (a component with parts adds a suffix: a search field's
// clear button is id + "/clear", a segment id + "/" + its value).
//
// Positions are the component's top-left in the frame's current scope; a
// component with an implicit size says so (pillWidth(), chipWidth(), ...)
// for the caller's layout.
//
// Also here, as the shell uses them beside the SDK's: ThinSlider (the
// shell's music/ThinSlider.qml, the media cards' seek line).
#pragma once

#include "ui/kit/paint.hpp"
#include "ui/kit/ui.hpp"

#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace stillwater::ui::kit {

// ── StateLayer ──
// The one way hover, press, focus and selection are drawn: a wash of the
// content colour over the box at the style's levels, fading on "quick";
// with zoomHover the hover comes and goes as the style says (Style::Hover).
// Built in: it ripples from the pointer until 100%, then leaves by expanding
// to 115% and fading off with a hole from the exit point ("standard", firm). Registers the box for the pointer (unless disabled).
struct Layer {
    bool zoomHover = true;
    bool selected = false;       // the keyboard/selection cursor in a list
    bool keyboardFocus = false;
    bool dragged = false;
    bool hoverVisible = true;    // false: a list whose highlight follows `selected` only
    bool enabled = true;
    uint32_t flags = kClick;
    float hover = -1, press = -1;  // how strong; -1: the style's
};
void stateLayer(Ui &ui, const std::string &id, Box b, float radius, Rgba color, const Layer &o = {});
void hoverRipple(Ui &ui, const std::string &id, Box b, float radius, Rgba color, bool on, float opacity = -1);
// The style's size for a control under the pointer or held, for as long as it lives: everything drawn meanwhile. What
// takes the pointer stays as it is.
class Lift {
public:
    Lift(Ui &ui, const std::string &id, Box b, bool enabled);
    ~Lift();
    Lift(const Lift &) = delete;
    Lift &operator=(const Lift &) = delete;

private:
    Ui &ui_;
    bool on_ = false, smooth_ = false;
};

// ── IconButton ──
enum class Variant { Standard, Filled, Tonal, Outlined };
struct IconButtonSpec {
    std::string icon;
    Variant variant = Variant::Standard;
    bool checkable = false, checked = false;
    float size = 40;
    float w = 0, h = 0;               // implicitWidth/Height when set apart from size (0: size)
    float iconSize = 0;               // 0: 24 at size 40 and up, else 56 % of it
    float radius = -1;                // -1: height / 2
    float rotation = 0;               // eased ("standard")
    float fill = 0;                   // the glyph's FILL axis
    std::optional<Rgba> iconColor;    // overrides the variant's
    bool zoomHover = true;
    bool swapIcon = false;            // a new icon shrinks the old away and grows in
    bool centerFill = false;          // a container that comes and goes grows from the centre
    bool enabled = true;
    uint32_t flags = kClick;
    std::string tip;
};
void iconButton(Ui &ui, const std::string &id, float x, float y, const IconButtonSpec &s);

// ── PillButton ──
enum class PillVariant { Filled, Tonal, Outlined, Text, Elevated };
struct PillSpec {
    std::string text, icon;
    PillVariant variant = PillVariant::Filled;
    bool destructive = false;
    bool compact = true;              // 32 px (the shell's popout density); false: 40
    bool centerFill = false;          // turning Filled grows the fill from the centre over Tonal
    bool zoomHover = true;
    bool enabled = true;
    float width = 0;                  // 0: implicit
    uint32_t flags = kClick;
};
float pillWidth(Ui &ui, const PillSpec &s);
inline float pillHeight(const PillSpec &s) { return s.compact ? 32.f : 40.f; }
// Returns its width.
float pillButton(Ui &ui, const std::string &id, float x, float y, const PillSpec &s);

// ── ToggleSwitch ── (48 x 28; a click asks: Event on `id`, the owner flips its state)
// `takesPointer` false: it is drawn inside a row that takes the click (a SwitchRow).
void toggleSwitch(Ui &ui, const std::string &id, float x, float y, bool checked, bool enabled = true, bool takesPointer = true);
inline constexpr float kSwitchW = 48, kSwitchH = 28;

// ── Chip ── (32 high; a filter chip when checkable)
struct ChipSpec {
    std::string text, icon;
    bool checkable = false, selected = false;
    bool zoomHover = true, enabled = true;
};
float chipWidth(Ui &ui, const ChipSpec &s);
float chip(Ui &ui, const std::string &id, float x, float y, const ChipSpec &s);

// ── PlayButton ── (a circle, a softer square while playing; an arc while loading)
struct PlaySpec {
    bool playing = false, loading = false, enabled = true;
    float size = 44;
};
void playButton(Ui &ui, const std::string &id, float x, float y, const PlaySpec &s);

// ── ThinSlider ── (the shell's: a 4 px line that thickens under the pointer)
// `b` is the slider's box (implicitHeight 16); it takes the pointer 4 px
// past it above and below. Press, Drag and Release events carry the ratio
// (Event::ratio()): moved() on Press and Drag, released() on Release.
struct ThinSliderSpec {
    float value = 0;                  // 0..1
    std::optional<Rgba> color;        // primary
    std::optional<Rgba> trackColor;   // colorOnSurface at 0.14
    float thickness = 4;
    std::string tipText;              // a pill over the pointer saying what it stands for
    bool enabled = true;
};
void thinSlider(Ui &ui, const std::string &id, Box b, const ThinSliderSpec &s);
// Where the pointer is along it (0..1), for a tip computed from it.
float thinSliderPointer(Ui &ui, const std::string &id, Box b);

// ── SeekBar and LevelSlider ── (QtQuick.Controls Slider: from, to, stepSize)
// A Press or Drag on `id` moves the value: sliderValue() turns the event
// into it, the owner sets it (moved()).
struct SliderRange {
    float from = 0, to = 1, step = 0;
    float value = 0;
};
float sliderValue(const Event &e, const SliderRange &r);
struct SeekBarSpec {
    SliderRange range;
    std::string scaleUnit;
    float scaleStep = 0;              // 0: a round step that fits
    bool scaleShown = true;
    bool scaleAlways = false;         // true: keep scale ticks visible below track
    std::function<std::string(float)> scaleText;  // custom tick label formatter
    // Explicit tick values (presets) in place of the computed even steps. With
    // scaleAlways each is a button (id + "/tick/" + "%g" of it) and the one at
    // the current value is drawn selected, so no separate preset row is needed.
    std::vector<float> scaleMarks;
    bool enabled = true;
};
// implicitHeight 28 (the scale overhangs below by a few px).
void seekBar(Ui &ui, const std::string &id, Box b, const SeekBarSpec &s);
struct LevelSliderSpec {
    SliderRange range{0, 100, 1, 0};
    float boostFrom = -1;             // -1: none (to)
    std::optional<Rgba> ringColor;    // surfaceContainerLow
    std::optional<Rgba> trackColor;   // surfaceContainerHighest
    std::vector<float> scaleMarks;    // clickable preset ticks below the track (id + "/tick/" + "%g")
    std::string scaleUnit;
    bool enabled = true;
    std::string name;                 // what it sets, where nothing beside it says so
    float keyStep = 0;                // an arrow key's (range.step)
};
// LevelSlider.qml's look with SeekBar's motion: the level eases to a new value and
// follows a drag at once; under the pointer the track thickens (6 to 8) and a faint fill
// previews where a click would set it; the colours fade (muted, past boostFrom).
void levelSlider(Ui &ui, const std::string &id, Box b, const LevelSliderSpec &s);

// ── SearchField ── and the line it edits
// The text, a caret and a selection, edited by keysyms (key()). The caret
// blinks from the last edit (the owner repaints on a 500 ms timer while focused).
struct LineEdit {
    std::string text;
    size_t cursor = 0;                // byte offset
    bool all = false;                 // everything selected
    uint64_t edited = 0;              // for the blink
    // True when the key was an edit or a move (printable keysyms, BackSpace,
    // Delete, Left/Right/Home/End, Ctrl+A, Ctrl+BackSpace).
    bool key(uint32_t sym, uint32_t mods, uint64_t now);
    void set(const std::string &t, uint64_t now);
    void clear(uint64_t now) { set({}, now); }
    void insert(const std::string &utf8, uint64_t now);
};
// What a field over `e` says of itself (Ui::describe). `dots`: a secret, told as dots only.
Access accessOf(const LineEdit &e, const std::string &name, bool focused, bool dots = false);
// The character the key being typed makes with the layout and modifiers applied
// (Host::keyChar: Shift+8 is '*'), set round the key's dispatch; 0: unknown. The
// keysym a key hook gets is the key without its modifiers, so text is made from
// this where it is known.
void setKeyChar(uint32_t codePoint);
uint32_t keyChar();
// A keysym's text ("" when it has none): the key's character when set.
std::string keysymText(uint32_t sym);
struct SearchSpec {
    std::string placeholder = "Search";
    std::string hint;                 // a shortcut hint while empty and unfocused
    bool focused = true;
    bool onGlass = false;             // a capsule of the bar's own wash, no outline until it has the keyboard
};
// implicit 300 x 38. The clear button is id + "/clear".
void searchField(Ui &ui, const std::string &id, Box b, const LineEdit &e, const SearchSpec &s);

// ── TextField ── (a one-line field: the polkit prompt's password, an overlay card's input)
struct TextFieldSpec {
    std::string placeholder;
    std::string icon;             // a glyph at the left ("" none)
    bool password = false;        // dots; with `revealable`, holding the eye shows the text
    bool revealable = false;
    bool reveal = false;          // the owner shows the text anyway (polkit's echo)
    bool focused = true;          // the caret blinks (from the last edit) and the outline is strong
    bool error = false;           // the outline in the error colour
};
// The reveal button is id + "/reveal" (held: shown). A click on the field is id.
void textField(Ui &ui, const std::string &id, Box b, const LineEdit &e, const TextFieldSpec &s);

// ── SegmentedButton ── (a pill track, one indicator sliding to the pick)
struct Segment {
    std::string value, label, icon, tip;
};
float segmentedWidth(Ui &ui, const std::vector<Segment> &opts, float padding = space4);
// Each segment is id + "/" + its value. Returns its width (36 high).
float segmented(Ui &ui, const std::string &id, float x, float y, const std::vector<Segment> &opts, const std::string &value,
                bool zoomHover = true, float padding = space4);

// ── SwapButton ── (a pill whose face slides over to the new icon and text)
struct SwapSpec {
    std::string text, icon;
    bool forward = true;              // the new face comes in from the right
    bool tonal = true, filled = false, outlined = false;
    std::vector<std::string> texts;   // every text it takes: one width for all
    bool zoomHover = true;
};
float swapWidth(Ui &ui, const SwapSpec &s);
float swapButton(Ui &ui, const std::string &id, float x, float y, const SwapSpec &s);

// ── ListRow ── (a row of a list or menu)
struct ListRowSpec {
    std::string icon;
    sk_sp<SkImage> image = nullptr;             // in the icon's place when there is one
    bool ownIcon = false;             // the icon's place is kept: the owner draws there
    std::string text, supportingText = {}, trailingText, trailingIcon;
    bool selected = false, checked = false, destructive = false;
    bool followsSelection = false;    // only `selected` highlights (the list moves it on hover)
    bool zoomHover = true, centerFill = false, enabled = true;
    float radius = radiusSm;
    float leftPadding = space3;
    float trailingWidth = 0;          // room kept at the right for the owner's controls
    uint32_t flags = kClick;
    std::string itemKey = {};
    bool quiet = false;               // checked is a neutral wash with the icon in the accent (a side pane on glass: window_chrome.hpp)
};
inline float listRowHeight(const ListRowSpec &s) { return s.supportingText.empty() ? 40.f : 56.f; }
// Returns the box of the trailing slot (for the owner's switch or buttons).
Box listRow(Ui &ui, const std::string &id, Box b, const ListRowSpec &s);

// ── CenterFill ── (circular fill from the clicked point or centre when on;
// expanding circular cutout from the pointer or centre when off)
struct CenterFillSpec {
    float minScale = 0;               // a zoom from this fraction instead of a fill
    bool fade = false;
    bool animated = true;
    std::string itemKey;              // what the cell shows: a new one takes its state at once
    float strokeWidth = 0;
    Rgba strokeColor = transparent();
};
float centerFill(Ui &ui, const std::string &id, Box b, bool on, Rgba color, float radius, const CenterFillSpec &s = {});

// ── TreeBranch ── (curved vertical trunk & child elbows, from settings sidebar)
struct TreeBranchSpec {
    float trunkX = 0;
    float trunkTop = 0;
    float endX = 0;
    float radius = 7.f;
    float strokeWidth = 1.5f;
    float opacity = 0.75f;
    std::optional<Rgba> color;        // defaults to mix(outlineVariant, colorOnSurfaceVariant, 0.25f)
};
struct TreeBranchChild {
    float cy = 0;
    float opacity = 1.f;
    std::optional<float> endX;
};
void treeBranch(Ui &ui, const TreeBranchSpec &s, const std::vector<TreeBranchChild> &children);

// ── ScrollBar ── (a thin pill thumb along `b`; Drag/Click/Press carries Event::ratio())
struct ScrollBarSpec {
    float offset = 0;
    float content = 0;
    float viewport = 0;
    bool horizontal = false;
    bool enabled = true;
};
void scrollBar(Ui &ui, const std::string &id, Box b, const ScrollBarSpec &s);

}  // namespace stillwater::ui::kit
