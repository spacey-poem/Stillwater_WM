#!/bin/bash
# The rim bake-off, run inside a headless session (scripts/headless-shell.sh
# -t 260 -n rb -- scripts/rim-bench.sh [calm|pressure]):
#   the settings app scrolls its Appearance page the whole time; 4 toast-
#   sized glass cards drift over it, drawn either by the app in Skia
#   (SETTINGS_RIM_BENCH, rim off/on) or by the core (msg plugin rimbench,
#   rim off/on). Each phase: 3 s settle, 12 s measured. The app logs its
#   paint cost ("rimbench skia ..."), the core's `msg stats` its frame cost.
# pressure: 4 busy loops and 1.5 GB of touched memory for the whole run.
here="$(cd "$(dirname "$0")/.." && pwd)"
S="${SETTINGS_BIN:-$here/build/settings-rel/stillwater-settings}"
M="${MSC_BIN:-$here/target/release/stillwater-core}"
mode="${1:-calm}"
log() { echo "== $*"; }

hogs=()
if [ "$mode" = pressure ]; then
    for _ in 1 2 3 4; do timeout 250 sh -c 'while :; do :; done' & hogs+=($!); done
    timeout 250 python3 -c "a = b'\x01' * (1500 * 2**20); import time; time.sleep(250)" & hogs+=($!)
fi

app() {  # app ENV... : start the settings app with these, print its pid
    env "$@" "$S" --page appearance --read-only >>"$OUT" 2>&1 &
    echo $!
}
measure() {  # measure NAME
    sleep 3
    "$M" msg stats --reset >/dev/null 2>&1
    echo "== phase $1" >>"$OUT"
    sleep 12
    log "phase $1 ($mode)"
    "$M" msg stats
}

OUT="$(mktemp)"
sleep 8  # the shell comes up

pid=$(app SETTINGS_RIM=off SETTINGS_RIM_BENCH=4); measure "skia-cards rim off"; kill $pid; wait $pid 2>/dev/null
pid=$(app SETTINGS_RIM=skia SETTINGS_RIM_BENCH=4); measure "skia-cards rim on"; kill $pid; wait $pid 2>/dev/null

pid=$(app SETTINGS_RIM=off SETTINGS_BENCH_SCROLL=1)
"$M" msg plugin rimbench 4 live norim; measure "core-cards rim off"
"$M" msg plugin rimbench 4 live rim; measure "core-cards rim on"
"$M" msg plugin rimbench off
kill $pid; wait $pid 2>/dev/null

log "settings app log ($mode)"
grep -E "^== phase|^rimbench skia" "$OUT"
for h in "${hogs[@]}"; do kill "$h" 2>/dev/null; done
