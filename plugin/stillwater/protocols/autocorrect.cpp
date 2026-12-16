// zmyshell_autocorrect_v1 (protocols/myshell-autocorrect-v1.xml, the
// original's input_method.cpp part): myshell-autocorrect shows its choices
// without grabbing the keyboard; while `count` of them are on screen,
// Alt+1..count become pick(index) and Escape becomes dismiss() instead of
// reaching the focused app. A non-zero count pins the client's popout at
// the text cursor as it is now (it's about the word just typed), 0 lets
// it follow the cursor again (input_popup_pin).
//
// While choices are on screen the Alt press itself is held back (key_hold):
// an app that saw Alt go down and up around a pick would open its menu bar
// and take focus from the text field. A pick drops it; any other key
// delivers it first, as a real Alt shortcut; Alt let go alone is delivered
// whole (a tap still opens the menu bar).
//
// v3: set_undo(1) says Backspace would undo the client's last correction;
// the next plain Backspace becomes undo() instead (the original reverted it
// in the compositor; here the client puts the word back itself). Any other
// key press disarms it: typing moved on.
//
// v4: step_back(n) taps Left n times to the focused app (host.keyTap,
// modifiers let go meanwhile): the client's auto-closed brackets are
// committed after the cursor's place, and this puts the cursor back in
// front of them.

#include "interface.hpp"
#include "util/machine_config.hpp"

#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace stillwater::iface {

namespace {
enum : uint32_t { kDestroy = 0, kSetChoices, kSetUndo, kStepBack };
enum : uint32_t { kEventPick = 0, kEventDismiss, kEventUndo };
constexpr uint32_t kKey1 = 0x31, kKey9 = 0x39, kEscape = 0xff1b, kBackSpace = 0xff08;
constexpr uint32_t kAltL = 0xffe9, kAltR = 0xffea, kLeft = 0xff51;

bool isAltKey(uint32_t sym) { return sym == kAltL || sym == kAltR; }
// Shift_L .. Hyper_R: pressing one alone doesn't move typing on.
bool isModifierKey(uint32_t sym) { return sym >= 0xffe1 && sym <= 0xffee; }
}  // namespace

void Interface::autocorrectRequest(ms_handle obj, uint32_t opcode, const Args &a) {
    if (opcode == kStepBack) {
        // The daemon put a closing bracket in front of the cursor (commit
        // first, so the app has it before these taps): step back over it.
        if (a.u(0)) host.keyTap(kLeft, std::min<uint32_t>(a.u(0), 64));
        return;
    }
    if (opcode == kSetUndo) {
        undoArmed_[obj] = a.u(0) != 0;
        return;
    }
    if (opcode != kSetChoices) return;
    choices_[obj] = std::min<uint32_t>(a.u(0), 9);
    host.inputPopupPin(choices_[obj] > 0);
}

// Before the app sees the key: the popout's picks while choices are up,
// and Backspace right after a correction.
bool Interface::autocorrectKey(uint32_t sym, uint32_t mods) {
    if (sym == kBackSpace) {
        if (!(mods & (MS_MOD_ALT | MS_MOD_CTRL | MS_MOD_LOGO))) {
            for (auto &[obj, armed] : undoArmed_) {
                if (!armed) continue;
                armed = false;
                host.send(obj, kEventUndo, {});
                return true;
            }
        }
    } else if (!isModifierKey(sym)) {
        for (auto &[obj, armed] : undoArmed_) armed = false;
    }

    ms_handle picks = 0;
    uint32_t count = 0;
    for (auto &[obj, n] : choices_) {
        if (n) {
            picks = obj;
            count = n;
            break;
        }
    }
    const bool digit = sym >= kKey1 && sym <= kKey9 && sym - kKey1 < count;
    const uint32_t others = MS_MOD_CTRL | MS_MOD_LOGO | MS_MOD_SHIFT;

    if (heldAlt_) {
        heldAlt_ = false;
        if (picks && digit && !(mods & others)) {
            host.keyHoldEnd(false);  // the app never sees this Alt at all
            host.send(picks, kEventPick, {arg::u(sym - kKey1)});
            return true;
        }
        host.keyHoldEnd(true);  // a real Alt shortcut: Alt first, then this
    }
    if (!picks) return false;

    if (isAltKey(sym) && !(mods & others) && host.keyHold()) {
        heldAlt_ = true;
        return true;
    }
    if (sym == kEscape && !(mods & (MS_MOD_ALT | MS_MOD_CTRL | MS_MOD_LOGO))) {
        if (objectVersion_[picks] >= 2) {
            host.send(picks, kEventDismiss, {});
            choices_[picks] = 0;  // until the popout says otherwise
            host.inputPopupPin(false);
            return true;
        }
        return false;
    }
    // Alt already down when the choices came up (so not held back).
    if ((mods & MS_MOD_ALT) && digit && !(mods & others)) {
        host.send(picks, kEventPick, {arg::u(sym - kKey1)});
        return true;
    }
    return false;
}

