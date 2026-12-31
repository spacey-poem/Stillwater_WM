#!/bin/bash
# Tearing (crates/compositor/src/tear.rs, docs/frames-plan.md stage 4), headless, on a monitor made up (MYSHELL_CORE_HEADLESS_TEAR):
# when a picture may come without waiting, and who sets the pace. That the driver takes such flips no run here can tell.
#   games    60 Hz, a game every 5 ms: never, asked, in games; the desktop, a video, a card over it; the pointer; one that
#            draws when it is told to isn't told more often than 60 times a second
#   no       a driver that can't
#   vrr      variable refresh on too: inside the monitor's range nothing tears, above it does
#   settings Settings > Display: the row (pictures in the folder)
# PASS/FAIL lines; logs in /tmp/msc-tear-<part>/.
#   [ONLY="games no vrr settings"] [DARK=1] [SPLIT=1] scripts/probe/tear.sh [<interface .so>]
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    "$here/scripts/probe/build.sh" >/dev/null 2>&1
    all="${ONLY:-games no vrr settings}"
    for p in $all; do
        while [ "$(jobs -rp | wc -l)" -ge 3 ]; do sleep 0.3; done
        size=800x600; [ $p != settings ] || size=1280x800
        env PART=$p $([ $p = no ] || echo MYSHELL_CORE_HEADLESS_TEAR=1) $([ $p != vrr ] || echo MYSHELL_CORE_HEADLESS_VRR=yes) MYSHELL_CORE_HEADLESS=$size \
            "$here/scripts/headless-shell.sh" -n "tear-$p" -t 58 -s true -p "$so" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for p in $all; do
        out=/tmp/msc-tear-$p/extra.log
        sed -nE "s/^(PASS|FAIL|INFO) /\1 $p: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $p: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
M="$MSC_BIN"; T="$XDG_RUNTIME_DIR"; C="$here/build/probe/cover_probe"
ok() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1 (${3:-$2})"; fi; }
sock() { python3 "$here/scripts/probe/sock.py" 0.4 "$@"; }
mon() { "$M" msg outputs | python3 -I -c 'import json,sys; print(json.load(sys.stdin)["monitors"][0][sys.argv[1]])' "$1"; }
stats() { "$M" msg stats | python3 -I -c 'import json,sys; d=json.load(sys.stdin); d=d.get("stats", d); print(*(round(d[k], 1) for k in sys.argv[1:]))' "$@"; }
measure() { "$M" msg stats --reset >/dev/null; sleep "$1"; }
between() { python3 -I -c 'import sys; a, lo, hi = map(float, sys.argv[1:]); sys.exit(not lo <= a <= hi)' "$@"; }
# game "ENV=..." ...: cover_probe with these
game() { [ -z "${game:-}" ] || { kill $game; wait $game; } 2>/dev/null; env PROBE_APP_ID=steam_app_1 "$@" "$C" 55 >"$T/game.txt" 2>&1 & game=$!; sleep 1.5; }
choose() { sock "SET_MONITOR_TEARING headless $1" >/dev/null; sleep 0.3; }
"$M" msg pointer 400 300 >/dev/null
[ -z "${DARK:-}" ] || "$M" msg plugin dark on >/dev/null
case "$PART" in
games)
    ok "as shipped: if the game asks" '[ "$(mon tearing_support) $(mon tearing) $(mon tearing_on)" = "True asked False" ]'
    game PROBE_MS=5
    measure 2; read -r n torn ms <<<"$(stats full_screen torn shown_ms)"
    ok "one that doesn't ask waits for the monitor" '[ $torn = 0 ] && between $ms 15.5 21' "$n pictures, $torn torn, $ms ms"
    game PROBE_MS=5 PROBE_TEAR=1
    measure 2; read -r n torn ms <<<"$(stats full_screen torn shown_ms)"
    ok "one that asks goes past the monitor's rate" '[ $torn -gt 250 ] && between $ms 4.5 7.5' "$n pictures, $torn torn, $ms ms"
    ok "and it is said" '[ "$(mon tearing_on)" = True ]'
    measure 2 & for _ in $(seq 80); do "$M" msg pointer $((300 + RANDOM % 200)) 300 >/dev/null; sleep 0.01; done; wait $!
    read -r n2 ms2 <<<"$(stats full_screen shown_ms)"
    ok "the pointer makes no pictures of its own" 'between $ms2 4.5 13' "$n2 pictures, $ms2 ms"
    choose never; measure 1.5
    ok "never: not even then" '[ "$(stats torn)" = 0 ]' "$(stats torn)"
    choose games; game PROBE_MS=5; measure 1.5
    ok "in games: one that doesn't ask too" '[ "$(stats torn)" -gt 150 ]' "$(stats torn)"
    game PROBE_FRAMES=1; measure 2; read -r n ms <<<"$(stats full_screen shown_ms)"
    ok "one that draws when it is told keeps to the monitor's rate" 'between $ms 15.5 21' "$n pictures, $ms ms"
    game PROBE_MS=5 PROBE_APP_ID=org.example.video; measure 1.5
    ok "not for a full-screen window that is no game" '[ "$(stats torn)" = 0 ]' "$(stats torn)"
    game PROBE_MS=5 PROBE_TEAR=1 PROBE_WINDOWED=1 PROBE_APP_ID=org.example.window; measure 1.5
    ok "the desktop never, whoever asks" '[ "$(stats torn)" = 0 ]' "$(stats torn)"
    ok "a word it doesn't know is refused" 'choose sometimes; [ "$(mon tearing)" = games ]'
    ok "kept in monitors.json" 'grep -rqs "\"tearing\": *\"games\"" "$HOME/.config" "$(dirname "$HOME")" --include=monitors.json'
    ;;
