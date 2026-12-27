#!/usr/bin/env bash
# Where things are on Tidebar (packages/tidebar), headless: PASS/FAIL lines and screenshots in /tmp/msc-tideplace-*/.
#   order  the built-in top bar's: idle pins, each workspace (an open pin in its own), minimized; the numbered
#          workspaces' numbers, an empty one's too; a minimized window lands on its own icon, not its app's other one
#   hide   away over a maximized window, back at the edge and gone again by itself, there while something is open
#          from it, away for good over a full-screen one, back after it; and after a reload
#   scripts/probe/plugin_tidebar_place.sh [PLUGIN.so]        DARK=1: the dark theme; ONLY=order|hide
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.example.tidebar/shell.wasm" ] || { echo "no $pkgs/dev.example.tidebar (packages/tidebar/build.sh)" >&2; exit 1; }
[ -x "$root/build/probe/window_probe" ] || "$root/scripts/probe/build.sh" >/dev/null
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/config/MyShell"
printf '[Dock]\npinnedApps=probe.idle, probe.pinned\n' >"$seed/config/MyShell/TelemetryService.conf"
# The helpers are the popouts probe's.
sed -n "/common.sh\" <<'EOS'/,/^EOS/p" "$root/scripts/probe/plugin_tidebar_popouts.sh" | sed '1d;$d' >"$seed/common.sh"
cat >>"$seed/common.sh" <<EOS
win() { PROBE_APP_ID=\$1 PROBE_TITLE="\$2" $root/build/probe/window_probe 100 >>\$run/probe.log 2>&1 & sleep 0.6; }
EOS
cat >>"$seed/common.sh" <<'EOS'
state() { q pkg run dev.example.tidebar/state; }
# The apps as they lie on the bar: name(m minimized), and the capsules.
apps() { state | grep '^SlotKind::App' | python3 -I -c '
import re, sys
rows = []
for l in sys.stdin:
    m = re.match(r"\S+ (-?\d+),\S+ ([a-z]*) .*app=(\S*) ", l)
    rows.append((int(m[1]), "home" if not m[3] and "p" not in m[2] else m[3].replace("probe.", "") + ("(m)" if "m" in m[2] else "" if "r" in m[2] else "(idle)")))
print(*[r[1] for r in sorted(rows)])'; }
caps() { state | grep -oE 'capsules=[^ ]*' | cut -d= -f2; }
numbers() { caps | tr ',' '\n' | sed -E 's/.*#//' | paste -sd' '; }
ids() { q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2; }
ask() { python3 -I -c 'import os, socket, sys; s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall((" ".join(sys.argv[1:]) + "\n").encode()); s.settimeout(0.1)
try: s.recv(4096)
except TimeoutError: pass' "$@"; }
# Whether the bar is on the screen: its band against what is above it (the window goes on under it when away).
bar() { shot now; python3 -I - $run/now.png <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert('L'); w, h = im.size
def lively(y0, y1): d = im.crop((0, y0, 400, y1)).getextrema(); return d[1] - d[0]  # (not where the pointer is)
print('out' if lively(h - 50, h - 6) > lively(h - 130, h - 86) + 30 else 'away')
PY
}
EOS

cat >"$seed/order.sh" <<'EOS'
start; move 640 300
win probe.a "First"; win probe.pinned "The pinned one, open"; sleep 1
echo "$(apps) | $(caps)"
has "idle pins first, then home, the open pin among its workspace's" '^idle\(idle\) home a pinned$' "$(apps)"
ask SHOW_FIXED_WORKSPACE 3; sleep 1.5
has "an empty numbered workspace shows its number" '(^| )3\*( |$)' "$(numbers)"; shot empty
win probe.c "On three"; ask SHOW_FIXED_WORKSPACE 5; sleep 0.8; win probe.a "First, again"; win probe.a "And again"; sleep 1.2
echo "$(apps) | $(caps)"
has "the workspaces in the strip's order" '^idle\(idle\) .*c a a|^idle\(idle\) c a a a pinned' "$(apps)"
has "their numbers, the one on screen marked" '3 5\*' "$(numbers)"; shot numbers
set -- $(ids | sort -n); last=${!#}; prev=${@: -2:1}
ask MINIMIZE_WINDOW $prev; sleep 1.6; move 640 300; sleep 0.5
has "minimized goes last" ' a\(m\)$' "$(apps)"
near() { read -r x y w h < <(q skiabar target min:$2); l=$(grep -oE "window $2 $3 the bar at [0-9]+,[0-9]+" $run/core.log | tail -1 | grep -oE '[0-9]+,[0-9]+$'); echo "landed $l, icon at $((x + w / 2)),$((y + h / 2))"; dx=$((${l%,*} - x - w / 2)); dy=$((${l#*,} - y - h / 2)); [ ${dx#-} -le 3 ] && [ ${dy#-} -le 4 ] && echo "PASS $1" || echo "FAIL $1"; }
near "it lands on its own icon" $prev into
ask MINIMIZE_WINDOW $last; sleep 1.6; near "the focused one, with a title beside its icon, too" $last into
has "both are last" ' a\(m\) a\(m\)$' "$(apps)"; shot minimized
ask RESTORE_WINDOW $prev; sleep 1.5
has "restored, back in its workspace" ' a\(m\)$' "$(apps)"; has "and only one is left there" '^1$' "$(apps | grep -o '(m)' | wc -l)"
echo "$(apps) | $(caps)"; shot after
EOS

cat >"$seed/hide.sh" <<'EOS'
start; move 640 300
win probe.a "First"; win probe.b "Second"; sleep 0.8
w=$(ids | sort -n | tail -1)
has "there over tiled windows" '^out$' "$(bar)"
ask MAXIMIZE_WINDOW $w; sleep 1.5
has "away over a maximized one" '^away$' "$(bar)"; cp $run/now.png $run/maximized.png
move 640 760; sleep 0.8; has "the pointer where the bar was: still away" '^away$' "$(bar)"
move 640 799; sleep 0.8; has "at the edge: back" '^out$' "$(bar)"; cp $run/now.png $run/revealed.png
move 640 770; sleep 0.9; has "and stays under the pointer" '^out$' "$(bar)"
has "it is hovered" '.' "$(state | grep -cE '^SlotKind::[A-Za-z]+#[0-9]+ [^ ]+ [a-z]*h')"
move 640 300; sleep 1.2; has "gone by itself once the pointer has left and rests" '^away$' "$(bar)"
move 640 799; sleep 0.6; open start; move 640 300; sleep 1.2
has "there while the launcher is open" 'Start#.*o icon' "$(state)"; shot launcher
"$MSC_BIN" msg key 0xff1b; sleep 1.6; has "and away after it" '^away$' "$(bar)"
q reload >/dev/null; for i in $(seq 20); do state 2>/dev/null | grep -q 'draws=true' && break; sleep 0.4; done; sleep 1.2
has "a reload: still away" '^away$' "$(bar)"
ask UNMAXIMIZE_WINDOW $w; sleep 1.3; has "back once it isn't maximized" '^out$' "$(bar)"
full() { "$MSC_BIN" msg key 0x1008ffb8 >/dev/null; sleep 1.3; }  # the keyboard's full-screen key
full
has "away over a full-screen one" '^away$' "$(bar)"
move 640 799; sleep 0.8; has "and not at the edge either" '^away$' "$(bar)"; move 640 300
full; has "back after it" '^out$' "$(bar)"
ask MAXIMIZE_WINDOW $w; sleep 1.3; ask MINIMIZE_WINDOW $w; sleep 1.5; has "the maximized one minimized: back" '^out$' "$(bar)"; shot end
EOS
one() {
    local run=/tmp/msc-tideplace-$1; rm -rf "$run"; mkdir -p "$run"
    { echo '#!/bin/bash'; echo "run=$run pkgs=$pkgs"; cat "$seed/common.sh"; echo 'mkdir -p $run/shots'; cat "$seed/$1.sh"; echo 'q pkg log dev.example.tidebar | tail -4; echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/$1.run.sh"
    MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 70 -s true -p "$plugin" -n "tideplace-$1" -C "$seed/config" -- "bash $seed/$1.run.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-order hide}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-order hide}; do echo "== $r"; cat "/tmp/msc-tideplace-$r/answers.txt"; grep -qx finished "/tmp/msc-tideplace-$r/answers.txt" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }; grep -q '^FAIL' "/tmp/msc-tideplace-$r/answers.txt" && rc=1; done
exit $rc
