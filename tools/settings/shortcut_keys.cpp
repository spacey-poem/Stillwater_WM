#include "shortcut_keys.hpp"
#include "pointer_prefs.hpp"
#include "util/config.hpp"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

namespace settings {
namespace sc = stillwater::shortcuts;

bool KeyCapture::start() {
    if (fd_ >= 0) return true;
    fd_ = connectWm();
    if (fd_ < 0) return false;
    if (!sendLine(fd_, "CAPTURE_KEYS 1\n")) {
        stop();
        return false;
    }
    ::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK);
    buf_.clear();
    return true;
}

void KeyCapture::stop() {
    if (fd_ < 0) return;
    sendLine(fd_, "CAPTURE_KEYS 0\n");  // closing says it too; this is at once
    ::close(fd_);
    fd_ = -1;
    buf_.clear();
}

bool parseCapturedKey(const std::string &line, CapturedKey &out) {
    static const std::string kDown = "EVENT:CAPTURED_KEY ", kUp = "EVENT:CAPTURED_KEY_UP ";
    std::string rest;
    if (line.rfind(kUp, 0) == 0) out.pressed = false, rest = line.substr(kUp.size());
    else if (line.rfind(kDown, 0) == 0) out.pressed = true, rest = line.substr(kDown.size());
    else return false;
    char *end = nullptr;
    const unsigned long sym = std::strtoul(rest.c_str(), &end, 0);
    if (!end || end == rest.c_str() || !sym) return false;
    out.sym = uint32_t(sym);
    out.mods = uint32_t(std::strtoul(end, nullptr, 10));
    return true;
}

std::vector<CapturedKey> KeyCapture::take() {
    std::vector<CapturedKey> out;
    if (fd_ < 0) return out;
    char tmp[512];
    for (;;) {
        const ssize_t n = ::recv(fd_, tmp, sizeof tmp, 0);
        if (n > 0) {
            buf_.append(tmp, size_t(n));
            continue;
        }
        if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            ::close(fd_);
            fd_ = -1;
        }
        break;
    }
    for (size_t nl; (nl = buf_.find('\n')) != std::string::npos;) {
        CapturedKey k;
        if (parseCapturedKey(buf_.substr(0, nl), k)) out.push_back(k);
        buf_.erase(0, nl + 1);
    }
    if (fd_ < 0) buf_.clear();
    return out;
}

std::string shortcutsPath() { return stillwater::iface::configPath("shortcuts.conf"); }

std::vector<sc::Binding> loadShortcuts() { return sc::load(shortcutsPath()); }

bool saveShortcuts(const std::vector<sc::Binding> &list, bool &reached) {
    reached = false;
    if (!sc::save(shortcutsPath(), list)) return false;
    const int fd = connectWm();
    if (fd >= 0) {
        reached = sendLine(fd, "RELOAD_SHORTCUTS\n");
        ::close(fd);
    }
    return true;
}

uint32_t modBitOf(uint32_t sym) {
    switch (sym) {
    case XKB_KEY_Shift_L: case XKB_KEY_Shift_R: return sc::kShift;
    case XKB_KEY_Control_L: case XKB_KEY_Control_R: return sc::kCtrl;
    case XKB_KEY_Alt_L: case XKB_KEY_Alt_R: case XKB_KEY_Meta_L: case XKB_KEY_Meta_R: return sc::kAlt;
    case XKB_KEY_Super_L: case XKB_KEY_Super_R: case XKB_KEY_Hyper_L: case XKB_KEY_Hyper_R: return sc::kSuper;
    default: return 0;
    }
}

std::string keyName(uint32_t sym) {
    if (const sc::RemapTarget *t = sc::remapTarget(sym)) return t->title;
    switch (sym) {
    case XKB_KEY_Return: return "Enter";
    case XKB_KEY_KP_Enter: return "Keypad Enter";
    case XKB_KEY_space: return "Space";
    case XKB_KEY_Escape: return "Esc";
    case XKB_KEY_BackSpace: return "Backspace";
    case XKB_KEY_Delete: return "Delete";
    case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: return "Tab";
    case XKB_KEY_Prior: return "Page Up";
    case XKB_KEY_Next: return "Page Down";
    case XKB_KEY_Left: return "←";
    case XKB_KEY_Right: return "→";
    case XKB_KEY_Up: return "↑";
    case XKB_KEY_Down: return "↓";
    case XKB_KEY_Caps_Lock: return "Caps Lock";
    case XKB_KEY_Super_L: case XKB_KEY_Super_R: return "Super";
    case XKB_KEY_Control_L: case XKB_KEY_Control_R: return "Ctrl";
    case XKB_KEY_Alt_L: case XKB_KEY_Alt_R: return "Alt";
    case XKB_KEY_Shift_L: case XKB_KEY_Shift_R: return "Shift";
    case XKB_KEY_XF86Search: return "Search";
    case XKB_KEY_XF86Calculator: return "Calculator";
    case XKB_KEY_XF86Explorer: return "Files";
    case XKB_KEY_XF86HomePage: return "Home page";
    case XKB_KEY_XF86Mail: return "Mail";
    case XKB_KEY_XF86Tools: return "Tools";
    case XKB_KEY_XF86Favorites: return "Favourites";
    case XKB_KEY_XF86WLAN: return "Wi-Fi";
    case XKB_KEY_XF86TouchpadToggle: return "Touchpad toggle";
    case XKB_KEY_XF86Display: return "Display";
    default: break;
    }
    const uint32_t lower = sc::normalizeSym(sym);
    if (lower >= 'a' && lower <= 'z') return std::string(1, char(lower - 32));
    if (sym > 0x20 && sym < 0x7f) {
        // Punctuation: the character itself reads better than "bracketleft".
        return std::string(1, char(sym));
    }
    char name[64];
    if (xkb_keysym_get_name(sym, name, sizeof name) <= 0) return sc::hex(sym);
    std::string s = name;
    if (s.rfind("XF86", 0) == 0) s = s.substr(4);
    if (s.rfind("KP_", 0) == 0) s = "Keypad " + s.substr(3);
    return s;
}

