#!/usr/bin/env bash
# X11 windows know where they are and go where their app wants them (plugin roles/x11_places.cpp), headless with the
# real xwayland-satellite and an app that counts in places on the screen, as Zoom does (x11_place_probe):
#   tiled   full UI mode off: a menu comes up where it was asked for, in a window on the right, after a focus change,
#           a reload; a dialog and a window of one size where they asked
#   floats  full UI mode: the window and its panel at their places and sizes on a floating workspace; moved by hand
#           and a menu again; a second app's; a tiled workspace is left alone; the switch off
#   scale   the same as `tiled`'s first at 1.5
#   monitor a menu in a window on a second monitor
#   [ONLY="tiled floats scale monitor"] scripts/probe/x11_places.sh [PLUGIN.so]     answers: /tmp/msc-x11-places-<part>/answers.txt
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/x11_place_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
command -v xwayland-satellite >/dev/null || { echo "no xwayland-satellite" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/box.py" <<'EOP'
# box.py PNG menu|panel|dialog|main [SCALE]: where that colour is, "x,y WxH" in logical px.
import sys
import numpy as np
from PIL import Image
want = {"menu": (0xe0, 0xc0, 0x20), "panel": (0x20, 0xc0, 0x40), "dialog": (0xa0, 0x20, 0xa0), "main": (0x20, 0x40, 0xc0)}[sys.argv[2]]
s = float(sys.argv[3]) if len(sys.argv) > 3 else 1
a = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(int)
m = (abs(a - np.array(want)).max(axis=2) < 14)
cols, rows = np.where(m.sum(axis=0) > 12)[0], np.where(m.sum(axis=1) > 12)[0]
print("none" if not len(cols) or not len(rows) else f"{round(cols[0] / s)},{round(rows[0] / s)} {round((cols[-1] - cols[0] + 1) / s)}x{round((rows[-1] - rows[0] + 1) / s)}")
EOP
cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
part=\$1 run=/tmp/msc-x11-places-\$1 scale=1
m() { "\$MSC_BIN" msg "\$@"; }
sock() { python3 "$root/scripts/probe/sock.py" 0.3 "\$@" >/dev/null; }
check() { if [ "\$2" = "\$3" ]; then echo "PASS \$part: \$1"; else echo "FAIL \$part: \$1: \$2, not \$3"; fi; }
near() { python3 - "\$2" "\$3" <<'P' && echo "PASS \$part: \$1" || echo "FAIL \$part: \$1: \$2, not \$3"
import re, sys
a, b = ([int(v) for v in re.findall(r"-?\d+", s)] for s in sys.argv[1:3])
sys.exit(len(a) != len(b) or any(abs(x - y) > 4 for x, y in zip(a, b)))
P
}
press() { m pointer \$1 \$2; sleep 0.15; m pointer \$1 \$2 press \${3:-}; sleep 0.12; m pointer \$1 \$2 release \${3:-}; sleep 0.7; } >/dev/null
shot() { grim \$run/\$1.png; }
box() { shot "\$1"; python3 $seed/box.py \$run/\$1.png \$2 \$scale; }
at() { python3 -c "import sys; v = sys.argv[1].split(); print(v[0] if v[0] != 'none' else 'none')" "\$1"; }
rect() { m plugin x11 | awk -v a="\$1" -v t=" title \$2\$" '\$2 == a && \$0 ~ t { print \$6, \$7, \$8, \$9; exit }'; }
open() { "$probe" "\$@" >>\$run/\$1.log 2>&1 & }
menu() { # menu NAME X Y [right]: pressed there, the menu's corner is there; a click in it closes it
    press \$2 \$3 \${4:-}
    near "\$1" "\$(at "\$(box "\$(echo "\$1" | tr ' ' '-')" menu)")" "\$2,\$3"
    press \$((\$2 + 50)) \$((\$3 + 50))
}
{
. $seed/\$part.sh
echo finished
} >\$run/answers.txt 2>&1
EOS
cat >"$seed/tiled.sh" <<'EOP'
open left 0 0 500 400; sleep 2.5
open right 700 100 500 400; sleep 2
m windows >$run/windows.json; m plugin x11 >$run/x11.txt
read -r x y w h <<<"$(rect right main)"
menu "a menu in the right window" $((x + 120)) $((y + 200))
menu "by the pointer's place" $((x + 160)) $((y + 260)) right
read -r lx ly lw lh <<<"$(rect left main)"
menu "the other window's, just clicked" $((lx + 150)) $((ly + 300))
menu "back in the right one" $((x + 90)) $((y + 340))
m plugin reload >/dev/null; sleep 2.5
menu "after a reload" $((x + 130)) $((y + 240))
open dia 0 0 500 400 dialog; sleep 5
read -r dx dy dw dh <<<"$(rect dia main)"
near "a dialog where it asked" "$(at "$(box dialog dialog)")" "$((dx + 60)),$((dy + 50))"
open one 300 420 320 240 fixed; sleep 2
near "a window of one size where it asked" "$(at "$(rect one main | tr ' ' ',')")" "300,420,320,240"
m plugin x11 >>$run/x11.txt
EOP
cat >"$seed/floats.sh" <<'EOP'
sock "SET_INPUT floating_windows 1"; sleep 0.5
open zoomy 420 180 520 420; sleep 3
m windows >$run/windows.json; m plugin x11 >$run/x11.txt; m plugin floating >>$run/x11.txt
near "the window where it asked, as large" "$(rect zoomy main | tr ' ' ',')" "420,180,520,420"
menu "a menu in it" 600 400
press 560 200
near "a panel under its button" "$(rect zoomy panel | tr ' ' ',')" "560,240,260,180"
shot panel
# By hand: Super + the left button
m realkey 125 press >/dev/null; m pointer 480 500; m pointer 480 500 press; m pointer 380 450; m pointer 300 400; sleep 0.2; m pointer 300 400 release; m realkey 125 release >/dev/null; sleep 0.8
near "moved by hand" "$(rect zoomy main | tr ' ' ',')" "240,80,520,420"
m plugin x11 >>$run/x11.txt
menu "a menu where it is now" 300 360
open other 100 300 300 200; sleep 2
near "another app's beside it" "$(rect other main | tr ' ' ',')" "100,300,300,200"
sock "SET_INPUT x11_floating 0"
m workspace 0 >/dev/null; sleep 0.8
open tiles 100 300 300 200; sleep 2.5
check "the switch off: tiled" "$(m plugin x11 | grep " tiles " | grep -c floats)" 0
sock "SET_INPUT x11_floating 1"
open again 100 300 300 200; sleep 2.5
check "on again: not onto the tiled one" "$(m plugin x11 | grep " again " | grep -c floats) $(m plugin x11 | grep " tiles " | grep -c floats)" "1 0"
m plugin floating >>$run/x11.txt
EOP
cat >"$seed/scale.sh" <<'EOP'
sock "SET_SCALE 1.5"; sleep 1; scale=1.5
open left 0 0 500 400; sleep 2.5
open right 900 100 500 400; sleep 2
m plugin x11 >$run/x11.txt
read -r x y w h <<<"$(rect right main)"
menu "at 1.5: a menu" $((x + 80)) $((y + 160))
menu "at 1.5: by the pointer's place" $((x + 60)) $((y + 220)) right
open one 300 420 320 240 fixed; sleep 2
near "at 1.5: a window of one size" "$(rect one main | tr ' ' ',')" "200,280,213,160"
EOP
cat >"$seed/monitor.sh" <<'EOP'
open left 0 0 500 400; sleep 2.5
id=$(m plugin x11 | awk '$2 == "left" { print $1 }')
m plugin outputs move $id 2 >/dev/null || true; sleep 1.5
m plugin outputs >$run/outputs.txt; m plugin x11 >$run/x11.txt
read -r x y w h <<<"$(rect left main)"
press $((1280 + x + 200)) $((y + 250))
grim -o headless-2 $run/extra.png
near "a menu on the second monitor" "$(at "$(python3 $seed/box.py $run/extra.png menu)")" "$((x + 200)),$((y + 250))"
m plugin x11 >>$run/x11.txt
EOP
sed -i "s|\$seed|$seed|g" "$seed/monitor.sh"
for part in ${ONLY:-tiled floats scale monitor}; do
    extra=(); [ "$part" = monitor ] && extra=(MYSHELL_CORE_HEADLESS_EXTRA=1280x800@1)
    (env "${extra[@]}" "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n "x11-places-$part" -- "bash $seed/drive.sh $part" >/dev/null 2>&1 || true) &
    sleep 1.5  # each takes the next free X display
done
wait
for part in ${ONLY:-tiled floats scale monitor}; do
    grep -E "^(PASS|FAIL)|rror" "/tmp/msc-x11-places-$part/answers.txt" || true
    grep -q "^finished" "/tmp/msc-x11-places-$part/answers.txt" || echo "FAIL $part: didn't finish"
done | tee "$seed/all"
! grep -q "^FAIL" "$seed/all"
