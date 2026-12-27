#!/usr/bin/env bash
# Tidebar's popouts, launcher and menus pouring out of the bar and back (manifest "popoutMotion", packages/tidebar
# src/flight.rs; docs/plugins.md "Bars that animate windows"), headless: PASS/FAIL lines, and pictures of the way in
# /tmp/msc-tidepour-*/ (at the slowest pace a manifest may ask, over a window, for the glass in the outline). `host`:
# the host's own clipboard card and the scratchpad's popout window poured by the bar too, and a widget's "motion": "host".
#   scripts/probe/plugin_tidebar_pour.sh [PLUGIN.so]        DARK=1; ONLY=look|round|host
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg="$root/build/plugin-pkg/dev.example.tidebar"
[ -f "$pkg/shell.wasm" ] || { echo "no $pkg (packages/tidebar/build.sh)" >&2; exit 1; }
app="$root/build/tools/app-host/stillwater-app" scratch="$root/build/plugin-pkg/dev.stillwater.scratchpad"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/config/MyShell"; cp "$root/data/defaults/TelemetryService.conf" "$seed/config/MyShell/"  # the shipped look: glass (pins: clipboard, scratchpad)
cat >"$seed/common.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
t() { q pkg run dev.example.tidebar/"$1"; }
key() { "$MSC_BIN" msg key "$@" >/dev/null; }
move() { "$MSC_BIN" msg pointer "$@" >/dev/null; }
click() { move $1 $2; sleep 0.12; move $1 $2 press $3; sleep 0.06; move $1 $2 release $3; }
at() { q skiabar target "$1" | { read -r x y w h && echo $((x + w / 2)) $((y + h / 2)); }; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $(head -c 600 <<<"$3")"; fi; }
# Pictures as fast as they come, for SECONDS: $run/NAME-<ms>.png.
film() {
    local t0=$(date +%s%3N) f=$run/shots/headless.png
    rm -f $run/shots/*.png
    while [ $(($(date +%s%3N) - t0)) -lt $2 ]; do
        local at=$(($(date +%s%3N) - t0)); touch $run/shots/shot
        for i in $(seq 40); do [ -e $run/shots/shot ] || break; sleep 0.01; done
        sleep 0.03; for g in $run/shots/*.png; do [ -e "$g" ] && mv "$g" "$run/$1-$(printf %04d $at).png"; done
    done
}
start() {
    local home="$HOME/.local/share/stillwater/plugins"; mkdir -p "$home" $run/pkg; cp -r $pkg $run/pkg/
    [ -z "$pace" ] || rm -f $run/pkg/dev.example.tidebar/SIGNATURE  # (changed, it would be refused)
    [ -z "$pace" ] || sed -i -E "s/(\"popoutMotion\": )\{[^}]*\}/\1$pace/" $run/pkg/dev.example.tidebar/manifest.json
    cp -r $run/pkg/dev.example.tidebar "$home/"
    for i in $(seq 60); do q pkg list 2>/dev/null | grep -q tidebar && break; sleep 0.5; done
    [ -z "${DARK:-}" ] || q dark on >/dev/null
    q pkg enable dev.example.tidebar; q barstyle ext-dev-example-tidebar-tide
    for i in $(seq 20); do t state | grep -q 'draws=true' && break; sleep 0.5; done; sleep 1
    seq 1 60 | sed 's/.*/&  The ferry leaves the harbour at a quarter past, wind and tide allowing./' >$run/text.txt
    zenity --text-info --title="Harbour times" --filename=$run/text.txt --width=700 --height=480 >/dev/null 2>&1 & sleep 1.8; t flight >/dev/null
}
EOS
cat >"$seed/look.sh" <<'EOS'
start
film rest 60
click $(at clock); film clock 1500; has "the calendar poured out" 'popout open=[1-9]' "$(t flight)"
film landed 60; python3 $run/edge.py $run
key 0xff1b; film clock-back 1500; has "and back in" 'close=[1-9]' "$(t flight)"
click $(at start); film launcher 1400; key 0xff1b; film launcher-back 1300; has "the launcher, both ways" 'open=[1-9][0-9]* close=[1-9]' "$(t flight)"
w=$(q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2 | head -1); click $(at win:$w) right; film menu 1300; key 0xff1b; film menu-back 1200
has "a menu, both ways" 'open=[1-9][0-9]* close=[1-9]' "$(t flight)"
EOS
# The card's edge on the way and at rest: its top (there first), 9 px across it, in pictures whose left side is still moving.
cat >"$seed/edge.py" <<'EOS'
import glob, sys
import numpy as np
from PIL import Image
load = lambda f: np.asarray(Image.open(f).convert('RGB')).astype(int)
rest = load(glob.glob(sys.argv[1] + '/landed-*.png')[0])
across = lambda a: a[187:196, 1060:1120].mean(1)
moving = [a for a in map(load, glob.glob(sys.argv[1] + '/clock-*.png')) if (np.abs(a - rest)[300:700, 905:940].max(2) > 6).sum() > 300]
off = sorted(float(np.abs(across(a) - across(rest)).max()) for a in moving)
near = [round(o, 1) for o in off if o <= 4]
print(('PASS' if near else 'FAIL') + f" its edge on the way is the resting card's: {len(near)} of {len(moving)} pictures there already, off by {near or off[:3]}")
EOS
cat >"$seed/host.sh" <<'EOS'
home="$HOME/.local/share/stillwater/plugins"; mkdir -p "$home"; cp -r $scratch "$home/"
start
q pkg enable dev.stillwater.scratchpad >/dev/null; sleep 2
sc=$(q skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad)
card() { q skiabar popouts 2>/dev/null | grep -i widgets || true; }
t flight >/dev/null; click $(at sc:clipboard); film clip 1300
has "the clipboard card poured out" 'popout open=[1-9]' "$(t flight)"
key 0xff1b; film clip-back 1100; has "and back in" 'close=[1-9]' "$(t flight)"
click $(at $sc); for i in $(seq 60); do q pip | grep -q sw.dev.stillwater.scratchpad && break; sleep 0.1; done; film pad 1300
has "the scratchpad's window poured out" 'popout open=[1-9]' "$(t flight)"
has "and drawn by the bar" 'poured out by the bar' "$(grep 'app morph' $run/core.log)"
film pad-landed 60
click $(at $sc); film pad-back 1200; has "and back in" 'close=[1-9]' "$(t flight)"
# Its opener asks for the host's own: the bar leaves it alone.
q pkg disable dev.stillwater.scratchpad >/dev/null; sleep 1
sed -i 's/"slot": "shortcut"/"slot": "shortcut", "motion": "host"/' "$home/dev.stillwater.scratchpad/manifest.json"; rm -f "$home/dev.stillwater.scratchpad/SIGNATURE"
q pkg enable dev.stillwater.scratchpad >/dev/null; sleep 2; sc=$(q skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad)
t flight >/dev/null; click $(at $sc); sleep 1.5; has "motion host: not the bar's" 'popout open=0 close=0' "$(t flight)"
EOS
cat >"$seed/round.sh" <<'EOS'
start
open_() { t popout | head -1; }
click $(at clock); sleep 0.1; has "it is there for keys and clicks at once" '^calendar' "$(open_)"
key 0xff1b; sleep 0.9; has "closed on its way out" '^closed' "$(open_)"; has "it turned round" 'open=[1-9][0-9]* close=[1-9]' "$(t flight)"
sleep 0.5; t flight >/dev/null; sleep 1; has "then nothing flies" 'open=0 close=0' "$(t flight)"
click $(at clock); sleep 0.9; t flight >/dev/null; sleep 0.8; has "open, nothing flies" 'open=0 close=0' "$(t flight)"
click $(at status:audio); sleep 0.15; click $(at clock); sleep 0.1; click $(at status:audio); sleep 1.2
has "one after another, quickly" '^(control|calendar|closed)' "$(open_)"; has "the state is whole" 'draws=true' "$(t state)"
key 0xff1b; sleep 0.8
t flight >/dev/null; click $(at clock); sleep 0.15; q reload >/dev/null; sleep 1.5
for i in $(seq 20); do t state 2>/dev/null | grep -q 'draws=true' && break; sleep 0.5; done
click $(at clock); sleep 1; has "after a reload in the middle" '^calendar' "$(open_)"
key 0xff1b; sleep 0.1; q pkg disable dev.example.tidebar >/dev/null; sleep 1.5; has "turned off while one goes back" '.' "$(q status 2>/dev/null || q ping)"
EOS
one() {
    local run=/tmp/msc-tidepour-$1 pace=''; rm -rf "$run"; mkdir -p "$run"
    [ $1 = look ] && pace='{ "open": 900, "close": 900 }'
    { echo '#!/bin/bash'; echo "run=$run pkg=$pkg scratch=$scratch pace='$pace'"; cat "$seed/common.sh"; echo "mkdir -p \$run/shots; cp $seed/edge.py \$run/"; cat "$seed/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/$1.run.sh"
    STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 50 -s true -p "$plugin" -n "tidepour-$1" -C "$seed/config" -- "bash $seed/$1.run.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-look round}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-look round}; do echo "== $r"; a=/tmp/msc-tidepour-$r/answers.txt; cat "$a"; grep -qx finished "$a" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }; grep -q '^FAIL' "$a" && rc=1; done
exit $rc
