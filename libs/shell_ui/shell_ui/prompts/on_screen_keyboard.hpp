// The keyboard on the screen (its keys: osk_keys.hpp), drawn by the shell: asked for in the shortcuts.
//
//   docked    along the screen's short edge, in room of its own (ms_host.screen_inset; bars, tiles
//             and full screen go by what is left). An upright screen: the bottom, or the top (`top`). A wide one: the right side, or the left
//             (`left`), turned, its bottom row along the edge: for a screen held on its side.
//   floating  a small one at the height of picture-in-picture, moved by its top and resized by that one's right end.
//
// Emoji mode (osk_emoji.hpp):
//   Mode::Emoji      opened from the keyboard's Emoji key (keeps docked/floating as-is, Back button returns to keys).
//   Mode::EmojiOnly  opened via Super+. when no OSK was on screen (always floating, no inset, Close button closes it).
//
// Fingers come one by one (ms_host.node_fingers), so two thumbs can type; a mouse or a pen is one more finger. It takes no
// focus: what it types goes where a real keyboard's would, the shell's own fields and password cards too. What is pressed
// isn't in captures, and in a password field no key looks pressed either (Mood::quiet): what is filmed over a shoulder, or by a
// program that shouldn't be able to, tells nothing.
//
// With the screen reader on (Mood::speaks) a finger only looks for a key: what it is on is said, and typed once it lifts.
#pragma once

#include "stillwater/plugin.hpp"
#include "shell_ui/prompts/osk_emoji.hpp"
#include "shell_ui/prompts/osk_keys.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace stillwater::ui {

class Gpu;

struct OskConfig {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;  // the whole monitor, whatever the keyboard takes of it
    double scale = 1.0;
    float z = 0;       // docked
    float floatZ = 0;  // floating (over a card that asks something: over that)
    float radius = 12;  // the windows' own
    bool floating = false, left = false, top = false;
    bool operator==(const OskConfig &) const = default;
};

class OnScreenKeyboard {
public:
    enum class Mode { Keys, Emoji, EmojiOnly };
    struct Mood {
        bool quiet = false;   // no key looks pressed or pointed at
        bool hidden = false;  // what character a key types isn't said
        bool speaks = false;
        bool operator==(const Mood &) const = default;
    };
    struct Hooks {
        std::function<void(uint32_t code, bool down)> key;
        std::function<bool(const std::string &)> text;  // UTF-8 emoji; true if inserted directly, false if copied to clipboard
        std::function<void()> hide;
        std::function<void(const ms_rect &)> placed;  // the floating one was moved or resized, by hand
        std::function<void(const std::string &)> say;
    };
    enum class Edge { Bottom, Top, Right, Left };

    OnScreenKeyboard(const Host &host, Gpu &gpu, Hooks hooks);
    ~OnScreenKeyboard();
    OnScreenKeyboard(const OnScreenKeyboard &) = delete;
    OnScreenKeyboard &operator=(const OnScreenKeyboard &) = delete;

    void update(const OskConfig &cfg);
    void faces(std::string_view text);
    void setMood(const Mood &m);
    // Where the floating one was left; {}: its own idea.
    void setPlace(const ms_rect &r) { place_ = r; }
    // `slide`: from the edge; not after a reload, where it was there already.
    void open(bool slide = true);
    // Open directly in emoji mode (`standalone`: no OSK was open -> floating, Close button, no way back to keys).
    void openEmoji(bool standalone, bool slide = true);
    void exitEmoji();
    Mode mode() const { return mode_; }
    bool emojiMode() const { return open_ && mode_ != Mode::Keys; }
    void close();
    bool isOpen() const { return open_; }
    std::pair<int, int> corner() const;  // where what it leaves of the monitor begins

    // A finger, an ms_finger_phase; x, y in the px of what is left of the screen.
    void finger(uint32_t id, uint32_t phase, double x, double y);
    // True while it is held down here: it is nobody else's.
    bool pointer(double x, double y);
    // True: it was on the keyboard.
    bool button(double x, double y, uint32_t button, bool pressed);
    // Mouse wheel over the emoji grid. True: consumed.
    bool scroll(double x, double y, double dy);
    // Physical key while emoji mode is open (search, arrows, Enter, Esc). True: consumed.
    bool key(uint32_t sym, uint32_t mods);

