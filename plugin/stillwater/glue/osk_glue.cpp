// The on-screen keyboard (parts/osk_part.*): the shortcut "keyboard" and the action of that name bring it up and put it away.
// Settings: input.conf `osk_float` (a small floating one instead of the screen's short edge), `osk_left` (on a wide screen that
// edge is the left one), `osk_top` (on an upright one the top), `osk_box` (where the floating one was left). A right click or a long
// press on the shortcut has a menu of the same (oskMenuSync).
//
// Docked it has room of its own (ms_host.screen_inset): world.output is what is left of the monitor, so nothing else here
// knows of it. What is typed goes in as the person's own keys, wherever the keyboard focus is: an app, the launcher, a
// password card. The lock and the login screen have one of their own (tools/lock/keyboard.*): what is typed there is
// not for here.
//
// It comes by itself when a text field is pressed by a finger or a pen (`osk_auto` 1; 2: with the mouse too; 0: never) and goes
// when that field does. Apps' fields are what they tell input methods (ms_module.text_field: apps that say nothing, X11's among
// them, leave it to the shortcut); the shell's own are asked here (oskLook) and told to nobody. While one hides what is typed no
// key looks pressed and the reader doesn't say it, unless `osk_secret` is 1.

#include "interface.hpp"

#ifdef MYSHELL_HAVE_SKIA
#include "shell_ui/capture/screenshot.hpp"
#include "shell_ui/launcher/command_palette.hpp"
#include "shell_ui/launcher/start_panel.hpp"
#include "shell_ui/popouts/calendar_popout.hpp"
#include "shell_ui/prompts/critical_overlay.hpp"
#endif

#include <cstdio>

namespace stillwater::iface {

OskPart::Needs Interface::oskNeeds() {
    return {
        [this] { skiaBarSync(); },
        [this](const ms_rect &r) {
            settings_.input["osk_box"] = std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.w) + "," + std::to_string(r.h);
            saveInput();
        },
        [this](const std::string &s) { speech_.keySays(s); },
        [this](const std::string &where) { oskPicked(where); },
        [this](const std::string &text) {
            if ((oskField_ & MS_FIELD_ON) && autocorrectCommitText(text)) return true;
            clipboard_.copyText(text, "stillwater.emoji");
            return false;
        },
    };
}

void Interface::onKeymap(std::string_view faces) {
    osk_.faces(faces);
    if (osk_.isOpen()) skiaBarSync();
}

#ifdef MYSHELL_HAVE_SKIA

void Interface::oskToggle() {
    if (!host.canInset()) return host.info("on-screen keyboard: the core is an older one");
    osk_.set(!osk_.isOpen());
}

void Interface::oskEmojiToggle() {
    if (!host.canInset()) return host.info("emoji picker: the core is an older one");
    osk_.emojiToggle();
}

void Interface::onTextField(uint32_t flags) {
    oskField_ = flags;
    oskLook();
    oskField_ &= ~(MS_FIELD_TOUCHED | MS_FIELD_CLICKED);
}

// After every hook: what is typed into now, and whether that was just pressed.
void Interface::oskLook() {
    using ui::Typing;
    const std::string &by = settings_.input["osk_auto"];
    Typing now = Typing::None;
    const void *who = nullptr;
    uint32_t presses = 0;
    if (!host.sessionLocked() && deskShown_) {
        if (overlayHasKeys()) {
            const ui::OverlayContent *c = overlay_->focusedContent();
            if (c && c->typing() != Typing::None) now = c->typing(), who = c, presses = c->fieldPresses;
        } else if (shotEditor_ && shotEditor_->isOpen()) {
            if (shotEditor_->typing()) now = Typing::Text, who = shotEditor_;
        } else if (paletteUiOpen()) {
            now = Typing::Text, who = skiaPalette_, presses = skiaPalette_->fieldPresses();
        } else if (skiaStart_ && skiaStart_->fieldPresses()) {
            now = Typing::Text, who = skiaStart_, presses = skiaStart_->fieldPresses();
        } else if (skiaCal_ && skiaCal_->fieldPresses()) {
            now = Typing::Text, who = skiaCal_, presses = skiaCal_->fieldPresses();
        } else if (ext_) {  // a plugin's popout, a bar's own launcher
            if (const auto t = ext_->popoutTyped(); t.presses) now = t.secret ? Typing::Secret : Typing::Text, who = t.popout, presses = t.presses;
        }
    }
    const bool shell = who != nullptr;
    bool pressed = false;
    if (shell) pressed = (who != oskWho_ || presses != oskPresses_) && ((by != "0" && host.lastTouched()) || (by == "2" && host.lastClicked()));
    else if (oskField_ & MS_FIELD_ON) {
        now = oskField_ & MS_FIELD_SECRET ? Typing::Secret : Typing::Text;
        pressed = (by != "0" && oskField_ & MS_FIELD_TOUCHED) || (by == "2" && oskField_ & MS_FIELD_CLICKED);
    }
    oskWho_ = who, oskPresses_ = presses;
    const bool covered = now == Typing::Secret && settings_.input["osk_secret"] != "1";
    osk_.setMood({.quiet = covered, .hidden = covered, .speaks = speech_.reader() && speech_.ready()});
    osk_.field(shell ? OskPart::For::Shell : now != Typing::None ? OskPart::For::App : OskPart::For::None, pressed);
}

