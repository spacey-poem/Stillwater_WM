// The on-screen keyboard as the shell has it: made when it is first asked for, there again after a reload, told what its keys
// say. How it looks, where it lies and what a finger does: shell_ui/prompts/on_screen_keyboard.*. When and with what settings:
// glue/osk_glue.cpp.
//
// It comes by itself for a text field that is pressed and goes with that field; one that was asked for stays until it is put away.
#pragma once

#include "stillwater/plugin.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <string>

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/bar/shortcut_menu.hpp"
#include "shell_ui/prompts/on_screen_keyboard.hpp"
#endif

namespace stillwater::iface {

class OskPart {
public:
    struct Needs {
        std::function<void()> changed;                        // opened or put away
        std::function<void(const ms_rect &)> placed;          // the floating one, by hand
        std::function<void(const std::string &)> say;         // to the screen reader
        std::function<void(const std::string &)> picked;      // in its shortcut's menu: a row's id
        std::function<bool(const std::string &)> commitText;  // UTF-8 emoji insert; false if fell back to clipboard
    };
    OskPart(Host &host, Needs needs) : host_(host), needs_(std::move(needs)) {}
    OskPart(const OskPart &) = delete;
    OskPart &operator=(const OskPart &) = delete;

    bool isOpen() const { return open_; }
    std::pair<int, int> corner() const { return ui_ ? ui_->corner() : std::pair{0, 0}; }
    // From the stash: it was open. Nothing is told.
    void wasOpen(int byItself) { open_ = true, for_ = For(std::clamp(byItself, 0, 2)); }
    int byItself() const { return int(for_); }
    // What typing goes into now: an app's field, one of the shell's (it hides the app's), if any. `pressed`: just now, by what is to
    // bring the keyboard.
    enum class For { None, App, Shell };
    void field(For what, bool pressed);
    void faces(std::string_view text) { faces_ = text, said_ = false; }

#ifdef MYSHELL_HAVE_SKIA
    void set(bool open);
    void emojiToggle();
    bool emojiMode() const { return open_ && ui_ && ui_->emojiMode(); }
    void setMood(const ui::OnScreenKeyboard::Mood &m);
    // With every sync of the bar. The first one says how much of the screen is taken, also when that is nothing: what a
    // version before this one took is still taken.
    void sync(ui::Gpu &gpu, const ui::OskConfig &cfg, const ms_rect &place);
    // The shortcut's menu: where the keyboard is to be (a right click or a long press).
    void menu(const ui::hero::Launch &from);
    void menuSync(ui::Gpu &gpu, const ui::ShortcutMenuConfig &cfg);
    void menuGlass(uint32_t material) { if (menu_) menu_->setGlass(material); }
    ms_rect menuBox() const { return menu_ ? menu_->box() : ms_rect{}; }
    bool menuOpen() const { return menu_ && menu_->isOpen(); }
    bool menuHeld() const { return menu_ && (menu_->isOpen() || menu_->canvas()); }  // it hangs from the bar still
    void menuPointer(double x, double y) { if (menu_) menu_->pointer(x, y); }
    bool menuButton(uint32_t button, bool pressed) { return menu_ && menu_->button(button, pressed); }
    bool menuKey(uint32_t sym) { return menu_ && menu_->key(sym); }
    bool settled(ms_handle node) { return menu_ && menu_->settled(node); }
    void stop();  // the bar's things go (a reload, no Skia any more)
    // The core's events; true: the keyboard's own.
    bool finger(ms_handle node, uint32_t id, uint32_t phase, double x, double y);
    bool pointer(double x, double y);
    bool button(double x, double y, uint32_t button, bool pressed);
    bool scroll(double x, double y, double dy);
    bool key(uint32_t sym, uint32_t mods);
    bool timer(ms_handle t);
    bool paint(ms_handle node, const ms_canvas_target &t);
    std::string describe() const;
#endif

private:
    Host &host_;
    Needs needs_;
    bool open_ = false, said_ = false, first_ = true, pendingEmojiOnly_ = false;
    std::string faces_;
    For for_ = For::None;  // what it came by itself for
    ms_handle leaves_ = 0;
#ifdef MYSHELL_HAVE_SKIA
    std::unique_ptr<ui::OnScreenKeyboard> ui_;
    ui::OnScreenKeyboard::Mood mood_;
    std::unique_ptr<ui::ShortcutMenu> menu_;
#endif
};

}  // namespace stillwater::iface
