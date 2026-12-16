#!/bin/bash
# myshell-settings in a headless session, read only, with screenshots:
#   scripts/headless-shell.sh -S -s true -n st -t 60 -- "$PWD/tools/settings/tests/headless.sh [SCALE] [PAGE]"
# Leaves in the run folder: open.png, search.png, cleared.png, scrolled.png,
# notice-*.png, end.png, settings.log, cpu.txt (ticks used over 5 s at rest).
set -u
R="$XDG_RUNTIME_DIR"
M="$MSC_BIN"
here="$(cd "$(dirname "$0")" && pwd)"
app="$here/../../../build/settings/myshell-settings"
scale="${1:-1}"
page="${2:-wifi}"
key() { $M msg testkey "$1" >/dev/null; sleep "${2:-0.15}"; }
hold() { $M msg testkey "$1" "$2" >/dev/null; }
if [ "$scale" != 1 ]; then python3 "$here/../../../scripts/probe/sock.py" 0.5 "SET_SCALE $scale" >/dev/null; sleep 1; fi
"$app" --read-only --debug --page "$page" > "$R/settings.log" 2>&1 &
pid=$!
sleep 4; grim "$R/open.png"
ticks() { awk '{print $14 + $15}' "/proc/$pid/stat"; }
a=$(ticks); sleep 5; b=$(ticks); echo "rest ticks over 5 s: $((b - a))" > "$R/cpu.txt"
# Typing with nothing focused goes to the search.
key 48; key 30; key 20 0.8; grim "$R/search.png"
key 108; key 108 0.6; grim "$R/search-down.png"
key 1 0.8; grim "$R/cleared.png"
# Back to the page, then a page down: content under the title bar.
key 109 0.8; grim "$R/scrolled.png"
key 109 0.8; grim "$R/scrolled-end.png"
# A debug notice: the bottom inset eases in, then out on close.
hold 29 press; hold 42 press; key 49; hold 42 release; hold 29 release
for i in 0 1 2; do grim "$R/notice-in-$i.png"; sleep 0.08; done
sleep 0.6; grim "$R/notice.png"
key 1 0.2
sleep 7; grim "$R/notice-gone.png"
a=$(ticks); sleep 3; b=$(ticks); echo "rest ticks over 3 s after notice: $((b - a))" >> "$R/cpu.txt"
grim "$R/end.png"
kill "$pid" 2>/dev/null