std::vector<std::string> comboParts(uint32_t mods, uint32_t sym) {
    std::vector<std::string> p;
    if (mods & sc::kSuper) p.push_back("Super");
    if (mods & sc::kCtrl) p.push_back("Ctrl");
    if (mods & sc::kAlt) p.push_back("Alt");
    if (mods & sc::kShift) p.push_back("Shift");
    if (sym && !modBitOf(sym)) p.push_back(keyName(sym));
    return p;
}

std::string comboText(uint32_t mods, uint32_t sym) {
    std::string s;
    for (const auto &part : comboParts(mods, sym)) s += (s.empty() ? "" : " + ") + part;
    return s;
}

const std::vector<BuiltinShortcut> &builtinShortcuts() {
    using namespace sc;
    static const std::vector<BuiltinShortcut> table = {
        {0, XKB_KEY_Super_L, "Super (tap)", "Open the launcher"},
        {kSuper, XKB_KEY_Tab, "Super + Tab", "Open the app grid"},
        {kSuper, XKB_KEY_q, "Super + Q", "Close the window"},
        {kSuper, XKB_KEY_l, "Super + L", "Lock the screen"},
        {kSuper, XKB_KEY_a, "Super + A", "Open the Control menu"},
        {kSuper, XKB_KEY_n, "Super + N", "Open the notifications"},
        {kSuper, XKB_KEY_x, "Super + X", "Open the shortcuts"},
        {kSuper, XKB_KEY_period, "Super + .", "Open the emoji picker"},
        {kSuper | kCtrl | kAlt, XKB_KEY_Left, "Super + Ctrl + Alt + Arrows", "Go to the monitor that way"},
        {kSuper | kCtrl | kAlt | kShift, XKB_KEY_Left, "Super + Ctrl + Alt + Shift + Arrows", "Move the window to the monitor that way"},
        {kSuper | kCtrl | kShift, XKB_KEY_r, "Super + Ctrl + Shift + R", "Restart the shell and its services"},
        {kSuper | kShift, XKB_KEY_F5, "Super + Shift + F5", "Reload the compositor's interface layer"},
        {0, XKB_KEY_XF86AudioRaiseVolume, "Volume keys", "Volume up, down and mute, with the on-screen display"},
        {0, XKB_KEY_XF86MonBrightnessUp, "Brightness keys", "Screen and keyboard backlight"},
        {0, XKB_KEY_XF86ScreenSaver, "Lock (hold)", "Lock the screen"},
        {0, XKB_KEY_XF86PowerOff, "Power", "The power menu; a second press steps to shut down"},
        {0, XKB_KEY_XF86FullScreen, "Fullscreen", "Toggle the window's fullscreen"},
        {0, XKB_KEY_XF86LaunchA, "Overview", "Open the overview"},
    };
    return table;
}

const BuiltinShortcut *builtinFor(uint32_t mods, uint32_t sym) {
    sym = sc::normalizeSym(sym);
    mods &= sc::kModMask;
    for (const auto &b : builtinShortcuts()) {
        if (b.mods == mods && sc::normalizeSym(b.sym) == sym && !modBitOf(b.sym)) return &b;
    }
    // The other halves of the key pairs.
    static const uint32_t kPaired[][2] = {{XKB_KEY_XF86AudioLowerVolume, XKB_KEY_XF86AudioRaiseVolume},
                                          {XKB_KEY_XF86AudioMute, XKB_KEY_XF86AudioRaiseVolume},
                                          {XKB_KEY_XF86MonBrightnessDown, XKB_KEY_XF86MonBrightnessUp},
                                          {XKB_KEY_XF86KbdBrightnessUp, XKB_KEY_XF86MonBrightnessUp},
                                          {XKB_KEY_XF86KbdBrightnessDown, XKB_KEY_XF86MonBrightnessUp},
                                          {XKB_KEY_Right, XKB_KEY_Left},
                                          {XKB_KEY_Up, XKB_KEY_Left},
                                          {XKB_KEY_Down, XKB_KEY_Left},
                                          {XKB_KEY_ISO_Left_Tab, XKB_KEY_Tab}};
    for (const auto &pr : kPaired)
        if (pr[0] == sym) return builtinFor(mods, pr[1]);
    return nullptr;
}

}  // namespace settings
