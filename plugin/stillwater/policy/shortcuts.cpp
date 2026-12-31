// User shortcuts and key remaps (Settings > Input > Keyboard). The bindings
// live in shortcuts.conf (util/shortcuts.hpp has the format and the action
// list); Settings writes the file and sends RELOAD_SHORTCUTS. They are read
// at init and on that command.
//
// onKey runs them after the modal handlers (the critical overlay, the
// screenshot editor) and before everything else, so a binding can take a
// key the compositor would otherwise act on (a remapped F7). A remap
// presses its target key through onKey again: a media key reaches
// mediaKey (the shell's claim and OSD apply), the power key powerKey; a
// target nothing here takes (play/pause, mic mute) runs its fallback action.
//
// Capture (the Settings shortcut setter): CAPTURE_KEYS 1 on a connection
// sends it every key press as `EVENT:CAPTURED_KEY <keysym hex> <mods>` and
// every release as `EVENT:CAPTURED_KEY_UP ...`, and no binding, client or
// compositor handler sees them, media and power keys included, until
// CAPTURE_KEYS 0 or the connection closes. <mods> are MS_MOD_* bits.

#include "interface.hpp"
#include "util/config.hpp"

#include <cstdlib>

namespace stillwater::iface {

namespace sc = stillwater::shortcuts;

std::string canonicalPath(const std::string &p);  // cast_pick_glue.cpp
std::string besideCore(const std::string &name);     // cast_pick_glue.cpp

namespace {
// Settings, installed beside the core (MYSHELL_KEY_CAPTURE_EXE: another program, for test rigs):
// the only one that may read the keys it is not focused for.
bool isKeySetter(std::string exe) {
    constexpr std::string_view gone = " (deleted)";  // replaced by an update while it runs
    if (exe.size() > gone.size() && exe.compare(exe.size() - gone.size(), gone.size(), gone) == 0) exe.resize(exe.size() - gone.size());
    std::string ours;
    if (const char *e = std::getenv("MYSHELL_KEY_CAPTURE_EXE"); e && *e) {
        ours = canonicalPath(e);
    } else {
        ours = besideCore("stillwater-settings");
    }
    return !ours.empty() && !exe.empty() && canonicalPath(exe) == ours;
}
}  // namespace

void Interface::loadShortcuts() {
    // The person on screen's (their mirror once it has come; the compositor's own account has none).
    shortcuts_ = sc::load(accountConfigPath("shortcuts.conf"));
    ++shortcutsGen_;
    host.debug("shortcuts: " + std::to_string(shortcuts_.size()) + " bindings");
}

bool Interface::shortcutCommand(ms_handle conn, const std::string &cmd, std::istringstream &args) {
    if (cmd == "RELOAD_SHORTCUTS") {
        loadShortcuts();
        reply(conn, "EVENT:SHORTCUTS " + std::to_string(shortcuts_.size()));
        return true;
    }
    if (cmd == "CAPTURE_KEYS") {
        int on = 0;
        args >> on;
        const auto c = clients_.find(conn);
        if (on && c != clients_.end() && c->second.exeVerified && isKeySetter(c->second.exe)) keyCapture_ = conn;
        else if (keyCapture_ == conn) keyCapture_ = 0;
        reply(conn, std::string("EVENT:CAPTURE_KEYS ") + (keyCapture_ == conn ? "1" : "0"));
        return true;
    }
    return false;
}

bool Interface::captureKey(uint32_t sym, uint32_t mods) {
    if (!keyCapture_ || overlayHasKeys()) return false;  // what a card is typed is nobody else's
    if (!host.sendLine(keyCapture_, "EVENT:CAPTURED_KEY " + sc::hex(sym) + " " + std::to_string(mods))) {
        keyCapture_ = 0;  // gone: keys are the session's again
        return false;
    }
    return true;
}

bool Interface::captureKeyRelease(uint32_t sym, uint32_t mods) {
    if (!keyCapture_ || overlayHasKeys()) return false;
    host.sendLine(keyCapture_, "EVENT:CAPTURED_KEY_UP " + sc::hex(sym) + " " + std::to_string(mods));
    superTap_ = false;  // a Super pressed for the setter opens nothing
    return true;
}

bool Interface::userShortcut(uint32_t sym, uint32_t mods) {
    if (shortcuts_.empty() || sc::isModifierSym(sym)) return false;
    for (const sc::Binding &b : shortcuts_) {
        if (!sc::matches(b, sym, mods)) continue;
        superTap_ = false;  // Super's release after Super+something isn't a tap
        runShortcut(b);
        return true;
    }
    return false;
}

void Interface::runShortcut(const sc::Binding &b) {
    if (b.action == "exec") {
        spawnUser(b.arg);
        return;
    }
    if (b.action == "remap") {
        const uint32_t target = uint32_t(std::strtoul(b.arg.c_str(), nullptr, 0));
        if (!target || shortcutDepth_ > 1) return;
        ++shortcutDepth_;
        const bool taken = onKey(target, 0);
        --shortcutDepth_;
        if (taken) return;
        if (const sc::RemapTarget *t = sc::remapTarget(target); t && t->fallback) runShortcutAction(t->fallback);
        return;
    }
    runShortcutAction(b.action);
}

void Interface::runShortcutAction(const std::string &id) {
    const sc::Action *a = sc::action(id);
    if (!a) return;
    if (a->key) {
        if (shortcutDepth_ > 1) return;
        ++shortcutDepth_;
        onKey(a->key, 0);
        --shortcutDepth_;
        return;
    }
    auto media = [&](svc::Command::Kind kind, const char *playerctl) {
        if (uiService_ && !uiStatus_.media.active.empty()) {
            svc::Command c;
            c.kind = kind;
            c.target = uiStatus_.media.active;
            uiService_->send(c);
        } else {
            spawnUser(std::string("playerctl ") + playerctl);
        }
    };
    if (id == "play_pause") media(svc::Command::MediaPlayPause, "play-pause");
    else if (id == "next") media(svc::Command::MediaNext, "next");
    else if (id == "previous") media(svc::Command::MediaPrevious, "previous");
    else if (id == "stop") spawnUser("playerctl stop");
    else if (id == "mic_mute")
        host.spawn("wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle 2>/dev/null || pactl set-source-mute @DEFAULT_SOURCE@ toggle");
    else if (id == "lock") lockSession(0);
    else if (id == "lock_awake") lockSession(0, true);
    else if (id == "suspend") host.spawn("systemctl suspend");
    else if (id == "screenshot") {
        // The internal screenshot editor, opened straight on the whole screen (no menu).
        if (!shotEditor_) shotStart();
        shotCaptureScreen();
    }
    else if (id == "launcher") {
        if (fullscreenShown()) return;
        if (paletteFlag_ && skiaPalette_) paletteToggle();
        else broadcast("EVENT:TOGGLE_LAUNCHER");
    } else if (id == "control" || id == "notifications" || id == "shortcuts") {
        popoutByKey(id);
    } else if (id == "rotation") {
        rotationClick(shortcutKey(id));
    } else if (id == "rotation_auto") {
        rotationAutoToggle();
    } else if (id.rfind("rotate_", 0) == 0) {
        static constexpr const char *kSides[] = {"rotate_upright", "rotate_left_up", "rotate_upside_down", "rotate_right_up"};
        for (int i = 0; i < 4; ++i)
            if (id == kSides[i]) rotationTurn(i);
    } else if (id == "keyboard") {
        oskToggle();
    } else if (id == "emoji_picker") {
        oskEmojiToggle();
    } else if (id == "app_grid") {
        if (!fullscreenShown()) skiaToggleStart();
    } else if (id == "overview") {
        if (!fullscreenShown()) toggleOverview();
    } else if (id == "close_window") {
        if (const Window *w = world.focused()) closeWindow(w->id);
    } else if (const bool move = id.rfind("move_to_monitor_", 0) == 0; move || id.rfind("focus_monitor_", 0) == 0) {
        const std::string way = id.substr(id.rfind('_') + 1);
        const int dx = way == "left" ? -1 : way == "right" ? 1 : 0, dy = way == "up" ? -1 : way == "down" ? 1 : 0;
        if (move) moveToMonitor(dx, dy);
        else focusMonitor(dx, dy);
    } else if (id == "input_next") {
        langNext();
    } else {
        speechAct(id);
    }
}

}  // namespace stillwater::iface
