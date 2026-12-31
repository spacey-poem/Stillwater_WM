// System > Accessibility: what makes the desktop easier to see, hear and use, in one place. It keeps nothing of its own: its switches are the
// ones of the pages they come from (the same ids, so the same handlers), and the rest are ways to those pages.

#include "app.hpp"
#include "shortcut_keys.hpp"

#include <algorithm>

namespace settings {
using namespace kit;

namespace {
constexpr float kRow = 62.f;

// The shortcut that does `action`, by its place in the list; -1: none has it.
int shortcutOf(const std::vector<stillwater::shortcuts::Binding> &all, const std::string &action) {
    const auto it = std::find_if(all.begin(), all.end(), [&](const auto &b) { return b.action == action; });
    return it == all.end() ? -1 : int(it - all.begin());
}
}  // namespace

void App::accessibilityPage(float x, float &y, float w) {
    const auto &P = ui_.pal();
    const auto &speech = speech_.cfg;
    const auto begin = [&](const char *id, const char *title, int rows) {
        section(id, title, x, y, w);
        card({x, y, w, 8.f + float(rows) * kRow + float(rows - 1)});
        y += 4.f;
    };
    const auto next = [&](bool last) {
        y += kRow;
        if (last) { y += 4.f + 16.f; return; }
        fill(ui_, {x + 16.f, y, w - 32.f, 1.f}, 0, fade(P.outlineVariant, 0.55f));
        y += 1.f;
    };
    const auto toggle = [&](const std::string &id, const char *icon, const char *title, const std::string &sub, bool on, bool can, bool last = false) {
        const Box at = listRow(ui_, id, {x + 4.f, y, w - 8.f, kRow},
                               {.icon = icon, .text = title, .supportingText = sub, .zoomHover = true, .enabled = can, .trailingWidth = 64.f, .flags = kClick});
        toggleSwitch(ui_, id + "/sw", at.x, at.cy() - kSwitchH / 2.f, on, can, false);
        next(last);
    };
    const auto link = [&](const std::string &to, const char *icon, const char *title, const char *sub, const std::string &now, bool last = false) {
        listRow(ui_, "a11y/" + to, {x + 4.f, y, w - 8.f, kRow},
                {.icon = icon, .text = title, .supportingText = sub, .trailingText = now, .trailingIcon = "chevron_right", .zoomHover = true, .flags = kClick});
        next(last);
    };
    const auto keysOf = [&](const char *action) {
        const int i = shortcutOf(shortcuts_, action);
        return i < 0 ? std::string("No key yet") : comboText(shortcuts_[size_t(i)].mods, shortcuts_[size_t(i)].sym);
    };

    begin("accessibility", "Seeing", 5);
    toggle("speech/reader", "record_voice_over", "Screen reader",
           speech_.installed ? "Says what has the keyboard, and where the text cursor goes \u00b7 Super+Alt+S" : "Needs Speech Dispatcher (the package speech-dispatcher)",
           speech.reader, speech_.installed && !readOnly_);
    link("speech", "graphic_eq", "Voice", "Which one reads, how fast and how loud", "");
    link("display", "zoom_in", "Size of everything", "Text, buttons and windows, for each monitor", "");
    link("cursor", "arrow_selector_tool", "Cursor size", "A larger arrow is easier to find", std::to_string(appearCfg_.cursorSize) + " px");
    link("appearance", "contrast", "Light, dark and colors", "Theme and accent color", theme_.dark ? "Dark" : "Light", true);

    begin("a11y_speech", "Listening and speaking", 3);
    link("key/read_window", "volume_up", "Read a window aloud", "A key that reads the text of the window in front, or stops", keysOf("read_window"));
    link("key/dictate", "mic", "Dictate", "A key that types what you say into the window in front", keysOf("dictate"));
    link("speech#dictation", "speech_to_text", "Dictation engine", "What makes text of your voice, on this computer",
         stillwater::speech::programAt(speech.engine).empty() || speech.model.empty() ? "Not set up" : "", true);

    begin("a11y_keyboard", "Keyboard", 5);
    toggle("kbd/sw/sticky_keys", "keyboard_capslock", "Sticky modifiers", "Tap Shift, Ctrl, Alt or Super and it stays down for the next key", pointerPref("sticky_keys") != 0, true);
    toggle("kbd/sw/shift_caps", "text_fields", "Double-tap Shift for Caps Lock", "Two quick taps of Shift turn Caps Lock on or off", pointerPref("shift_caps") != 0, true);
    link("keys#screen_keyboard", "keyboard_keys", "On-screen keyboard", "Type with a finger, a pen or only a mouse", pointerPref("osk_auto") == 2 ? "Touched or clicked" : pointerPref("osk_auto") == 1 ? "When touched" : "By shortcut");
    toggle("kbd/sw/osk_secret", "password", "On-screen keys in password fields", "Pressed keys show, and the screen reader says them", pointerPref("osk_secret") != 0, true);
    link("keys", "keyboard", "Caps Lock key, repeated presses", "What Caps Lock does, and ignoring a key that bounces", "", true);
    y = lines(ui_, wrap(ui_, "Settings, Files, Music and other Stillwater apps work without a mouse. Tab and Shift+Tab go from one control to the next, F6 from one part of the window to another. "
                             "The arrows move through lists and pages, Enter or Space presses, and Escape puts the ring away. "
                             "The same keys work in the Control menu (Super+A), the notifications (Super+N) and the shortcuts (Super+X); there Escape closes.", type::bodyMedium, w - 8.f, 6),
              x + 4.f, y + 8.f, 20.f, type::bodyMedium, P.colorOnSurfaceVariant) + 16.f;

    begin("a11y_pointer", "Mouse & touchpad", 2);
    link("pointer", "mouse", "Speed and clicks", "Pointer speed, tapping, scrolling, and ignoring a double press", "");
    link("windows#buttons", "web_asset", "Window buttons", "Which ones a window has, and at which end", "", true);
}

bool App::accessibilityEvent(const Event &e) {
    std::string to;
    if (!e.under("a11y/", &to)) return false;
    if (to.rfind("key/", 0) != 0) {
        navigate(to);
        return true;
    }
    // Straight to that action's keys
    const std::string action = to.substr(4);
    navigate("keys#keys");
    refreshShortcuts();
    const int i = shortcutOf(shortcuts_, action);
    openKeySetter(i, false);
    if (i < 0) keySetter_.group = "Speech", keySetter_.action = action;
    return true;
}

}  // namespace settings
