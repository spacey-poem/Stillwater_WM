#!/usr/bin/env bash
# Small always-on-top X11 windows in floating containers (plugin roles/float_containers.cpp
# onTopCheck, input.conf float_on_top), headless with the real xwayland-satellite:
#   a  which go in: a utility and a typeless one; not a large one, a dialog, a splash, a game, one
#      owned by a shown window, one that doesn't ask
#   b  Zoom's share: the video at its own size, its controls (a pop-up) along on every workspace,
#      a click beside them reaches the window below
#   c  a reload keeps it; taken out, the app's next one stays out; put in by hand, the next goes in
#   d  SET_INPUT float_on_top 0 / float_containers 0: nothing goes in
# With SCALE=1.5 only the sizes at that scale. Answers in /tmp/msc-float-on-top[-SCALE]/answers.txt.
#   [SCALE=1.5] scripts/probe/float_on_top.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/on_top_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
command -v xwayland-satellite >/dev/null || { echo "no xwayland-satellite" >&2; exit 1; }
scale="${SCALE:-1}"
name="float-on-top$([ "$scale" = 1 ] || echo "-$scale")"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-$name
m() { "\$MSC_BIN" msg "\$@"; }
sock() { python3 "$root/scripts/probe/sock.py" 0.4 "\$@" >/dev/null; }
check() { if [ "\$2" = "\$3" ]; then echo "PASS \$1"; else echo "FAIL \$1: \$2, not \$3"; fi; }
has() { m plugin containers | grep -c "^[0-9]* user \$1 "; }
box() { m plugin pip | awk -v a="\$1" '\$3 == a { print \$6 "x" \$7 }'; }
idof() { m plugin containers | awk -v a="\$1" '\$3 == a { print \$1 }'; }
click() { m pointer \$1 \$2; sleep 0.1; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 0.4; } >/dev/null
open() { "$probe" "\$@" >>\$run/\$1.log 2>&1 & last=\$!; }
one() { open "\$2" "\$3" "\$4" "\$5"; sleep 2.2; check "\$1" "\$(has "\$2")" "\$6"; kill \$last; sleep 0.5; }
{
if [ "$scale" != 1 ]; then
    sock "SET_SCALE $scale"; sleep 1
    open scaled utility 300 180; sleep 3
    check "at $scale: 300x180 X px in logical px" "\$(box scaled)" "$(python3 -c "print(f'{round(300/$scale)}x{round(180/$scale)}')")"
else
one "a utility" autil utility 320 180 1
one "a no type" anone none 320 180 1
one "a large" alarge utility 900 600 0
one "a dialog" adialog dialog 320 180 0
one "a splash" asplash splash 320 180 0
one "a game" steam_app_1 utility 320 180 0
one "a owned" aowned owned 320 180 0
one "a doesn't ask" aplain plain 320 180 0
open zoomy zoom 208 151; z=\$last; sleep 4.5
check "b in" "\$(has zoomy)" 1
check "b size" "\$(box zoomy)" 208x151
for ws in 1 2; do m workspace \$ws >/dev/null; sleep 1.2; click 600 60; grim \$run/ws\$ws.png; done
check "b controls on both workspaces" "\$(grep -c "click controls" \$run/zoomy.log)" 2
click 600 500
check "b a click beside them goes below" "\$(grep -c "click main" \$run/zoomy.log)" 1
m plugin reload >/dev/null; sleep 2.5
check "c after a reload" "\$(has zoomy) \$(box zoomy)" "1 208x151"
m plugin containers out \$(idof zoomy) >/dev/null; sleep 0.6
check "c out" "\$(has zoomy)" 0
kill \$z; sleep 0.6
one "c the next stays out" zoomy utility 208 151 0
open zoomy fixed 208 151; sleep 2.2
id=\$(m windows | python3 -c "import json,sys; print([w['id'] for w in json.load(sys.stdin) if w['app_id'] == 'zoomy'][0])")
m plugin containers in \$id; sleep 0.4
check "c put in by hand" "\$(has zoomy)" 1
kill \$last; sleep 0.6
one "c the next goes in" zoomy utility 208 151 1
sock "SET_INPUT float_on_top 0"
one "d float_on_top 0" doff utility 320 180 0
sock "SET_INPUT float_on_top 1" "SET_INPUT float_containers 0"
one "d float_containers 0" dcont utility 320 180 0
check "d containers off" "\$(m plugin containers | head -1)" "floating containers are off"
fi
echo finished
} >\$run/answers.txt 2>&1
EOS
"$root/scripts/headless-shell.sh" -t "$([ "$scale" = 1 ] && echo 75 || echo 30)" -s true -p "$plugin" -n "$name" -- "bash $seed/drive.sh" >/dev/null || true
grep -E "^(PASS|FAIL|finished)|rror" "/tmp/msc-$name/answers.txt"
