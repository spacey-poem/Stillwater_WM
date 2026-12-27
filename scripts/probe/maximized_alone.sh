#!/usr/bin/env bash
# A maximized window has its workspace to itself, headless with two monitors: a window opened then goes to a workspace of its own,
# beside one that is a plain tile again, as ever; one maximized on the other monitor leaves the main one's bar where it is,
# one on the main monitor sends it away.   scripts/probe/maximized_alone.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
export MYSHELL_CORE_HEADLESS_EXTRA="${MYSHELL_CORE_HEADLESS_EXTRA:-1280x800}"
. "$here/scripts/probe/in_session.sh" maxalone 45 true "$@"
q() { "$core" msg plugin "$@"; }
sock() { python3 "$here/scripts/probe/sock.py" 0.2 "$@" >/dev/null 2>&1; sleep 1; }
newest() { "$core" msg windows | python3 -c 'import re,sys; print(max(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read()) or [0])))'; }
open() { PROBE_APP_ID=plain "$here/build/probe/window_probe" 300 >/dev/null 2>&1 & sleep 1.6; W=$(newest); }
# how many windows share W's workspace
with() { q windows | python3 -c '
import json,sys
for w in json.load(sys.stdin)["workspaces"]:
    ids=[x["id"] for x in w["windows"]]
    if int(sys.argv[1]) in ids: print(len(ids))' "$1"; }
is() { [ "$2" = "$3" ] && echo "PASS $1" || echo "FAIL $1: '$2', not '$3'"; }
# the main monitor (its bar is the side bar, on the right: same() looks at its lower half, clear of the clock)
bar() { "$core" msg pointer 640 300 >/dev/null; sleep 1.2; grim -o "$("$core" msg outputs | grep -oE 'headless-1|headless' | head -1)" "$XDG_RUNTIME_DIR/$1.png"; }
same() { python3 -I - "$XDG_RUNTIME_DIR/$1.png" "$XDG_RUNTIME_DIR/$2.png" <<'P'
import sys
from PIL import Image, ImageChops
a, b = (Image.open(f).convert("L") for f in sys.argv[1:])
w, h = a.size
d = ImageChops.difference(*(i.crop((w - 50, h // 2, w, h - 60)) for i in (a, b)))
print("same" if sum(d.histogram()[40:]) < 200 else "other")
P
}
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1.5
open; A=$W; open; B=$W
is "two windows share a workspace" "$(with $B)" 2
sock "MAXIMIZE_WINDOW $B"; is "one maximized has its own" "$(with $B)" 1
open; C=$W
is "a new window isn't put on it" "$(with $B)" 1; is "but on one of its own" "$(with $C)" 1
sock "UNMAXIMIZE_WINDOW $B"; sock "MAXIMIZE_WINDOW $C"; sock "UNMAXIMIZE_WINDOW $C"; open; D=$W
is "beside one that isn't maximized, as ever" "$(with $D)" 2
out=$(q outputs | sed -n 's/^extra \([0-9]*\) .*/\1/p' | head -1)
q outputs move "$D" "$out" >/dev/null; sleep 1
sock "ACTIVATE_WORKSPACE 0"; is "the main monitor shows the desktop" "$(q windows | grep -o '"active":[0-9]*')" '"active":0'; bar moved  # (home: where the core keeps the other monitors' windows)
sock "MAXIMIZE_WINDOW $D"; bar far
is "maximized on the other monitor: the bar stays" "$(same moved far)" same
sock "MAXIMIZE_WINDOW $C"; bar near
is "maximized on this one: it goes" "$(same moved near)" other
q outputs; echo finished
"$core" msg quit >/dev/null
