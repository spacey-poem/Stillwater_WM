#!/bin/bash
# Variable refresh (crates/compositor/src/vrr.rs, docs/frames-plan.md stage 3), headless, on a monitor made up
# (MYSHELL_CORE_HEADLESS_VRR): when it is on and what it does to the time between two pictures. What a real monitor makes of it
# (flicker, a dark moment) no run here can tell. Four sessions side by side:
#   games    off as shipped; in games: on with a game in full screen, off when it left, not for a video; the game's own pace;
#            the pointer over it makes no pictures; always; said again after a reload
#   no       a monitor that can't
#   refuse   one that says it can and doesn't take it: off, said, tried again only when chosen again
#   settings Settings > Display: the row and what choosing there does, on a monitor that may go dark (pictures in the folder)
# PASS/FAIL lines; logs in /tmp/msc-vrr-<part>/.
#   [ONLY="games no refuse settings"] [DARK=1] [SPLIT=1] scripts/probe/vrr.sh [<interface .so>]
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    "$here/scripts/probe/build.sh" >/dev/null 2>&1
    all="${ONLY:-games no refuse settings}"
    declare -A can=([games]=yes [no]=no [refuse]=refuse [settings]=switch)
    for p in $all; do
        while [ "$(jobs -rp | wc -l)" -ge 3 ]; do sleep 0.3; done
        size=800x600; [ $p != settings ] || size=1280x800
        PART=$p MYSHELL_CORE_HEADLESS_VRR=${can[$p]} MYSHELL_CORE_HEADLESS=$size "$here/scripts/headless-shell.sh" -n "vrr-$p" -t 58 -s true -p "$so" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for p in $all; do
        out=/tmp/msc-vrr-$p/extra.log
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
game() { PROBE_APP_ID=${2:-steam_app_1} PROBE_MS=$1 "$C" 55 >"$T/game.txt" 2>&1 & game=$!; sleep 2; }
"$M" msg pointer 400 300 >/dev/null
[ -z "${DARK:-}" ] || "$M" msg plugin dark on >/dev/null
case "$PART" in
games)
    sock "SET_MONITOR_MODE headless 800 600 120000" >/dev/null
    ok "the monitor says it can" '[ "$(mon vrr_support)" = yes ]' "$(mon vrr_support)"
    ok "off as shipped" '[ "$(mon vrr) $(mon vrr_on)" = "off False" ]'
    game 22
    ok "off: a game changes nothing" '[ "$(mon vrr_on)" = False ]'
    measure 3; read -r lo mid hi <<<"$(stats shown_ms_min shown_ms shown_ms_max)"
    echo "INFO fixed at 120 Hz, a game every 22 ms: $lo, $mid, $hi ms between pictures"
    sock "SET_MONITOR_VRR headless games" >/dev/null; sleep 0.5
    ok "in games: on with the game that is there" '[ "$(mon vrr) $(mon vrr_on)" = "games True" ]'
    measure 3; read -r lo mid hi n <<<"$(stats shown_ms_min shown_ms shown_ms_max full_screen)"
    echo "INFO variable: $lo, $mid, $hi ms, $n pictures in 3 s"
    ok "the pictures come as the game's do" 'between $mid 21 23.5' "$mid ms"
    measure 3 & for _ in $(seq 120); do "$M" msg pointer $((300 + RANDOM % 200)) 300 >/dev/null; sleep 0.01; done; wait $!
    read -r mid2 n2 <<<"$(stats shown_ms full_screen)"
    ok "the pointer over it makes none" 'between $mid2 20.5 23.5' "$mid2 ms, $n2 pictures (at rest $n)"
    "$M" msg plugin reload >/dev/null; sleep 2.5
    ok "over a reload" '[ "$(mon vrr_on)" = True ]'
    kill $game; sleep 0.7
    ok "a look at the desktop leaves it" '[ "$(mon vrr_on)" = True ]'
    sleep 2.5
    # (Turned off with the next picture.)
    "$M" msg pointer 410 310 >/dev/null; sleep 0.4
    ok "off when the game is gone" '[ "$(mon vrr_on)" = False ]'
    game 22 org.example.video
    ok "not for a full-screen window that is no game" '[ "$(mon vrr_on)" = False ]'
    sock "SET_GAME_APPS add org.example.video" >/dev/null; sleep 0.8
    ok "until the person lists it as one" '[ "$(mon vrr_on)" = True ]' "$(sock GET_GAME_KEYS | head -c 300)"
    # A game that draws twice a second: the pointer isn't to wait for it.
    kill $game; game 500
    measure 2.5 & for _ in $(seq 80); do "$M" msg pointer $((300 + RANDOM % 200)) 300 >/dev/null; sleep 0.01; done; wait $!
    ok "a game that hardly draws doesn't hold the pointer" '[ "$(stats full_screen)" -gt 30 ]' "$(stats full_screen)"
    kill $game; sock "SET_MONITOR_VRR headless always" >/dev/null; sleep 0.5; "$M" msg pointer 420 320 >/dev/null; sleep 0.3
    ok "always: on with no game" '[ "$(mon vrr_on)" = True ]'
    ok "kept in monitors.json" 'grep -rqs "\"vrr\": *\"always\"" "$HOME/.config" "$(dirname "$HOME")" --include=monitors.json'
    ok "a word it doesn't know is refused" '"$M" msg outputs >/dev/null; sock "SET_MONITOR_VRR headless sometimes" >/dev/null; [ "$(mon vrr)" = always ]'
    sock "SET_MONITOR_VRR headless off" >/dev/null; sleep 0.5; "$M" msg pointer 430 320 >/dev/null; sleep 0.3
    ok "off again" '[ "$(mon vrr) $(mon vrr_on)" = "off False" ]'
    ;;
no)
    sock "SET_MONITOR_VRR headless always" >/dev/null; game 22
    ok "never on" '[ "$(mon vrr_support) $(mon vrr_on)" = "no False" ]'
    ;;
refuse)
    sock "SET_MONITOR_VRR headless games" >/dev/null; game 22; sleep 1
    ok "off, and said" '[ "$(mon vrr_on) $(mon vrr_refused)" = "False True" ]' "$(mon vrr_on) $(mon vrr_refused)"
    measure 2; ok "the game goes on at the fixed rate" '[ "$(stats full_screen)" -gt 20 ]' "$(stats full_screen)"
    n=$(grep -c "variable refresh" "$T/core.log"); sleep 3
    ok "not asked again and again" '[ "$(grep -c "variable refresh" "$T/core.log")" = "$n" ]' "$n, $(grep -c "variable refresh" "$T/core.log")"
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
a = app('Settings'); get = lambda i: find(a, id='display/vrr/' + i)
until('the row is there', lambda: get('off') and get('games') and get('always'))
shot('1-off')
Atspi.Action.do_action(get('games'), 0)
until('In games: chosen in the core', lambda: mon('vrr') == 'games' and not mon('vrr_on')); shot('2-games')
Atspi.Action.do_action(get('always'), 0)
until('Always: on', lambda: mon('vrr') == 'always' and mon('vrr_on')); shot('3-always')
Atspi.Action.do_action(get('off'), 0)
until('Off', lambda: mon('vrr') == 'off' and not mon('vrr_on'))
P
    ;;
esac
echo finished
"$M" msg quit
