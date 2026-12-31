#include "util/shortcuts.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace stillwater::shortcuts {

const std::vector<Action> &actions() {
    static const std::vector<Action> table = {
        {"volume_up", "Volume up", "volume_up", "Media", 0x1008ff13},
        {"volume_down", "Volume down", "volume_down", "Media", 0x1008ff11},
        {"volume_mute", "Mute sound", "volume_off", "Media", 0x1008ff12},
        {"mic_mute", "Mute microphone", "mic_off", "Media", 0},
        {"play_pause", "Play / pause", "play_pause", "Media", 0},
        {"next", "Next track", "skip_next", "Media", 0},
        {"previous", "Previous track", "skip_previous", "Media", 0},
        {"stop", "Stop playback", "stop", "Media", 0},
        {"brightness_up", "Screen brightness up", "brightness_high", "Media", 0x1008ff02},
        {"brightness_down", "Screen brightness down", "brightness_low", "Media", 0x1008ff03},
        {"kbd_backlight_up", "Keyboard backlight up", "keyboard", "Media", 0x1008ff05},
        {"kbd_backlight_down", "Keyboard backlight down", "keyboard", "Media", 0x1008ff06},
        {"lock", "Lock the screen", "lock", "System", 0},
        {"lock_awake", "Lock and stay awake", "coffee", "System", 0},
        {"power_menu", "Power menu", "power_settings_new", "System", 0x1008ff2a},
        {"suspend", "Suspend", "bedtime", "System", 0},
        {"screenshot", "Take a screenshot", "screenshot_monitor", "System", 0},
        {"input_next", "Switch input language", "translate", "System", 0},
        {"reader_toggle", "Screen reader on or off", "record_voice_over", "Speech", 0},
        {"read_window", "Read the window aloud, or stop", "volume_up", "Speech", 0},
        {"dictate", "Dictate, or stop", "mic", "Speech", 0},
        {"launcher", "Open the launcher", "search", "Shell", 0},
        {"app_grid", "Open the app grid", "apps", "Shell", 0},
        {"control", "Open the Control menu", "tune", "Shell", 0},
        {"notifications", "Open the notifications", "notifications", "Shell", 0},
        {"shortcuts", "Open the shortcuts", "apps", "Shell", 0},
        {"keyboard", "On-screen keyboard", "keyboard", "Shell", 0},
        {"emoji_picker", "Emoji picker", "mood", "Shell", 0},
        {"rotation", "Lock or unlock rotation", "screen_lock_rotation", "Screen", 0},
        {"rotation_auto", "Auto-rotate on or off", "screen_rotation", "Screen", 0},
        {"rotate_upright", "Turn the screen upright", "arrow_upward", "Screen", 0},
        {"rotate_left_up", "Turn the screen left side up", "arrow_back", "Screen", 0},
        {"rotate_upside_down", "Turn the screen upside down", "arrow_downward", "Screen", 0},
        {"rotate_right_up", "Turn the screen right side up", "arrow_forward", "Screen", 0},
        {"overview", "Overview", "grid_view", "Shell", 0},
        {"fullscreen", "Toggle fullscreen", "fullscreen", "Shell", 0x1008ffb8},
        {"close_window", "Close the window", "close", "Shell", 0},
        {"focus_monitor_left", "Go to the monitor on the left", "monitor", "Monitors", 0},
        {"focus_monitor_right", "Go to the monitor on the right", "monitor", "Monitors", 0},
        {"focus_monitor_up", "Go to the monitor above", "monitor", "Monitors", 0},
        {"focus_monitor_down", "Go to the monitor below", "monitor", "Monitors", 0},
        {"move_to_monitor_left", "Move the window to the monitor on the left", "monitor", "Monitors", 0},
        {"move_to_monitor_right", "Move the window to the monitor on the right", "monitor", "Monitors", 0},
        {"move_to_monitor_up", "Move the window to the monitor above", "monitor", "Monitors", 0},
        {"move_to_monitor_down", "Move the window to the monitor below", "monitor", "Monitors", 0},
        {"exec", "Run a command", "terminal", "Command", 0},
        {"remap", "Act as another key", "keyboard_alt", "Remap", 0},
    };
    return table;
}

const Action *action(std::string_view id) {
    for (const Action &a : actions())
        if (id == a.id) return &a;
    return nullptr;
}

