#!/usr/bin/env bash
# Maximized and full-screen windows near the strip's end (plugin roles/solo_workspaces.cpp), headless: home, dynamic, numbered, those, the game.
#   order   where each kind goes, a new window opened from one, two of them, no drop of ours there, a reload
#   back    into the very tile; others rearranged or gone; another window added; alone; two from one workspace; from a numbered one
#   tray    minimized while maximized and back, made ordinary in the tray, one of its neighbours minimized meanwhile
#   opens   a window that opens maximized or full screen; one closed: the view to the window used last; Super+Shift+N on one
#   lost    the last window of any workspace closed or minimized: the view to the window used last, one on another monitor passed over
#   game    a game's full screen stays on its workspace, the last; an app's before it
# A session each, side by side.   [SPLIT=1] [ONLY="order back"] scripts/probe/solo_workspaces.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ] && [ -z "${PART:-}" ]; then
    out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
    for p in ${ONLY:-order back tray opens lost game}; do PART=$p "$0" "$@" >"$out/$p" 2>&1 || touch "$out/$p.failed" & done; wait
    for p in ${ONLY:-order back tray opens lost game}; do echo "--- $p"; cat "$out/$p"; done
    ! ls "$out"/*.failed >/dev/null 2>&1; exit
fi
[ "$PART" != lost ] || export MYSHELL_CORE_HEADLESS_EXTRA=1280x800
export PART MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1920x1080}"
. "$here/scripts/probe/in_session.sh" "solo-$PART" 110 true "$@"
q() { "$core" msg plugin "$@"; }
sock() { python3 "$here/scripts/probe/sock.py" 0.8 "$@" >/dev/null 2>&1; sleep 0.4; }
key() { "$core" msg realkey "$1" "$2" >/dev/null; }
super() { key 125 press; key "$1" press; key "$1" release; key 125 release; sleep 0.9; }
shifted() { key 125 press; key 42 press; key "$1" press; key "$1" release; key 42 release; key 125 release; sleep 0.9; }
full() { key 87 press; key 87 release; sleep 1; }   # F11, the focused window
# open NAME [ENV...]: its id in $NAME, its process in pid_NAME
open() {
    local n=$1; shift
    env PROBE_APP_ID="$n" PROBE_CLOSES=1 "$@" "$here/build/probe/window_probe" 300 >/dev/null 2>&1 &
    eval "pid_$n=$!"; sleep 1.3
    eval "$n=$(q windows | python3 -c '
import json,sys
j=json.load(sys.stdin); print(next(w["id"] for s in j["workspaces"] for w in s["windows"] if w["app_id"]==sys.argv[1]))' "$n")"
}
# the strip after home: a workspace in brackets, its number before it, * the one in view
strip() { q windows | python3 -c '
import json,sys
j=json.load(sys.stdin)
print(" ".join("%s[%s]%s" % (s["fixed"] or "", " ".join(sorted(w["app_id"] for w in s["windows"])), "*" if s["id"]==j["active"] else "") for s in j["workspaces"][1:]))'; }
place() { q windows | python3 -c '
import json,sys
print(next("%d,%d %dx%d" % (w["x"],w["y"],w["width"],w["height"]) for s in json.load(sys.stdin)["workspaces"] for w in s["windows"] if w["app_id"]==sys.argv[1]))' "$1"; }
focus() { q windows | python3 -c '
import json,sys
print(next((w["app_id"] for s in json.load(sys.stdin)["workspaces"] for w in s["windows"] if w["focused"]), "none"))'; }
# the strip, once what was left empty has gone (a camera on its way holds that off: seconds, on a slow machine)
strip_is() { local s; for _ in $(seq 25); do s=$(strip); [ "$s" = "$2" ] && break; sleep 0.2; done; is "$1" "$s" "$2"; }
is() { [ "$2" = "$3" ] && echo "PASS $1" || echo "FAIL $1: '$2', not '$3'"; }
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1
case $PART in
order)
    open a; open b; super 4; open n; sock "FOCUS_WINDOW $a"
    strip_is "before" "[a b]* 3[n]"
    sock "MAXIMIZE_WINDOW $a"; strip_is "maximized: after the numbered ones, in view" "[b] 3[n] [a]*"; is "and focused" "$(focus)" a
    open c; strip_is "a new window goes to the dynamic ones' end" "[b] [c]* 3[n] [a]"
    full; strip_is "full screen: after the maximized one" "[b] 3[n] [a] [c]*"
    super 3; strip_is "a number shown goes before them" "[b] 2[]* 3[n] [a] [c]"
    q reload >/dev/null; sleep 2.5; strip_is "over a reload" "[b] 2[]* 3[n] [a] [c]"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "back after the reload" "[a b]* 3[n] [c]"
    sock "FOCUS_WINDOW $c"; full; strip_is "from full screen, alone: a workspace of its own again" "[a b] [c]* 3[n]"
    sock "MAXIMIZE_WINDOW $c"; full; strip_is "full screen over maximized: it stays" "[a b] 3[n] [c]*"
    full; strip_is "maximized still: it stays" "[a b] 3[n] [c]*" ;;
back)
    open a; open b; open c; A=$(place a) B=$(place b) C=$(place c)
    sock "MAXIMIZE_WINDOW $a"; strip_is "one of three" "[b c] [a]*"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "back, in view" "[a b c]*"; is "in the very tiles" "$(place a) $(place b) $(place c)" "$A $B $C"; is "focused" "$(focus)" a
    sock "MAXIMIZE_WINDOW $a"; sock "MAXIMIZE_WINDOW $b"; strip_is "two of three" "[c] [a] [b]*"
    sock "UNMAXIMIZE_WINDOW $a"; sock "UNMAXIMIZE_WINDOW $b"; strip_is "both back" "[a b c]*"
    sock "CLOSE_WINDOW $c"; sock "MAXIMIZE_WINDOW $a"; sock "MAXIMIZE_WINDOW $b"; strip_is "both of two: their workspace is gone" "[a] [b]*"
    sock "UNMAXIMIZE_WINDOW $b"; strip_is "one back" "[b]* [a]"; sock "UNMAXIMIZE_WINDOW $a"; strip_is "the other joins it" "[a b]*"
    open d; sock "MAXIMIZE_WINDOW $a"; sock "CLOSE_WINDOW $b"; sock "UNMAXIMIZE_WINDOW $a"; strip_is "one there has left: as a new one would" "[a d]*"
    sock "MAXIMIZE_WINDOW $a"; sock "FOCUS_WINDOW $d"; open e; strip_is "another opens there meanwhile" "[d e]* [a]"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "then on one of its own beside it" "[d e] [a]*"
    sock "FOCUS_WINDOW $e"; shifted 5; sock "FOCUS_WINDOW $e"; strip_is "alone on a numbered one" "[d] [a] 4[e]*"
    sock "MAXIMIZE_WINDOW $e"; strip_is "that goes" "[d] [a] [e]*"; sock "UNMAXIMIZE_WINDOW $e"; strip_is "and comes back with it" "[d] [a] 4[e]*" ;;
lost)
    for n in a b c d e; do open $n; done
    for n in e d c b a; do sock "INSERT_WORKSPACE_WITH_WINDOW 1 ${!n}"; done
    strip_is "one each" "[a]* [b] [c] [d] [e]"
    sock "FOCUS_WINDOW $b"; sock "FOCUS_WINDOW $d"; kill $pid_d; strip_is "closed: to the one used before it" "[a] [b]* [c] [e]"; is "which has the keyboard" "$(focus)" b
    sock "FOCUS_WINDOW $e"; sock "FOCUS_WINDOW $a"; sock "MINIMIZE_WINDOW $a"; strip_is "minimized: the same" "[b] [c] [e]*"
    sock "FOCUS_WINDOW $b"; q outputs move "$c" "$(q outputs | sed -n 's/^extra \([0-9]*\) .*/\1/p' | head -1)" >/dev/null; sleep 0.8; sock "FOCUS_WINDOW $e"; sock "FOCUS_WINDOW $c"; sock "FOCUS_WINDOW $b"
    strip_is "one on another monitor" "[b]* [e]"; open f; sock "INSERT_WORKSPACE_WITH_WINDOW 3 $f"; sock "FOCUS_WINDOW $b"; sock "FOCUS_WINDOW $c"; sock "FOCUS_WINDOW $f"
    kill $pid_f; strip_is "that was used before it: passed over" "[b]* [e]"
    super 4; open n; sock "FOCUS_WINDOW $e"; kill $pid_e; strip_is "to a numbered one too" "[b] 3[n]*"
    kill $pid_n; sleep 1; strip_is "a numbered one left empty stays in view" "[b] 3[]*"
    sock "FOCUS_WINDOW $b"; sleep 1; kill $pid_b; strip_is "none left here: what is beside it" ""; is "home" "$(q windows | python3 -c 'import json,sys; print(json.load(sys.stdin)["active"])')" 0 ;;
