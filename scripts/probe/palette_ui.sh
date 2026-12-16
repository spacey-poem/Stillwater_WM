#!/bin/bash
# The palette's Skia popout in a headless session, fed by the stand-in shell
# (palette_feed.py --caps): opened by a Super tap, typed into through the
# plugin's key hook, a screenshot after each step (palette-<n>.png in the
# run's folder).
#   [LAYOUT=topbar] scripts/headless-shell.sh -s true -n palui -t 42 -- "$PWD/scripts/probe/palette_ui.sh"
here="$(cd "$(dirname "$0")/../.." && pwd)"
core="$here/target/release/myshell-core"
run="$XDG_RUNTIME_DIR"
n=0
shot() { sleep "${1:-0.6}"; n=$((n + 1)); grim "$run/palette-$n.png" 2>/dev/null; echo "shot $n: $2"; }
key() { "$core" msg key "$@" >/dev/null; }
tap() { key "$1" "${2:-0}"; key "$1" "${2:-0}" release; }
typ() {
    local s="$1" i c
    for ((i = 0; i < ${#s}; i++)); do
        c="${s:i:1}"
        tap "$(printf '0x%x' "'$c")"
    done
}
python3 "$here/scripts/probe/palette_feed.py" 36 --caps ${LAYOUT:+--$LAYOUT} >"$run/palette-feed.log" 2>&1 &
"$core" msg plugin skiabar on
sleep 3
"$core" msg plugin palette status | head -2
tap 0xffeb                       # Super: opens
shot 1.2 "open: Recent / empty"
typ "fi";            shot 0.5 "typed fi (match highlight)"
tap 0xff09;          shot 0.6 "Tab: the row's menu"
tap 0xff1b; tap 0xff1b
typ "stng"; tap 0x20; shot 0.5 "stng + Space: locked to Settings"
typ "dark"; tap 0x20; shot 0.6 "dark + Space: the values"
tap 0xff1b; tap 0xff1b; tap 0xff1b
typ "dwnl rep"; tap 0xff09; shot 0.6 "Downloads menu, detail row"
tap 0xff1b; tap 0xff1b; tap 0xff1b
typ "calc"; tap 0x20; typ "2^10*3.75"; shot 0.6 "calculator"
tap 0xff1b; tap 0xff1b; tap 0xff09; shot 0.6 "Tab on the empty box: categories"
tap 0xff1b
tap 0xffeb;          shot 1.0 "Super again: closed"
tap 0xffeb; sleep 0.8
typ "timr"; tap 0x20; typ "dark"; tap 0x20; shot 1.0 "timr ␣ dark ␣: the card, the box is its field"
typ "2h";            shot 0.6 "2h typed: Until …, for 2h"
typ "x";             shot 0.5 "2hx: can't read"
tap 0xff08; tap 0xff54; shot 0.5 "Down: hours and minutes"
typ "45m";           shot 0.5 "typing goes back to the box"
tap 0xff08; tap 0xff08; tap 0xff08; tap 0xff08; shot 0.5 "Backspace to empty"
tap 0xff08;          shot 0.6 "Backspace on empty: back to the list"
tap 0x20; tap 0xff09; shot 0.5 "Tab: the value flips back to what it is now (a no-op, Start greys)"
typ "on 90m"; shot 0.5 "on 90m: the value word picks On"
tap 0xff0d; shot 1.0 "⏎: started, closed"
"$core" msg plugin palette status | head -2
echo "--- the timers (myshell-settingsd's; none without it):"
"$core" msg plugin timers
"$core" msg plugin dark
"$core" msg plugin timers start autocorrect 0 +60
"$core" msg plugin autocorrect
echo "--- the stand-in shell heard:"
cat "$run/palette-feed.log"