const std::vector<RemapTarget> &remapTargets() {
    static const std::vector<RemapTarget> table = {
        {0x1008ff13, "Volume up", "volume_up", nullptr},
        {0x1008ff11, "Volume down", "volume_down", nullptr},
        {0x1008ff12, "Mute", "volume_off", nullptr},
        {0x1008ffb2, "Microphone mute", "mic_off", "mic_mute"},
        {0x1008ff14, "Play / pause", "play_pause", "play_pause"},
        {0x1008ff17, "Next track", "skip_next", "next"},
        {0x1008ff16, "Previous track", "skip_previous", "previous"},
        {0x1008ff15, "Stop", "stop", "stop"},
        {0x1008ff02, "Brightness up", "brightness_high", nullptr},
        {0x1008ff03, "Brightness down", "brightness_low", nullptr},
        {0x1008ff05, "Keyboard light up", "keyboard", nullptr},
        {0x1008ff06, "Keyboard light down", "keyboard", nullptr},
        {0x1008ff2d, "Lock", "lock", "lock"},
        {0x1008ff2a, "Power", "power_settings_new", nullptr},
        {0x1008ff2f, "Sleep", "bedtime", "suspend"},
        {0xff61, "Print screen", "screenshot_monitor", "screenshot"},
        {0x1008ffb8, "Fullscreen", "fullscreen", nullptr},
        {0x1008ff4a, "Overview", "grid_view", nullptr},
    };
    return table;
}

const RemapTarget *remapTarget(uint32_t sym) {
    for (const RemapTarget &t : remapTargets())
        if (t.sym == sym) return &t;
    return nullptr;
}

uint32_t normalizeSym(uint32_t sym) { return sym >= 'A' && sym <= 'Z' ? sym + 32 : sym; }

bool isModifierSym(uint32_t sym) {
    // Shift_L .. Hyper_R, ISO_Level3_Shift, ISO_Level5_Shift, Mode_switch, Num_Lock
    return (sym >= 0xffe1 && sym <= 0xffee) || sym == 0xfe03 || sym == 0xfe11 || sym == 0xff7e || sym == 0xff7f;
}

bool matches(const Binding &b, uint32_t sym, uint32_t mods) {
    return b.sym && normalizeSym(b.sym) == normalizeSym(sym) && (b.mods & kModMask) == (mods & kModMask);
}

std::string modsText(uint32_t mods) {
    std::string s;
    auto add = [&](uint32_t bit, const char *name) {
        if (!(mods & bit)) return;
        if (!s.empty()) s += '+';
        s += name;
    };
    add(kSuper, "super");
    add(kCtrl, "ctrl");
    add(kAlt, "alt");
    add(kShift, "shift");
    return s.empty() ? "-" : s;
}

uint32_t parseMods(std::string_view text) {
    uint32_t m = 0;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('+', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view w = text.substr(start, end - start);
        if (w == "shift") m |= kShift;
        else if (w == "ctrl" || w == "control") m |= kCtrl;
        else if (w == "alt") m |= kAlt;
        else if (w == "super" || w == "logo" || w == "meta") m |= kSuper;
        start = end + 1;
    }
    return m;
}

std::string hex(uint32_t sym) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%x", sym);
    return b;
}

std::vector<Binding> parse(std::string_view text) {
    std::vector<Binding> out;
    std::istringstream in{std::string(text)};
    for (std::string line; std::getline(in, line);) {
        std::istringstream f(line);
        std::string mods, sym, act;
        if (!(f >> mods >> sym >> act) || mods[0] == '#') continue;
        char *end = nullptr;
        const unsigned long v = std::strtoul(sym.c_str(), &end, 0);
        if (!end || *end || !v || v > 0xffffffffUL || !action(act)) continue;
        Binding b{parseMods(mods), uint32_t(v), act, {}};
        std::getline(f >> std::ws, b.arg);
        while (!b.arg.empty() && (b.arg.back() == '\r' || b.arg.back() == ' ')) b.arg.pop_back();
        if ((act == "exec" || act == "remap") && b.arg.empty()) continue;
        if (act == "remap" && !std::strtoul(b.arg.c_str(), nullptr, 0)) continue;
        out.push_back(std::move(b));
    }
    return out;
}

std::string serialize(const std::vector<Binding> &list) {
    std::string s = "# MyShell shortcuts: <mods> <keysym> <action> [argument]. Edited by Settings > Keyboard.\n";
    for (const Binding &b : list) {
        s += modsText(b.mods) + " " + hex(b.sym) + " " + b.action;
        if (!b.arg.empty()) {
            std::string arg = b.arg;
            for (char &c : arg)
                if (c == '\n' || c == '\r') c = ' ';
            s += " " + arg;
        }
        s += "\n";
    }
    return s;
}

std::vector<Binding> load(const std::string &path) {
    std::ifstream in(path);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return parse(ss.str());
}

bool save(const std::string &path, const std::vector<Binding> &list) {
    if (path.empty()) return false;
    const std::string tmp = path + ".tmp." + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << serialize(list);
        if (!out.flush()) {
            ::unlink(tmp.c_str());
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

}  // namespace stillwater::shortcuts
