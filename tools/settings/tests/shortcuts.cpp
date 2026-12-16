// shortcuts.conf (plugin util/shortcuts.hpp) and the capture lines (shortcut_keys.hpp).
#include "shortcut_keys.hpp"

#include <cassert>
#include <filesystem>
#include <unistd.h>

namespace sc = stillwater::shortcuts;
namespace fs = std::filesystem;

int main() {
    // Parse: mods, hex keysyms, arguments; bad lines skipped.
    const auto list = sc::parse(
        "# comment\n"
        "super+shift 0x73 screenshot\n"
        "- 0xffc4 remap 0x1008ff13\n"
        "ctrl+alt 0x74 exec foot -e htop  \n"
        "super 0x6c nonsense\n"       // unknown action
        "- 0xffc5 exec\n"             // exec without a command
        "- 0xffc6 remap zero\n"       // remap without a target
        "- notakey lock\n");
    assert(list.size() == 3);
    assert(list[0].mods == (sc::kSuper | sc::kShift) && list[0].sym == 0x73 && list[0].action == "screenshot");
    assert(list[1].mods == 0 && list[1].action == "remap" && list[1].arg == "0x1008ff13");
    assert(list[2].action == "exec" && list[2].arg == "foot -e htop");

    // Round trip.
    assert(sc::parse(sc::serialize(list)) == list);

    // Matching: Shift turns a into A; MS_MOD_MAIN (1 << 4) doesn't count.
    assert(sc::matches(list[0], 'S', sc::kSuper | sc::kShift | (1u << 4)));
    assert(!sc::matches(list[0], 's', sc::kSuper));
    assert(sc::matches(list[1], 0xffc4, 0));
    assert(!sc::matches(list[1], 0xffc4, sc::kCtrl));

    // Save and load through a file.
    const fs::path dir = fs::temp_directory_path() / ("settings-shortcuts-test-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    const std::string path = (dir / "shortcuts.conf").string();
    assert(sc::save(path, list));
    assert(sc::load(path) == list);
    fs::remove_all(dir);

    // Every remap target with a fallback names a real action.
    for (const auto &t : sc::remapTargets())
        if (t.fallback) assert(sc::action(t.fallback));

    // Capture lines.
    settings::CapturedKey k;
    assert(settings::parseCapturedKey("EVENT:CAPTURED_KEY 0x1008ff13 9", k) && k.pressed && k.sym == 0x1008ff13 && k.mods == 9);
    assert(settings::parseCapturedKey("EVENT:CAPTURED_KEY_UP 0xffeb 8", k) && !k.pressed && k.sym == 0xffeb);
    assert(!settings::parseCapturedKey("EVENT:INPUT mouse_speed=0", k));

    // Names.
    assert(settings::comboText(sc::kSuper | sc::kShift, 's') == "Super + Shift + S");
    assert(settings::keyName(0x1008ff13) == "Volume up");
    assert(settings::keyName(0xffc4) == "F7");
    assert(settings::builtinFor(sc::kSuper, 'Q'));
    assert(settings::builtinFor(0, 0x1008ff11));  // volume down: the volume keys
    assert(!settings::builtinFor(sc::kSuper, 'l'));
    return 0;
}