no)
    choose games; game PROBE_MS=5 PROBE_TEAR=1; measure 2; read -r torn ms <<<"$(stats torn shown_ms)"
    ok "nothing tears" '[ "$(mon tearing_support) $torn" = "False 0" ] && between $ms 15.5 21' "$torn, $ms ms"
    ;;
vrr)
    sock "SET_MONITOR_VRR headless always" >/dev/null
    game PROBE_MS=22 PROBE_TEAR=1; measure 2; read -r torn ms <<<"$(stats torn shown_ms)"
    ok "slower than the monitor: whole pictures, at the game's pace" '[ $torn -le 2 ] && between $ms 21 23.5' "$torn torn, $ms ms"
    game PROBE_MS=5 PROBE_TEAR=1; measure 2; read -r n torn ms <<<"$(stats full_screen torn shown_ms)"
    ok "faster: the ones between tear" '[ $torn -gt 150 ] && [ $torn -lt $n ] && between $ms 4.5 7.5' "$torn of $n, $ms ms"
    choose never; measure 2; read -r torn ms <<<"$(stats torn shown_ms)"
    ok "never: the monitor's rate" '[ $torn = 0 ] && between $ms 15.5 21' "$torn, $ms ms"
    ;;
settings)
    export PYTHONDONTWRITEBYTECODE=1
    gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
    /usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
    sleep 0.3
    PYTHONPATH="$here/scripts/probe" SETTINGS="$here/build/tools/settings/stillwater-settings" python3 - <<'P'
import json, os, subprocess as sp, time
from a11y import *
core, run = os.environ['MSC_BIN'], os.environ['XDG_RUNTIME_DIR']
mon = lambda k: json.loads(sp.run([core, 'msg', 'outputs'], capture_output=True, text=True).stdout)['monitors'][0][k]
def shot(n): time.sleep(.6); sp.run(['grim', f'{run}/{n}.png'], stderr=sp.DEVNULL)
sp.Popen([os.environ['SETTINGS'], '--page', 'display'], stdout=open(run + '/settings.log', 'w'), stderr=sp.STDOUT)
a = app('Settings'); get = lambda i: find(a, id='display/tearing/' + i)
until('the row is there', lambda: get('never') and get('asked') and get('games'))
shot('1-asked')
for i in ['games', 'never', 'asked']:
    Atspi.Action.do_action(get(i), 0)
    until(i + ': chosen in the core', lambda: mon('tearing') == i); shot('2-' + i)
P
    ;;
esac
echo finished
"$M" msg quit
