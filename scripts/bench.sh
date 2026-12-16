#!/usr/bin/env bash
# Drives a running myshell-core through a fixed set of scenes and prints
# the compositor's frame statistics for each: idle, window churn, workspace
# slides, three-finger swipes, the overview, glass windows, fractional scale,
# and every effect switched off in turn.
#
# Run it from inside the session (WAYLAND_DISPLAY / MYSHELL_CORE_SOCKET
# set), e.g. from a terminal in the preview:
#     scripts/bench.sh [windows] [seconds-per-phase]
set -euo pipefail

N=${1:-4}
SECS=${2:-4}
MSG=${MSG:-stillwater-core msg}
TERM_CMD=${TERM_CMD:-}
if [ -z "$TERM_CMD" ]; then
    for t in foot alacritty kitty weston-terminal xterm; do
        if command -v "$t" >/dev/null; then TERM_CMD=$t; break; fi
    done
fi

stats() {
    # One summary line per phase: fps, CPU ms avg/p99/max, blur ms.
    $MSG stats --reset | python3 -c '
import json, sys
s = json.loads(sys.stdin.read())["stats"]
print("%6.1f fps  cpu %6.2f ms avg  %6.2f p99  %6.2f max  blur %5.2f ms  (%d windows)" % (
    s["fps"], s["frame_ms"], s["frame_ms_p99"], s["frame_ms_max"], s["effects_ms"], s["windows"]))'
}

phase() {
    local name=$1
    shift
    printf '%-28s' "$name"
    $MSG stats --reset >/dev/null
    local end=$((SECONDS + SECS))
    while [ $SECONDS -lt $end ]; do
        "$@" >/dev/null 2>&1 || true
        sleep 0.6
    done
    stats
}

effects() { $MSG effects "$@" >/dev/null; }
noop() { :; }
ws_ping() { $MSG workspace 2; sleep 0.6; $MSG workspace 1; }
ov_ping() { $MSG overview; sleep 0.6; $MSG overview; }
# Three-finger swipes (vertical column: down the strip and back; 0.5 s each).
swipe_ping() { $MSG swipe 0 -220; sleep 0.9; $MSG swipe 0 220; sleep 0.3; }
scrub_ping() { $MSG swipe 300 0; sleep 0.9; $MSG swipe -300 0; sleep 0.3; }
tune() { $MSG tune "$@" >/dev/null; }
spawn_close() {
    $MSG spawn "$TERM_CMD"
    sleep 0.8
    local id
    id=$($MSG windows | python3 -c 'import json,sys; w=json.load(sys.stdin); print(max(x["id"] for x in w) if w else "")')
    [ -n "$id" ] && $MSG "{\"type\":\"close\",\"id\":$id}"
}

echo "myshell-core benchmark: $N windows, ${SECS}s per phase, terminal: $TERM_CMD"
effects blur=on shadows=on rounding=on bloom=on animations=on
for _ in $(seq "$N"); do $MSG spawn "$TERM_CMD" >/dev/null; sleep 0.4; done
sleep 2
$MSG stats >/dev/null; sleep 1.1

phase "idle"                 noop
phase "open + close windows" spawn_close
phase "workspace slides"     ws_ping
phase "overview in/out"      ov_ping
phase "3-finger swipes"      swipe_ping
phase "3-finger overview scrub" scrub_ping
first=$($MSG windows | python3 -c 'import json,sys; w=json.load(sys.stdin); print(min(x["id"] for x in w))')
$MSG "{\"type\":\"toggle_floating\",\"id\":$first}" >/dev/null
phase "floating glass + slides" ws_ping
$MSG "{\"type\":\"toggle_floating\",\"id\":$first}" >/dev/null
for e in blur shadows bloom rounding; do
    effects "$e=off"
    phase "overview, $e off"  ov_ping
    effects "$e=on"
done
tune glass=off
phase "slides, opaque windows" ws_ping
tune glass=on bloom=1.5
phase "slides, bloom 150%"   ws_ping
tune bloom=0.25 scale=1.5
sleep 1
phase "slides, scale 150%"   ws_ping
tune scale=1
sleep 1
effects animations=off
phase "workspaces, no animation" ws_ping
effects animations=on
