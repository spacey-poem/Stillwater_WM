// The main monitor's on-screen display, drawn by the plugin with Skia: the
// brightness and volume cards, in one of two placements.
//
//   centred  the default, for any keyboard and monitor: one card at a time at
//            the bottom centre, over the sticky modifiers' pill
//            (shell_ui/prompts/modifier_hint.hpp). A press of the other kind swaps it in place.
//   by key   `alignToKeys`, for a Chromebook's top row on its built-in panel:
//            each card right above its keys. Brightness is two keys wide
//            (down, up), volume three (mute, down, up), contiguous, each
//            `keySizePx` wide from `leftOffsetPx` (-1: the five keys centred),
//            as Settings > Desktop > On-screen display lines them up.
//
//   look     each card is the slider: a glass pill whose accent fill grows
//            from the left to the value, the icon at its left and the number
//            at its right, both turning to the on-accent colour where the
//            fill passes under them. Muted: a grey fill and "Muted";
//            boosted (adaptive brightness above the user's level): a glow at
//            the fill's tip. No keycaps.
//   motion   a card slides up out of the bottom edge on a press and back
//            down 1.5 s after the last one; the fill and the number ease to
//            the new value. The preview (Settings, by key only) keeps both up.
//   input    none: it never takes the pointer.
//
// The values are the shell's (it steps them by its curves, then sends
// SHELL_OSD show); this only draws them.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"
#include "ui/motion.hpp"

#include <string>

namespace stillwater::ui {

class Gpu;

struct BuiltinDisplayOsdConfig {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;
    double scale = 1.0;
    float z = 3.0f;          // the notice height
    bool alignToKeys = false;  // each card above its keys, else one card centred
    int keySizePx = 60;      // one media key, gap included (logical px)
    int leftOffsetPx = -1;   // the first brightness key's left edge; -1: the five keys centred
    float bottomInset = 0;   // a bar along the bottom edge: the cards rest above it
    bool preview = false;    // both cards up, no auto-hide (Settings' alignment preview)
    bool operator==(const BuiltinDisplayOsdConfig &) const = default;
};

class BuiltinDisplayOsd {
public:
    enum CardId { Brightness = 0, Volume = 1, CardCount = 2 };

    BuiltinDisplayOsd(const Host &host, Gpu &gpu);
    ~BuiltinDisplayOsd();
    BuiltinDisplayOsd(const BuiltinDisplayOsd &) = delete;
    BuiltinDisplayOsd &operator=(const BuiltinDisplayOsd &) = delete;

    void update(const BuiltinDisplayOsdConfig &cfg);
    // A press was applied: kind "brightness" | "kbd_backlight" | "volume",
    // action "up" | "down" | "mute" | "" (a refresh, nothing pressed).
    // `present`: false only updates the values (a card that is down stays down).
    void show(const std::string &kind, const std::string &action, int value, bool muted, bool boosted, bool present = true);
    void setGlass(CardId card, uint32_t material);
    bool timer(ms_handle t);
    bool owns(ms_handle node) const;
    void paint(ms_handle node, const ms_canvas_target &t);
    // Where the card is when up (output logical px).
    ms_rect box(CardId card) const;
    bool shown(CardId card) const { return cards_[card].shown; }
    std::string describe() const;

private:
    struct Card {
        ms_handle node = 0, hideTimer = 0;
        bool shown = false, placed = false;
        int keys = 2, firstKey = 0;  // its keys in the five-key group
        int value = 0;
        bool muted = false, boosted = false, keyboard = false;
        uint32_t material = MS_MATERIAL_NONE;
        int32_t texW = 0, texH = 0;
        float w = 0;  // as the texture was sized
        kit::Ui ui;

        bool init = false;
        Anim volAnim{0.f};
        Anim muteAnim{0.f};
    };

    float groupLeft() const;
    float cardX(const Card &c) const;
    float cardW(const Card &c) const;
    float restY() const;
    float hiddenY() const;
    void ensure(Card &c);
    void place(Card &c, bool animate);
    void present(Card &c);
    void hide(Card &c, bool animate = true);
    void draw(Card &c);
    std::string iconFor(const Card &c, CardId id) const;

    const Host &host_;
    Gpu &gpu_;
    BuiltinDisplayOsdConfig cfg_;
    Card cards_[CardCount];
};

}  // namespace stillwater::ui