void Interface::oskSync(const ui::Theme &theme) {
    if (!gpu_) return;
    ui::OskConfig c;
    c.theme = theme;
    for (const OutputInfo &o : world.outputs)
        if (o.primary) c.screenWidth = o.rect.w, c.screenHeight = o.rect.h;
    c.scale = world.output.scale > 0 ? world.output.scale : 1.0;
    c.radius = windowRadius();
    c.floating = settings_.input["osk_float"] == "1";
    c.left = settings_.input["osk_left"] == "1";
    c.top = settings_.input["osk_top"] == "1";
    c.z = heights_.zFor(3.f) + 0.3f;
    // With the floating windows; over what has the keyboard while that is the shell's own.
    c.floatZ = overlayHasKeys() || paletteUiOpen() || (skiaStart_ && skiaStart_->isOpen()) || (ext_ && ext_->popoutOpen()) ? c.z : heights_.zFor(1.5f) + 0.1f;
    ms_rect box{};
    if (std::sscanf(settings_.input["osk_box"].c_str(), "%d,%d,%d,%d", &box.x, &box.y, &box.w, &box.h) != 4) box = {};
    osk_.sync(*gpu_, c, box);
}

// The edges there are to choose from are the screen's short ones.
void Interface::oskMenuSync(const ui::PopoutFrame &frame) {
    if (!gpu_) return;
    bool upright = false;
    for (const OutputInfo &o : world.outputs)
        if (o.primary) upright = o.rect.h >= o.rect.w;
    const bool floats = settings_.input["osk_float"] == "1", other = settings_.input[upright ? "osk_top" : "osk_left"] == "1";
    ui::ShortcutMenuConfig c;
    c.frame() = frame;
    if (upright)
        c.rows = {{"bottom", "dock_to_bottom", "Dock at bottom", true, !floats && !other}, {"top", "toolbar", "Dock at top", true, !floats && other}};
    else
        c.rows = {{"right", "dock_to_left", "Dock right", true, !floats && !other}, {"left", "dock_to_right", "Dock left", true, !floats && other}};
    c.rows.push_back({"float", "picture_in_picture", "Floating", true, floats});
    osk_.menuSync(*gpu_, c);
    osk_.menuGlass(popoutGlass(frame.theme, osk_.menuBox()));
}

void Interface::oskPicked(const std::string &where) {
    auto &in = settings_.input;
    in["osk_float"] = where == "float" ? "1" : "0";
    if (where == "left" || where == "right") in["osk_left"] = where == "left" ? "1" : "0";
    if (where == "top" || where == "bottom") in["osk_top"] = where == "top" ? "1" : "0";
    saveInput();
    skiaBarSync();
}

void Interface::onFinger(ms_handle node, uint32_t id, uint32_t phase, double x, double y) {
    kbdActivity();
    osk_.finger(node, id, phase, x, y);
}

// Test runs only: it says which keys are down.
std::string Interface::oskCommand(std::string_view arg) {
    if (arg == "open" || arg == "close") osk_.set(arg == "open");
    else if (arg == "toggle") oskToggle();
    else if (arg == "emoji") oskEmojiToggle();
    else if (arg == "menu") {
        runQuickAction("keyboard", true, shortcutKey("keyboard"));
        const ms_rect b = osk_.menuBox();
        return osk_.menuOpen() ? "menu open at " + std::to_string(b.x) + "," + std::to_string(b.y) + " " + std::to_string(b.w) + "x" + std::to_string(b.h) : "menu closed";
    } else if (!arg.empty()) return "usage: osk [open|close|toggle|emoji|menu]";
    return osk_.describe();
}

#else

void Interface::oskToggle() {}
void Interface::oskEmojiToggle() {}
void Interface::oskLook() {}
void Interface::onTextField(uint32_t) {}
void Interface::oskPicked(const std::string &) {}
void Interface::onFinger(ms_handle, uint32_t, uint32_t, double, double) {}
std::string Interface::oskCommand(std::string_view) { return "built without Skia"; }

#endif

}  // namespace stillwater::iface