    bool timer(ms_handle t);
    bool owns(ms_handle node) const { return node && node == node_; }
    void paint(const ms_canvas_target &t);
    std::string describe() const;

private:
    bool floats() const { return cfg_.floating || mode_ == Mode::EmojiOnly; }
    Edge edge() const;
    bool turned() const;
    int32_t depth() const;     // docked: how far it reaches in
    ms_rect box() const;       // in the px of what is left of the screen
    kit::Box keysBox() const;  // in the keyboard's own px, upright
    float across() const;      // its width and height, upright
    float down() const;
    kit::Box keyBox(size_t i) const;
    void upright(double x, double y, float &u, float &v) const;
    ms_rect floatBox() const;
    void take() const;         // the room it has, or none
    void place(bool shown, bool animate);
    void act(const std::vector<osk::Out> &out);
    void look(uint32_t id, uint32_t phase, double x, double y);  // a finger, with the reader on
    int keyAt(double x, double y, bool nearest) const;
    void say(int key) const;
    void resize();
    void destroy();

    // Emoji panel helpers (upright coordinates).
    struct EmojiLayout {
        kit::Box back, search, clearBtn, backspace, copied;
        kit::Box tabs;
        kit::Box grid;
        int cols = 8;
        float cellW = 40, cellH = 40;
    };
    EmojiLayout emojiLayout() const;
    void emojiRebuild();
    float emojiMaxScroll(const EmojiLayout &l) const;
    void emojiClampScroll(const EmojiLayout &l);
    void emojiEnsureVisible(const EmojiLayout &l, int sel);
    int emojiCellAt(const EmojiLayout &l, float u, float v) const;
    int emojiTabAt(const EmojiLayout &l, float u, float v) const;
    void emojiPick(size_t filteredIdx);
    void emojiTapBackspace();
    void emojiFinger(uint32_t id, uint32_t phase, double x, double y, float u, float v);
    void emojiPaint(const kit::Palette &P, float W, float H);

    const Host &host_;
    Gpu &gpu_;
    Hooks hooks_;
    OskConfig cfg_;
    osk::Keys keys_;
    Mood mood_;
    Mode mode_ = Mode::Keys;
    std::map<uint32_t, int> looking_;  // finger: the key it is on, -1: off them
    ms_handle node_ = 0, gone_ = 0, copiedTimer_ = 0;
    bool open_ = false;
    ms_rect place_{}, emojiPlace_{};
    int32_t texW_ = 0, texH_ = 0;
    kit::Ui ui_;
    // Moved or resized: by which finger, from where, and the box it had.
    enum class Hand { None, Move, Resize } hand_ = Hand::None;
    uint32_t handId_ = 0;
    double handX_ = 0, handY_ = 0;
    ms_rect handBox_{};
    int hover_ = -1;
    bool mouse_ = false;

    // Emoji view state.
    osk::EmojiCat emojiCat_ = osk::EmojiCat::All;
    std::string emojiQuery_;
    std::vector<size_t> emojiFiltered_;
    float emojiScroll_ = 0;
    int emojiSel_ = 0;
    int emojiHover_ = -1;     // filtered index, or -1
    int emojiTabHover_ = -1;  // category index, or -1
    int emojiBtnHover_ = 0;   // 0=none, 1=back/close, 2=clear, 3=backspace
    bool emojiDrag_ = false;
    bool emojiDragged_ = false;
    uint32_t emojiDragId_ = 0;
    double emojiDragStartY_ = 0;
    float emojiDragStartScroll_ = 0;
    uint64_t copiedUntilMs_ = 0;
    ms_rect &activePlace() { return mode_ == Mode::EmojiOnly ? emojiPlace_ : place_; }
    const ms_rect &activePlace() const { return mode_ == Mode::EmojiOnly ? emojiPlace_ : place_; }
};

}  // namespace stillwater::ui
