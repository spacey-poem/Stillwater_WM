// Sticky modifiers on screen: a small glass pill at the bottom centre of the
// main output naming the modifiers held for the next key ("Shift",
// "Ctrl + Alt"), from the core's MS_KEY_LATCHED (plugin.h ms_key_modes). It
// rises when a tap holds a modifier and drops away the moment the hold is
// used up, cancelled or runs out. A modifier held down the ordinary way
// never shows it.
//
// It also flashes "Caps Lock on" / "Caps Lock off" for a moment when a
// double-tapped Shift flips Caps Lock.
//
//   look     the OSD's card (the windowCard colour over the core's glass,
//            rim and shadow), the words centred in labelLarge bold.
//   input    none: it never takes the pointer.
#pragma once

#include "stillwater/plugin.hpp"
#include "ui/bar_theme.hpp"
#include "ui/kit/ui.hpp"

#include <string>

namespace stillwater::ui {

class Gpu;

struct ModifierHintConfig {
    Theme theme;
    int32_t screenWidth = 0, screenHeight = 0;
    double scale = 1.0;
    float z = 3.0f;         // the notice height
    float bottomInset = 0;  // a bar along the bottom edge: the pill rests above it
    bool operator==(const ModifierHintConfig &) const = default;
};

class ModifierHint {
public:
    ModifierHint(const Host &host, Gpu &gpu);
    ~ModifierHint();
    ModifierHint(const ModifierHint &) = delete;
    ModifierHint &operator=(const ModifierHint &) = delete;

    void update(const ModifierHintConfig &cfg);
    // The ms_mods held now (0: none, the pill goes).
    void latched(uint32_t mods);
    // Caps Lock flipped: shown for a moment (unless modifiers are held: those win).
    void capsLock(bool on);
    void setGlass(uint32_t material);
    bool timer(ms_handle t);
    bool owns(ms_handle node) const { return node && node == node_; }
    void paint(ms_handle node, const ms_canvas_target &t);
    // Where the pill is when up (output logical px).
    ms_rect box() const;
    bool shown() const { return shown_; }
    const std::string &text() const { return text_; }
    std::string describe() const;

    // "Ctrl + Alt + Shift" for the ms_mods bits (MS_MOD_ALTGR as "AltGr").
    static std::string words(uint32_t mods);

private:
    void show(const std::string &text, uint32_t hideAfterMs);
    void hide();
    void place(bool animate);
    float restY() const;
    float hiddenY() const;

    const Host &host_;
    Gpu &gpu_;
    ModifierHintConfig cfg_;
    ms_handle node_ = 0, hideTimer_ = 0;
    std::string text_;
    bool shown_ = false;
    float w_ = 0;
    int32_t texW_ = 0, texH_ = 0;
    uint32_t material_ = MS_MATERIAL_NONE;
    uint32_t mods_ = 0;
    kit::Ui ui_;
};

}  // namespace stillwater::ui
