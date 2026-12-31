// Input > Keyboard: the user's shortcuts and key remaps, and the
// compositor's own bindings for reference. The bindings live in
// shortcuts.conf (plugin util/shortcuts.hpp); this page writes it and
// sends RELOAD_SHORTCUTS, and the plugin (policy/shortcuts.cpp) acts on it.
//
// The setter is a popout over the page:
//   a. the keys: while it listens the compositor hands every press to it
//      (CAPTURE_KEYS, shortcut_keys.hpp), so media, power and keys the
//      compositor binds can be recorded too. Esc alone stops listening.
//   b. what they do: an action (media, system, shell, a command), or for a
//      remap the multimedia key the key should act as.
#include "app.hpp"
#include "shortcut_keys.hpp"
#include "util/i18n.hpp"

#include <algorithm>
#include <cmath>

namespace settings {
using namespace kit;
namespace sc = stillwater::shortcuts;
using stillwater::svc::monoMs;

namespace {

constexpr float kRowH = 64.f, kCapH = 26.f, kChipRow = 40.f;
const char *const kGroups[] = {"Media", "System", "Shell", "Screen", "Monitors", "Speech", "Command"};

float capsWidth(Ui &ui, const std::vector<std::string> &parts) {
    float w = 0;
    for (const auto &p : parts) w += textWidth(ui, p, type::labelMedium) + 16 + 4;
    return parts.empty() ? 0 : w - 4;
}

// Keycaps from x, centred on cy; returns the width.
float caps(Ui &ui, const std::vector<std::string> &parts, float x, float cy, bool large = false) {
    const auto &P = ui.pal();
    const Font f = large ? type::titleMedium : type::labelMedium;
    const float h = large ? 40.f : kCapH, pad = large ? 14.f : 8.f;
    float cx = x;
    for (const auto &p : parts) {
        const float w = textWidth(ui, p, f) + 2 * pad;
        rect(ui, {cx, cy - h / 2, w, h}, large ? 10.f : 7.f, P.surfaceContainerHigh, 1, fade(P.outlineVariant, .8f));
        fill(ui, {cx + 2, cy + h / 2 - 2, w - 4, 2}, 1, fade(P.outlineVariant, .5f));  // the key's lower lip
        label(ui, p, {cx, cy - h / 2, w, h - 1}, f, P.colorOnSurface, Align::Center);
        cx += w + (large ? 8.f : 4.f);
    }
    return cx - x - (parts.empty() ? 0 : (large ? 8.f : 4.f));
}

float largeCapsWidth(Ui &ui, const std::vector<std::string> &parts) {
    float w = 0;
    for (const auto &p : parts) w += textWidth(ui, p, type::titleMedium) + 28 + 8;
    return parts.empty() ? 0 : w - 8;
}

std::string bindingTitle(const sc::Binding &b) {
    if (b.action == "exec") return "Run " + b.arg;
    const sc::Action *a = sc::action(b.action);
    return a ? a->title : b.action;
}

}  // namespace

// Chips that wrap; returns the height. draw=false only measures.
float chipRows(Ui &ui, const std::string &prefix, const std::vector<std::pair<std::string, ChipSpec>> &items, float x, float y,
               float w, bool draw) {
    float cx = x, cy = y;
    for (const auto &[id, spec] : items) {
        const float cw = chipWidth(ui, spec);
        if (cx > x && cx + cw > x + w) cx = x, cy += kChipRow;
        if (draw) chip(ui, prefix + id, cx, cy, spec);
        cx += cw + 6;
    }
    return items.empty() ? 0 : cy - y + kChipRow;
}

void App::refreshShortcuts() {
    if (keySetter_.open) return;
    auto got = loadShortcuts();
    if (got != shortcuts_) {
        shortcuts_ = std::move(got);
        dirty_ = true;
    }
}

void App::openKeySetter(int index, bool remap) {
    keySetter_ = {};
    keySetter_.open = true;
    keySetter_.remap = remap;
    keySetter_.index = index;
    keyCmd_.clear(monoMs());
    if (index >= 0 && index < int(shortcuts_.size())) {
        const sc::Binding &b = shortcuts_[size_t(index)];
        keySetter_.remap = b.action == "remap";
        keySetter_.sym = b.sym;
        keySetter_.mods = b.mods;
        if (keySetter_.remap) {
            keySetter_.target = uint32_t(std::strtoul(b.arg.c_str(), nullptr, 0));
        } else {
            keySetter_.action = b.action;
            if (const sc::Action *a = sc::action(b.action)) keySetter_.group = a->group;
            if (b.action == "exec") keyCmd_.insert(b.arg, monoMs());
        }
    } else {
        startKeyListening();  // a new one: straight to the keys
    }
    dirty_ = true;
}

void App::startKeyListening() {
    keySetter_.held = 0;
    if (!keyCapture_.start()) {
        keySetter_.listening = false;
        notify({Notice::Error, "Can't reach the compositor (myshell-wm.sock): keys can't be recorded"});
        return;
    }
    keySetter_.listening = true;
    keySetter_.listenStart = monoMs();
    if (focus_) focus(0);
}

void App::stopKeyListening() {
    keyCapture_.stop();
    keySetter_.listening = false;
    keySetter_.held = 0;
}

void App::closeKeySetter() {
    stopKeyListening();
    keySetter_ = {};
    if (focus_ == 6) focus(0);
    keyCmd_.clear(monoMs());
    dirty_ = true;
}

void App::keyCaptureInput() {
    for (const CapturedKey &k : keyCapture_.take()) {
        if (!keySetter_.listening) continue;
        const uint32_t mods = k.mods & sc::kModMask;
        if (const uint32_t bit = modBitOf(k.sym)) {
            keySetter_.held = k.pressed ? (mods | bit) : (mods & ~bit);
            continue;
        }
        if (!k.pressed) continue;
        if (k.sym == XKB_KEY_Escape && !mods) {  // Esc alone: stop, keep what was there
            stopKeyListening();
            continue;
        }
        keySetter_.sym = k.sym;
        keySetter_.mods = mods;
        stopKeyListening();
    }
    if (keySetter_.listening && !keyCapture_.active()) {
        keySetter_.listening = false;
        notify({Notice::Error, "The compositor stopped sending keys"});
    }
    dirty_ = true;
}

// The binding the setter describes; empty action: not complete yet.
static sc::Binding setterBinding(const KeySetter &s, const std::string &cmd) {
    sc::Binding b{s.mods, s.sym, {}, {}};
    if (!s.sym) return b;
    if (s.remap) {
        if (s.target) b.action = "remap", b.arg = sc::hex(s.target);
    } else if (s.action == "exec") {
        std::string c = cmd;
        while (!c.empty() && c.back() == ' ') c.pop_back();
        while (!c.empty() && c.front() == ' ') c.erase(0, 1);
        if (!c.empty()) b.action = "exec", b.arg = c;
    } else if (!s.action.empty()) {
        b.action = s.action;
    }
    return b;
}

// Another binding on the same keys (not the one being edited); -1: none.
int App::shortcutClash(uint32_t mods, uint32_t sym, int except) const {
    for (size_t i = 0; i < shortcuts_.size(); ++i)
        if (int(i) != except && sc::matches(shortcuts_[i], sym, mods)) return int(i);
    return -1;
}

bool App::writeShortcuts(std::vector<sc::Binding> list) {
    if (readOnly_) {
        notify({Notice::Info, "Read-only mode: no shortcut was changed."});
        return false;
    }
    bool reached = false;
    if (!saveShortcuts(list, reached)) {
        notify({Notice::Error, "Could not save " + shortcutsPath()});
        return false;
    }
    shortcuts_ = std::move(list);
    if (!reached) notify({Notice::Info, "Saved. The compositor isn't answering; it reads them when it starts."});
    dirty_ = true;
    return true;
}

bool App::keysEvent(const Event &e) {
    std::string tail;
    if (e.is("keys/add")) {
        openKeySetter(-1, false);
    } else if (e.is("keys/addRemap")) {
        openKeySetter(-1, true);
    } else if (e.under("keys/edit/", &tail)) {
        openKeySetter(std::atoi(tail.c_str()), false);
    } else if (e.under("keys/del/", &tail)) {
        const int i = std::atoi(tail.c_str());
        if (i < 0 || i >= int(shortcuts_.size())) return true;
        auto list = shortcuts_;
        const std::string what = comboText(list[size_t(i)].mods, list[size_t(i)].sym);
        const auto before = shortcuts_;
        list.erase(list.begin() + i);
        if (writeShortcuts(std::move(list))) notify({Notice::Info, what + " removed", "Undo", [this, before] { writeShortcuts(before); }});
    } else if (e.is("keys/dlg/listen")) {
        if (keySetter_.listening) stopKeyListening();
        else startKeyListening();
    } else if (e.is("keys/dlg/cancel") || e.is("keys/dlg/scrim")) {
        closeKeySetter();
    } else if (e.under("keys/dlg/group/", &tail)) {
        keySetter_.group = tail;
        if (const sc::Action *a = sc::action(keySetter_.action); !a || a->group != tail) keySetter_.action.clear();
        if (tail == "Command") {
            keySetter_.action = "exec";
            focus(6);
        }
    } else if (e.under("keys/dlg/action/", &tail)) {
        keySetter_.action = tail;
        if (tail == "exec") focus(6);
    } else if (e.under("keys/dlg/target/", &tail)) {
        keySetter_.target = uint32_t(std::strtoul(tail.c_str(), nullptr, 0));
    } else if (e.is("keys/dlg/save")) {
        const sc::Binding b = setterBinding(keySetter_, keyCmd_.text);
        if (b.action.empty()) return true;
        auto list = shortcuts_;
        int index = keySetter_.index;
        if (index >= 0 && index < int(list.size())) list[size_t(index)] = b;
        else list.push_back(b), index = int(list.size()) - 1;
        // The keys do one thing: an older binding on them goes.
        std::string replaced;
        for (int i = int(list.size()) - 1; i >= 0; --i) {
            if (i == index || !sc::matches(list[size_t(i)], b.sym, b.mods)) continue;
            replaced = bindingTitle(list[size_t(i)]);
            list.erase(list.begin() + i);
            if (i < index) --index;
        }
        if (writeShortcuts(std::move(list))) {
            if (!replaced.empty()) notify({Notice::Info, comboText(b.mods, b.sym) + " no longer does " + replaced});
            closeKeySetter();
        }
    } else if (e.under("kbd/sw/", &tail)) {
        if (tail.size() > 3 && tail.compare(tail.size() - 3, 3, "/sw") == 0) tail.resize(tail.size() - 3);
        if (tail != "sticky_keys" && tail != "shift_caps" && tail != "games_keys_off" && tail != "game_workspace" &&
            tail != "float_containers" && tail != "float_on_top" && tail != "osk_secret")
            return true;
        setPointerPref(tail, pointerPref(tail) != 0 ? 0 : 1);
    } else if (e.under("kbd/game/add/", &tail) || e.under("kbd/game/remove/", &tail)) {
        const bool add = e.under("kbd/game/add/", nullptr);
        if (!sendGameApp(add ? "add" : "remove", tail)) notify({Notice::Error, "The compositor didn't take the change (myshell-wm.sock)"});
        gameKeys_ = fetchGameKeys();
    } else if (e.under("kbd/wait/", &tail)) {
        const int ms = std::atoi(tail.c_str());
        if (ms >= 200) setPointerPref("sticky_ms", ms);
    } else if (e.under("kbd/caps/", &tail)) {
        const int v = std::atoi(tail.c_str());
        if (v >= 0 && v <= 6) setPointerPref("caps_key", v);
    } else if (e.under("kbd/osk/", &tail)) {
        if (tail == "osk_float/0" || tail == "osk_float/1") setPointerPref("osk_float", tail.back() - '0');
        if (tail == "osk_auto/0" || tail == "osk_auto/1" || tail == "osk_auto/2") setPointerPref("osk_auto", tail.back() - '0');
        if (tail == "osk_left/0" || tail == "osk_left/1") setPointerPref("osk_left", tail.back() - '0');
        if (tail == "osk_top/0" || tail == "osk_top/1") setPointerPref("osk_top", tail.back() - '0');
    } else if (e.under("kbd/debounce/", &tail)) {
        const int ms = std::atoi(tail.c_str());
        if (ms >= 0 && ms <= 200) setPointerPref("debounce_ms", ms);
    } else if (e.is("keys/dlg/box") || e.is("keys/cmd")) {
        // the dialog's own surface and the command field (focus: onButton)
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

void App::keys(float x, float &y, float w) {
    const auto &P = ui_.pal();

    // A row: icon, title, what it is; keycaps, edit, delete at the right.
    auto bindingRow = [&](size_t i, float ry, const std::string &icon, const std::string &title, const std::string &sub) {
        const sc::Binding &b = shortcuts_[i];
        const auto parts = comboParts(b.mods, b.sym);
        const PillSpec edit{.text = "", .icon = "edit", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
        const PillSpec del{.text = "", .icon = "delete", .variant = PillVariant::Text, .destructive = true, .compact = true, .zoomHover = true};
        const float ew = pillWidth(ui_, edit), dw = pillWidth(ui_, del);
        const float cw = std::min(capsWidth(ui_, parts), std::max(60.f, w * .4f));
        const std::string id = std::to_string(i);
        const Box slot = listRow(ui_, "keys/edit/" + id, {x + 4, ry, w - 8, 56},
                                 {.icon = icon, .text = title, .supportingText = sub, .zoomHover = true, .trailingWidth = cw + ew + dw + 20});
        {
            Ui::Scope clip(ui_, {slot.x, slot.y, cw + 2, slot.h});
            caps(ui_, parts, slot.x, slot.cy());
        }
        float px = slot.x + cw + 12;
        px += pillButton(ui_, "keys/edit/" + id, px, slot.cy() - 16, edit) + 4;
        ui_.tip("keys/edit/" + id, "Change");
        pillButton(ui_, "keys/del/" + id, px, slot.cy() - 16, del);
        ui_.tip("keys/del/" + id, "Remove");
    };
    auto emptyCard = [&](const std::string &id, const std::string &icon, const std::string &title, const std::string &sub) {
        card({x, y, w, kRowH + 8});
        listRow(ui_, id, {x + 4, y + 4, w - 8, 56}, {.icon = icon, .text = title, .supportingText = sub, .flags = kNoHover});
        y += kRowH + 8 + 12;
    };
    auto addButton = [&](const std::string &id, const std::string &text, const std::string &icon) {
        const PillSpec add{.text = text, .icon = icon, .variant = PillVariant::Tonal, .zoomHover = true};
        pillButton(ui_, id, x + w - pillWidth(ui_, add), y, add);
        y += 48;
    };

    std::vector<size_t> shortcuts, remaps;
    for (size_t i = 0; i < shortcuts_.size(); ++i) (shortcuts_[i].action == "remap" ? remaps : shortcuts).push_back(i);

    // ── Typing: sticky modifiers, Shift's double tap, the Caps Lock key (input.conf over
    // SET_INPUT; the plugin hands them to the core as key_modes) ──
    const bool sticky = pointerPref("sticky_keys") != 0;
    {
        constexpr float kSw = 64.f;
        auto toggle = [&](const std::string &key, const std::string &title, const std::string &sub, const std::string &icon) {
            listRow(ui_, "kbd/sw/" + key, {x + 4, y + 4, w - 8, kSw - 8},
                    {.icon = icon, .text = title, .supportingText = sub, .zoomHover = true, .trailingWidth = kSwitchW + 8, .flags = kClick});
            toggleSwitch(ui_, "kbd/sw/" + key + "/sw", x + w - 16 - kSwitchW, y + (kSw - kSwitchH) / 2, pointerPref(key) != 0, true, false);
            y += kSw;
        };
        auto divide = [&] {
            fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            y += 1;
        };
        const int waitMs = int(pointerPref("sticky_ms"));
        const int capsKey = int(pointerPref("caps_key"));
        const int debounceMs = int(pointerPref("debounce_ms"));
        std::vector<std::pair<std::string, ChipSpec>> waits;
        for (const auto &[ms, text] : std::vector<std::pair<int, const char *>>{{1500, "1.5 s"}, {3000, "3 s"}, {5000, "5 s"}, {10000, "10 s"}})
            waits.push_back({std::to_string(ms), {.text = text, .checkable = true, .selected = waitMs == ms}});
        static const char *const kCaps[] = {"Caps Lock", "Launcher", "Escape", "Backspace", "Ctrl", "Super", "Nothing"};
        std::vector<std::pair<std::string, ChipSpec>> capsChips;
        for (int i = 0; i < 7; ++i) capsChips.push_back({std::to_string(i), {.text = kCaps[i], .checkable = true, .selected = capsKey == i}});
        std::vector<std::pair<std::string, ChipSpec>> debounceChips;
        for (const auto &[ms, text] :
             std::vector<std::pair<int, const char *>>{{0, "Off"}, {5, "5 ms"}, {10, "10 ms"}, {15, "15 ms"}, {20, "20 ms"}, {30, "30 ms"}, {50, "50 ms"}})
            debounceChips.push_back({std::to_string(ms), {.text = text, .checkable = true, .selected = debounceMs == ms}});
        const float inner = w - 32;
        const float waitH = sticky ? 30 + chipRows(ui_, "", waits, 0, 0, inner, false) + 8 : 0;
        const float capsH = 52 + chipRows(ui_, "", capsChips, 0, 0, inner, false) + 8;
        const float debounceH = 52 + chipRows(ui_, "", debounceChips, 0, 0, inner, false) + 8;

        section("typing", stillwater::i18n::tr("settings.section.keys.typing", "Typing"), x, y, w);
        card({x, y, w, 2 * kSw + waitH + capsH + debounceH + 4});
        toggle("sticky_keys", stillwater::i18n::tr("settings.keys.stickyModifiers", "Sticky modifiers"),
               stillwater::i18n::tr("settings.keys.stickyModifiers.desc", "Tap Shift, Ctrl, Alt or Super and it stays down for the next key"),
               "keyboard_capslock");
        if (sticky) {
            label(ui_, stillwater::i18n::tr("settings.keys.waits", "Waits for the next key"), {x + 16, y + 2, inner, 20}, type::labelLarge, P.colorOnSurfaceVariant);
            chipRows(ui_, "kbd/wait/", waits, x + 16, y + 26, inner, true);
            y += waitH;
        }
        divide();
        toggle("shift_caps", stillwater::i18n::tr("settings.keys.shiftCaps", "Double-tap Shift for Caps Lock"),
               stillwater::i18n::tr("settings.keys.shiftCaps.desc", "Two quick taps of Shift turn Caps Lock on or off"), "text_fields");
        divide();
        label(ui_, stillwater::i18n::tr("settings.keys.capsKey", "Caps Lock key"), {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
        label(ui_, capsKey == 1 ? stillwater::i18n::tr("settings.keys.capsKey.launcher", "Opens the launcher, as tapping Super did")
                                : stillwater::i18n::tr("settings.keys.capsKey.desc", "What the Caps Lock key does"),
              {x + 16, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        chipRows(ui_, "kbd/caps/", capsChips, x + 16, y + 52, inner, true);
        y += capsH;
        divide();
        label(ui_, stillwater::i18n::tr("settings.keys.debounce", "Key debounce"), {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
        label(ui_, stillwater::i18n::tr("settings.keys.debounce.desc", "Ignore a press right after release to filter mechanical switch bounce"),
              {x + 16, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        chipRows(ui_, "kbd/debounce/", debounceChips, x + 16, y + 52, inner, true);
        y += debounceH + 12;

        // ── Games: the above stand aside while a game has the focus (the plugin decides) ──
        const bool gamesOff = pointerPref("games_keys_off") != 0;
        const auto &g = gameKeys_;
        const bool canAdd = !g.last.empty() && std::find(g.apps.begin(), g.apps.end(), g.last) == g.apps.end();
        const float rowH = 52.f;
        const size_t rows = gamesOff ? g.apps.size() + g.detected.size() : 0;
        card({x, y, w, 4 * kSw + 3 + float(rows) * rowH + (rows ? 9 : 0)});
        toggle("games_keys_off", stillwater::i18n::tr("settings.keys.gamesOff", "Turn off in games"),
               stillwater::i18n::tr("settings.keys.gamesOff.desc", "Plain keys while a game has the focus: no sticky modifiers, no Shift double tap"),
               "sports_esports");
        divide();
        toggle("game_workspace", stillwater::i18n::tr("settings.keys.gameWorkspace", "Game workspace"),
               stillwater::i18n::tr("settings.keys.gameWorkspace.desc", "A game gets its own workspace, Super+-; in it only workspace keys work"),
               "videogame_asset");
        divide();
        toggle("float_containers", stillwater::i18n::tr("settings.keys.floatContainers", "Floating containers"),
               stillwater::i18n::tr("settings.keys.floatContainers.desc", "Floating apps like the scratchpad get their own icon on the bar, between running and minimized windows"),
               "picture_in_picture_alt");
        divide();
        toggle("float_on_top", stillwater::i18n::tr("settings.keys.floatOnTop", "Float always-on-top windows"),
               stillwater::i18n::tr("settings.keys.floatOnTop.desc", "Small X11 windows that stay on top, like a call's video, open in a container"),
               "vertical_align_top");
        if (rows) {
            divide();
            y += 4;
            const PillSpec del{.text = "", .icon = "close", .variant = PillVariant::Text, .compact = true, .zoomHover = true};
            for (const auto &app : g.apps) {
                listRow(ui_, "kbd/game/row/" + app, {x + 4, y, w - 8, rowH},
                        {.icon = "sports_esports", .text = app, .supportingText = "On your list", .trailingWidth = pillWidth(ui_, del) + 12, .flags = kNoHover});
                pillButton(ui_, "kbd/game/remove/" + app, x + w - 16 - pillWidth(ui_, del), y + rowH / 2 - 16, del);
                ui_.tip("kbd/game/remove/" + app, "Remove from the list");
                y += rowH;
            }
            for (const auto &[app, why] : g.detected) {
                listRow(ui_, "kbd/game/det/" + app, {x + 4, y, w - 8, rowH},
                        {.icon = "radar", .text = app, .supportingText = "Open now, taken for a game: " + why, .flags = kNoHover});
                y += rowH;
            }
            y += 4;
        }
        y += 8;
        if (gamesOff && canAdd) {
            const PillSpec add{.text = "Add " + g.last + " to the list", .icon = "add", .variant = PillVariant::Tonal, .zoomHover = true};
            pillButton(ui_, "kbd/game/add/" + g.last, x + w - pillWidth(ui_, add), y, add);
            y += 48;
        }
        y += 4;
    }

    // ── On-screen keyboard (the plugin's glue/osk_glue.cpp) ──
    {
        const float inner = w - 32;
        auto choice = [&](const char *key, const char *off, const char *on) {
            const bool v = pointerPref(key) != 0;
            return std::vector<std::pair<std::string, ChipSpec>>{{std::string(key) + "/0", {.text = off, .checkable = true, .selected = !v}},
                                                                 {std::string(key) + "/1", {.text = on, .checkable = true, .selected = v}}};
        };
        const bool floats = pointerPref("osk_float") != 0;
        const auto place = choice("osk_float", "At the edge", "Floating"), side = choice("osk_left", "Right", "Left"), end = choice("osk_top", "Bottom", "Top");
        const float placeH = 52 + chipRows(ui_, "", place, 0, 0, inner, false) + 8, sideH = 32 + chipRows(ui_, "", side, 0, 0, inner, false) + 8, endH = 32 + chipRows(ui_, "", end, 0, 0, inner, false) + 8;
        const int by = pointerPref("osk_auto");
        const std::vector<std::pair<std::string, ChipSpec>> comes{{"osk_auto/0", {.text = "Never", .checkable = true, .selected = by == 0}},
                                                                  {"osk_auto/1", {.text = "When touched", .checkable = true, .selected = by == 1}},
                                                                  {"osk_auto/2", {.text = "Touched or clicked", .checkable = true, .selected = by == 2}}};
        const float comesH = 52 + chipRows(ui_, "", comes, 0, 0, inner, false) + 8;
        constexpr float kSecretH = 62;
        section("screen_keyboard", "On-screen keyboard", x, y, w);
        card({x, y, w, comesH + 1 + placeH + (floats ? 0 : 2 + sideH + endH) + 1 + kSecretH + 8});
        label(ui_, "Opens with a text field", {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
        label(ui_, by == 0 ? "Only its shortcut opens it. The lock screen still has its own, as there is no shortcut there." : by == 1 ? "With a finger or a pen. It goes when you leave the field."
                           : "With the mouse too, to type without a keyboard.",
              {x + 16, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        chipRows(ui_, "kbd/osk/", comes, x + 16, y + 52, inner, true);
        y += comesH;
        fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        y += 1;
        label(ui_, "Placement", {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
        label(ui_, floats ? "Over the windows. Drag its top to move it, and the corner to resize it." : "On the screen's short edge. Windows make room for it.",
              {x + 16, y + 28, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        chipRows(ui_, "kbd/osk/", place, x + 16, y + 52, inner, true);
        y += placeH;
        if (!floats) {
            fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            y += 1;
            label(ui_, "Side of a wide screen", {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
            chipRows(ui_, "kbd/osk/", side, x + 16, y + 32, inner, true);
            y += sideH;
            fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
            y += 1;
            label(ui_, "End of an upright screen", {x + 16, y + 8, inner, 20}, type::titleSmall, P.colorOnSurface);
            chipRows(ui_, "kbd/osk/", end, x + 16, y + 32, inner, true);
            y += endH;
        }
        fill(ui_, {x + 16, y, w - 32, 1}, 0, fade(P.outlineVariant, 0.35f));
        y += 1;
        {
            const bool on = pointerPref("osk_secret") != 0;
            listRow(ui_, "kbd/sw/osk_secret", {x + 4, y + 4, w - 8, kSecretH},
                    {.icon = "password", .text = "Show pressed keys in password fields",
                     .supportingText = "The screen reader says them too. Someone watching could follow", .zoomHover = true, .trailingWidth = 64, .flags = kClick});
            toggleSwitch(ui_, "kbd/sw/osk_secret/sw", x + w - 16 - kSwitchW, y + 4 + (kSecretH - kSwitchH) / 2, on, true, false);
            y += kSecretH + 8;
        }
        label(ui_, "The bar's Keyboard shortcut opens it in any app. A right click or a long press on it places it.", {x + 4, y + 6, w - 8, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        y += 36;
    }

    // ── Shortcuts ──
    section("keys", "Shortcuts", x, y, w);
    if (shortcuts.empty()) {
        emptyCard("keys/none", "keyboard", "No shortcuts yet",
                  "A key combination for a media control, the lock screen, a screenshot or a command");
    } else {
        card({x, y, w, kRowH * float(shortcuts.size()) + 8});
        float ry = y + 4;
        for (size_t i : shortcuts) {
            const sc::Binding &b = shortcuts_[i];
            const sc::Action *a = sc::action(b.action);
            std::string sub = a ? a->group : "";
            if (builtinFor(b.mods, b.sym)) sub += " · replaces the built-in shortcut";
            bindingRow(i, ry, a ? a->icon : "keyboard", bindingTitle(b), sub);
            ry += kRowH;
        }
        y += kRowH * float(shortcuts.size()) + 8 + 12;
    }
    addButton("keys/add", "Add shortcut", "add");

    // ── Key remapping ──
    section("remap", "Key remapping", x, y, w);
    if (remaps.empty()) {
        emptyCard("keys/noRemap", "keyboard_alt", "No keys remapped",
                  "Make a key you don't use (F7, Insert, a top-row key) act as volume, play/pause or another media key");
    } else {
        card({x, y, w, kRowH * float(remaps.size()) + 8});
        float ry = y + 4;
        for (size_t i : remaps) {
            const sc::Binding &b = shortcuts_[i];
            const uint32_t target = uint32_t(std::strtoul(b.arg.c_str(), nullptr, 0));
            const sc::RemapTarget *t = sc::remapTarget(target);
            const std::string title = "Acts as " + (t ? std::string(t->title) : keyName(target));
            bindingRow(i, ry, t ? t->icon : "keyboard_alt", title, "The key's own meaning is gone while remapped");
            ry += kRowH;
        }
        y += kRowH * float(remaps.size()) + 8 + 12;
    }
    addButton("keys/addRemap", "Remap a key", "swap_horiz");

    // ── Built-in ──
    section("builtin", "Built-in shortcuts", x, y, w);
    const auto &bi = builtinShortcuts();
    card({x, y, w, 48.f * float(bi.size()) + 8});
    float ry = y + 4;
    for (const auto &b : bi) {
        const Box r{x + 4, ry, w - 8, 48};
        label(ui_, b.title, {r.x + 16, r.y, r.w * .55f - 16, r.h}, type::bodyMedium, P.colorOnSurface);
        std::vector<std::string> parts;
        // With sticky modifiers a tap holds Super; two taps open the launcher.
        std::string k = sticky && b.sym == XKB_KEY_Super_L && b.mods == 0 ? "Super (double tap)" : b.keys;
        for (size_t at; (at = k.find(" + ")) != std::string::npos; k.erase(0, at + 3)) parts.push_back(k.substr(0, at));
        parts.push_back(k);
        const float cw = capsWidth(ui_, parts);
        caps(ui_, parts, r.right() - 16 - cw, r.cy());
        ry += 48;
    }
    y += 48.f * float(bi.size()) + 8 + 8;
    label(ui_, "You can override any built-in shortcut by adding a shortcut of your own in Shortcuts above (for example, rebinding Emoji picker).", {x + 4, y, w - 8, 20}, type::bodySmall, P.colorOnSurfaceVariant);
    y += 36;
}

void App::keysOverlay() {
    if (!keySetter_.open) return;
    const auto &P = ui_.pal();
    KeySetter &s = keySetter_;
    const float W = float(wl_.width), H = float(wl_.height);

    const Ui::Group told(ui_, "keys/dialog", kit::Role::Dialog);
    const Box scrim{0, 0, W, H};
    const float a = ui_.ease("keys/overlay/scrim", 1.f, "standard", true);
    fill(ui_, scrim, 0, fade(P.scrim, (P.dark ? 0.65f : 0.40f) * a));
    ui_.hit("keys/dlg/scrim", scrim, 0, kClick | kNoHover);

    const float dw = std::min(584.f, W - 40.f), inner = dw - 48.f;

    // What step b offers.
    std::vector<std::pair<std::string, ChipSpec>> chips;
    if (s.remap) {
        for (const auto &t : sc::remapTargets())
            chips.push_back({sc::hex(t.sym), {.text = t.title, .icon = t.icon, .checkable = true, .selected = s.target == t.sym, .zoomHover = true}});
    } else if (s.group != "Command") {
        for (const auto &ac : sc::actions())
            if (s.group == ac.group)
                chips.push_back({ac.id, {.text = ac.title, .icon = ac.icon, .checkable = true, .selected = s.action == ac.id, .zoomHover = true}});
    }
    const float chipsH = chipRows(ui_, "", chips, 0, 0, inner, false);
    const bool command = !s.remap && s.group == "Command";

    float dh = 24 + 48 + 16;           // header
    dh += 84 + 28;                     // the keys and the line under them
    dh += 32;                          // "Action" / "Acts as"
    if (!s.remap) dh += 48;            // groups
    dh += command ? 48 + 24 : chipsH;  // the command field, or the chips
    dh += 16 + 56;                     // buttons
    dh = std::min(dh, H - 24.f);
    const float dx = (W - dw) / 2.f, dy = std::max(12.f, (H - dh) / 2.f);
    const Box dlg{dx, dy, dw, dh};
    floating(dlg, P.windowCard, a, 1.f);
    ui_.hit("keys/dlg/box", dlg, radiusLg, kClick | kNoHover);
    Ui::Scope clip(ui_, dlg);

    float ey = dy + 24;
    rect(ui_, {dx + 24, ey, 40, 40}, 20, P.secondaryContainer);
    glyph(ui_, s.remap ? "keyboard_alt" : "keyboard", dx + 44, ey + 20, 22, P.colorOnSecondaryContainer);
    const std::string title = s.remap ? (s.index >= 0 ? "Change remap" : "Remap a key") : (s.index >= 0 ? "Change shortcut" : "New shortcut");
    label(ui_, title, {dx + 76, ey - 2, inner - 52, 24}, type::titleMedium, P.colorOnSurface);
    label(ui_, s.remap ? "Press the key, then pick the key it should act as" : "Press the keys, then pick what they do",
          {dx + 76, ey + 22, inner - 52, 20}, type::bodySmall, P.colorOnSurfaceVariant);
    ey += 48 + 16;

    // ── a. the keys ──
    const Box keyBox{dx + 24, ey, inner, 76};
    const float pulse = s.listening ? .5f + .5f * std::sin(float(ui_.now() - s.listenStart) / 260.f) : 0.f;
    rect(ui_, keyBox, radiusMd, s.listening ? fade(P.primaryContainer, .35f + .25f * pulse) : P.surfaceContainer,
         s.listening ? 2.f : 1.f, s.listening ? P.primary : fade(P.outlineVariant, .8f));
    ui_.hit("keys/dlg/listen", keyBox, radiusMd);
    const auto parts = s.listening ? comboParts(s.held, 0) : comboParts(s.mods, s.sym);
    const float textR = keyBox.right() - 16;
    {
        const PillSpec rec{.text = s.listening ? "Stop" : (s.sym ? "Record again" : "Record"),
                           .icon = s.listening ? "stop" : "radio_button_checked", .variant = PillVariant::Tonal, .zoomHover = true};
        const float rw = pillWidth(ui_, rec);
        pillButton(ui_, "keys/dlg/listen", textR - rw, keyBox.cy() - 16, rec);
        const float room = keyBox.w - rw - 48;
        if (!parts.empty()) {
            const float cw = largeCapsWidth(ui_, parts);
            Ui::Scope capClip(ui_, {keyBox.x + 16, keyBox.y, room, keyBox.h});
            caps(ui_, parts, keyBox.x + 16 + std::max(0.f, (room - cw) / 2.f), keyBox.cy(), true);
            if (s.listening) label(ui_, "+ …", {keyBox.x + 16 + std::max(0.f, (room - cw) / 2.f) + cw + 8, keyBox.y, 40, keyBox.h}, type::titleMedium, P.primary);
        } else {
            label(ui_, s.listening ? (s.remap ? "Press the key to remap…" : "Press a key combination…") : "No keys yet",
                  {keyBox.x + 16, keyBox.y, room, keyBox.h}, type::titleMedium, s.listening ? P.primary : P.colorOnSurfaceVariant, Align::Center);
        }
    }
    if (s.listening) ui_.wake();  // the pulse
    ey += 84;

    // The line under the keys: listening help, or what the keys already do.
    std::string note;
    auto noteColor = P.colorOnSurfaceVariant;
    if (s.listening) {
        note = "Listening: every key comes here, media and power keys too. Esc stops.";
    } else if (s.sym) {
        const int clash = shortcutClash(s.mods, s.sym, s.index);
        if (clash >= 0) {
            note = "Already " + bindingTitle(shortcuts_[size_t(clash)]) + "; saving replaces it";
            noteColor = P.errorColor;
        } else if (const BuiltinShortcut *bi = builtinFor(s.mods, s.sym)) {
            note = "Takes the place of the built-in “" + std::string(bi->title) + "”";
            noteColor = P.tertiary;
        } else if (!s.remap && !s.mods && !sc::remapTarget(s.sym) && !(s.sym >= 0xffbe && s.sym <= 0xffe0)) {
            note = "A key without modifiers stops typing it in every app";
            noteColor = P.tertiary;
        }
    }
    label(ui_, note, {dx + 24, ey, inner, 20}, type::bodySmall, noteColor);
    ey += 28;

    // ── b. what they do ──
    label(ui_, s.remap ? "Acts as" : "Action", {dx + 24, ey, inner, 20}, type::labelLarge, P.colorOnSurfaceVariant);
    ey += 32;
    if (!s.remap) {
        std::vector<Segment> groups;
        for (const char *g : kGroups) groups.push_back({g, g, "", ""});
        segmented(ui_, "keys/dlg/group", dx + 24, ey, groups, s.group, true, 12.f);
        ey += 48;
    }
    if (command) {
        const Box b{dx + 24, ey, inner, 42};
        keyCmdBox_ = b;
        rect(ui_, b, radiusSm, P.surface, focus_ == 6 ? 2.f : 1.f, focus_ == 6 ? P.primary : P.outlineVariant);
        ui_.hit("keys/cmd", b, radiusSm);
        if (ui_.access()) ui_.describe("keys/cmd", b, accessOf(keyCmd_, "Command", focus_ == 6));
        const std::string full = keyCmd_.text.substr(0, keyCmd_.cursor) + (focus_ == 6 ? preedit_ : "") + keyCmd_.text.substr(keyCmd_.cursor);
        label(ui_, full.empty() ? "A command line, e.g. foot -e htop" : full, b.inset(14, 0), type::bodyMedium,
              full.empty() ? P.colorOnSurfaceVariant : P.colorOnSurface);
        if (focus_ == 6) {
            preedit(b.inset(14, 0), keyCmd_, false);
            if ((ui_.now() - keyCmd_.edited) / 500 % 2 == 0) {
                const float caret = std::min(b.right() - 14.f, b.x + 14.f + textWidth(ui_, keyCmd_.text.substr(0, keyCmd_.cursor), type::bodyMedium));
                fill(ui_, {caret, b.y + 11, 1.5f, 20}, 0, P.primary);
            }
        }
        label(ui_, "Runs through the shell, as the session's user", {dx + 24, ey + 48, inner, 18}, type::bodySmall, P.colorOnSurfaceVariant);
        ey += 48 + 24;
    } else {
        ey += chipRows(ui_, s.remap ? "keys/dlg/target/" : "keys/dlg/action/", chips, dx + 24, ey, inner, true);
    }

    // ── buttons ──
    const bool ready = !s.listening && !setterBinding(s, keyCmd_.text).action.empty();
    const PillSpec cancel{.text = "Cancel", .variant = PillVariant::Text, .zoomHover = true};
    const PillSpec save{.text = "Save", .icon = "check", .variant = PillVariant::Filled, .zoomHover = true, .enabled = ready};
    const float sw = pillWidth(ui_, save), cw = pillWidth(ui_, cancel);
    const float by = dy + dh - 24 - 32;
    pillButton(ui_, "keys/dlg/save", dx + dw - 24 - sw, by, save);
    pillButton(ui_, "keys/dlg/cancel", dx + dw - 24 - sw - 8 - cw, by, cancel);
}

}  // namespace settings