// The held Alt let go before anything else: the core delivered it whole.
void Interface::autocorrectKeyRelease(uint32_t sym) {
    if (heldAlt_ && isAltKey(sym)) heldAlt_ = false;
}

// The on/off state is the shell's (ime/inputmanager.cpp): the key
// MYSHELL_AUTOCORRECT_ENABLED in input.conf, which the shell watches and
// answers by starting or stopping the myshell-autocorrect daemon. The
// plugin sets it by writing that file, so both sides stay one state (a
// stopped daemon has no protocol object to tell anyway).
namespace {
std::string inputConfPath() {
    const char *o = std::getenv("MYSHELL_INPUT_CONF");
    if (o && *o) return o;
    if (std::string m = stillwater::machinePath("input.conf"); !m.empty()) return m;  // phase 6
    const char *h = std::getenv("HOME");
    return std::string(h ? h : "") + "/.config/myshell/input.conf";
}
constexpr const char kKey[] = "MYSHELL_AUTOCORRECT_ENABLED";
constexpr const char kSentenceGesturesKey[] = "MYSHELL_SENTENCE_GESTURES_ENABLED";
}  // namespace

std::string Interface::autocorrectMsg(std::string_view args) {
    const std::string path = inputConfPath();
    auto read = [&] {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);)
            if (line.rfind(std::string(kKey) + "=", 0) == 0) return line.substr(sizeof(kKey)) != "0";
        return true;  // the shell's default: on
    };
    bool on = read();
    if (args == "on") on = true;
    else if (args == "off") on = false;
    else if (args == "toggle") on = !on;
    else if (!args.empty()) return "usage: autocorrect [on|off|toggle]";
    if (!args.empty() && on != read()) {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::create_directories(fs::path(path).parent_path(), ec);
        std::vector<std::string> lines;
        bool found = false;
        if (std::ifstream in(path); in) {
            for (std::string line; std::getline(in, line);) {
                if (line.rfind(std::string(kKey) + "=", 0) == 0) {
                    line = std::string(kKey) + "=" + (on ? "1" : "0");
                    found = true;
                }
                lines.push_back(std::move(line));
            }
        }
        if (!found) {
            if (lines.empty()) lines.push_back("# MyShell input settings.");
            lines.push_back(std::string(kKey) + "=" + (on ? "1" : "0"));
        }
        const std::string tmp = path + ".tmp";
        {
            std::ofstream out(tmp, std::ios::trunc);
            for (const auto &l : lines) out << l << "\n";
        }
        fs::rename(tmp, path, ec);
        if (ec) return "cannot write " + path;
    }
    return on ? "on" : "off";
}

// The daemon follows the key with no shell to do it (InputManager::startDaemon / stopDaemon): each
// second the file's mtime is looked at (with the look's tick); a change to the key starts
// myshell-autocorrect (unless one runs) or stops it. myshell-autostart.sh started it at login if on.
void Interface::autocorrectWatch() {
    struct stat st{};
    const std::string path = inputConfPath();
    const int64_t m = ::stat(path.c_str(), &st) == 0 ? int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec : -1;
    if (m == autocorrectConfStamp_) return;
    const bool first = autocorrectConfStamp_ == -2;
    autocorrectConfStamp_ = m;

    bool gesturesOn = false;
    {
        std::ifstream in(path);
        const std::string prefix = std::string(kSentenceGesturesKey) + "=";
        for (std::string line; std::getline(in, line);) {
            if (line.rfind(prefix, 0) == 0) gesturesOn = line.substr(prefix.size()) != "0";
        }
    }
    const std::string gesturesVal = gesturesOn ? "1" : "0";
    if (settings_.input["MYSHELL_SENTENCE_GESTURES_ENABLED"] != gesturesVal) {
        settings_.input["MYSHELL_SENTENCE_GESTURES_ENABLED"] = gesturesVal;
        if (!first) pushInput();
    }

    const bool on = autocorrectMsg({}) == "on";
    const bool wasRun = langShouldRunAutocorrect();
    if (first || on == autocorrectOn_) {
        autocorrectOn_ = on;
        return;
    }
    autocorrectOn_ = on;
    const bool wantRun = langShouldRunAutocorrect();
    if (wantRun != wasRun) langSyncAutocorrectProcess(wantRun);
}

}  // namespace stillwater::iface
