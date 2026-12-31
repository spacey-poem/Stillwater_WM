#!/usr/bin/env bash
# The on-screen keyboard (plugin glue/osk_glue.cpp, shell_ui/prompts/on_screen_keyboard.*, the core's osk.rs), headless, `msg touch` as the hands:
#   dock     the shortcut brings it up at the right edge: tiles, bar and full screen make room; at the left; put away, all back
#   upright  the monitor turned: at the bottom; and turned with it open
#   menu     the shortcut's menu, by a right click and by a finger held, on the bar and among the shortcuts: right, left, floating; upright: bottom, top
#   type     what an app hears: a tap, Shift once, twice, held, two thumbs, a held key, Fn, the mouse
#   german   another layout: its letters, AltGr
#   shell    into the launcher without closing it, into a card that asks something, captures show nothing of it, a reload
#   float    moved, resized, remembered, over the launcher while that is open
#   lock     locked with it open: the lock covers all of the screen, no finger types; there again after
#   settings the card in Settings > Keyboard
#   auto     it comes for a field an app says it has: touched, by a pen, clicked if so chosen; goes with it; a password's shows no key pressed
#   fields   the shell's own fields: the palette, a password's card
#   popouts  a plugin's popout: a field of the host's, one egui draws, a password's, a bar's own launcher (needs wasm-hello, egui-popout and tidebar built)
#   reader   with the screen reader on: a finger looks for a key and types it as it lifts; what is said, and isn't
#   lockkeys the lock's own keyboard: its field touched, by a pen, at the right, upright, typed on, a number pad for a PIN
#   lockplain the same without stillwater-lock-view: the plain screen, by the mouse, upright at the top
# Pictures and answers: /tmp/msc-osk-*/
#   [DARK=1] [SPLIT=1] [ONLY="dock upright menu type german shell float lock settings auto fields popouts reader lockkeys lockplain"] scripts/probe/osk.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    export MYSHELL_LOCK_BIN="$here/build/tools/lock/stillwater-lock" STILLWATER_LOCK_THEMES="$here/crates/lock-view/themes" STILLWATER_LOCK_TEST_PASSWORD=right
    export STILLWATER_LOCK_VIEW="$here/target/release/stillwater-lock-view"
    all=${ONLY:-dock upright menu type german shell float lock settings auto fields popouts reader lockkeys lockplain}
    for s in $all; do
        rm -rf "/tmp/msc-osk-$s"
        [ "$s" = german ] && export XKB_DEFAULT_LAYOUT=de || unset XKB_DEFAULT_LAYOUT
        pin= said= view=$STILLWATER_LOCK_VIEW; [ "$s" = lockplain ] && view=/nowhere; [ "$s" = lockkeys ] && pin=/tmp/msc-osk-pin.sock; [ "$s" = reader ] && said=unix_socket:/tmp/msc-osk-said.sock
        env OSK_PART=$s STILLWATER_LOCK_VIEW=$view ${pin:+MYSHELL_USER_SWITCH_SOCKET=$pin} ${said:+SPEECHD_ADDRESS=$said} STILLWATER_SPEECH_DIR="$here/build/tools/speech" MYSHELL_CORE_HEADLESS_SHOTS="/tmp/msc-osk-$s/shots" "$here/scripts/headless-shell.sh" -s true -n "osk-$s" -t 75 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
        [ "$(jobs -r | wc -l)" -lt 3 ] || wait -n
    done
    wait
    bad=0
    for s in $all; do
        out="/tmp/msc-osk-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
[ -z "${DARK:-}" ] || "$MSC_BIN" msg plugin dark on >/dev/null
mkdir -p "$(dirname "$HOME")/shots"
export PYTHONDONTWRITEBYTECODE=1
python3 "$here/scripts/probe/osk.py" "$OSK_PART" "$here" "$(dirname "$HOME")" && echo finished
"$MSC_BIN" msg quit