tray)
    open a; open b
    sock "MAXIMIZE_WINDOW $a"; sock "MINIMIZE_WINDOW $a"; sleep 0.6; strip_is "minimized: the view to the last used" "[b]*"
    sock "RESTORE_WINDOW $a"; strip_is "restored: maximized again" "[b] [a]*"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "back in its tiles after that" "[a b]*"
    sock "MAXIMIZE_WINDOW $a"; sock "MINIMIZE_WINDOW $a"; sleep 0.6; sock "UNMAXIMIZE_WINDOW $a"; sock "RESTORE_WINDOW $a"; strip_is "made ordinary in the tray" "[a b]*"
    sock "MINIMIZE_WINDOW $b"; sock "MAXIMIZE_WINDOW $a"; strip_is "its neighbour minimized" "[a]*"
    sock "RESTORE_WINDOW $b"; strip_is "that restored" "[b]* [a]"; sock "UNMAXIMIZE_WINDOW $a"; strip_is "together again" "[a b]*" ;;
opens)
    open a; open m PROBE_OPENS=max; strip_is "opens maximized" "[a] [m]*"; is "focused" "$(focus)" m
    sock "UNMAXIMIZE_WINDOW $m"; strip_is "to where it would have opened" "[a m]*"
    super 3; open n; sock "FOCUS_WINDOW $a"; open f PROBE_OPENS=full; strip_is "opens full screen" "[a m] 2[n] [f]*"
    kill "$pid_f"; sleep 1.5; strip_is "closed: the view to the window used last" "[a m]* 2[n]"; is "focused" "$(focus)" a
    sock "MAXIMIZE_WINDOW $a"; shifted 3; strip_is "Super+Shift+2: it stays" "[m] 2[n] [a]*"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "and comes back there" "[m] 2[a n]*" ;;
game)
    open a; open b; open g SteamAppId=7 PROBE_OPENS=full; strip_is "a game, full screen: its own workspace" "[a b] 11[g]*"
    sock "MAXIMIZE_WINDOW $a"; strip_is "an app's before it" "[b] [a]* 11[g]"
    super 12; strip_is "Super+- goes to the game" "[b] [a] 11[g]*"
    open h SteamAppId=8; strip_is "a newer game: the older's full screen to those" "[b] [a] [g] 11[h]*"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "back over all that" "[a b]* [g] 11[h]" ;;
esac
q fixed; q tiles; echo finished
"$core" msg quit >/dev/null
