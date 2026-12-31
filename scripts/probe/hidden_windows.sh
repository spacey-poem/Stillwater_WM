#!/usr/bin/env bash
# A window nobody sees costs nothing: minimized (the interface flies it and leaves it transparent) or on another workspace it
# gets no frame callbacks, and what it commits by itself makes the core draw nothing; shown again it goes on at once. Headless.
#   scripts/probe/hidden_windows.sh [PLUGIN.so]        SPLIT=1: the interface in its own process
# Needs target/release/stillwater-core, build/plugin/stillwater, build/probe/frame_probe (scripts/probe/build.sh).
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" hidden-windows 45 true "$@"
cd "$XDG_RUNTIME_DIR" || exit 1
wm() { python3 "$here/scripts/probe/sock.py" 0.3 "$*" >/dev/null; }
win() { "$core" msg plugin windows | python3 -c 'import json, sys
j = json.load(sys.stdin)
for w in j["minimized"]: print(w["id"], "minimized")
for s in j["workspaces"]:
    for w in s["windows"]: print(w["id"], "shown")'; }
# How many callbacks its last whole second had
callbacks() { grep -o '^cb/s [0-9]*' "$1" | tail -1 | grep -o '[0-9]*'; }
frames() { "$core" msg stats | python3 -c 'import json, sys; print(round(json.load(sys.stdin)["stats"]["fps"]))'; }
sleep 5
for kind in paced own-clock; do
    if [ $kind = own-clock ]; then export PROBE_TIMER=1; fi
    "$here/build/probe/frame_probe" 60 >$kind.txt & p=$!
    sleep 3.5
    id="$(win | awk '{print $1; exit}')"
    has "$kind: shown, it is paced" '^[3-9][0-9]$' "$(callbacks $kind.txt)"
    wm "MINIMIZE_WINDOW $id"; sleep 4
    has "$kind: minimized" minimized "$(win)"
    has "$kind: minimized, no callbacks" '^0?$' "$(callbacks $kind.txt)"
    "$core" msg stats --reset >/dev/null; sleep 2; has "$kind: minimized, the core draws nothing for it" '^[0-5]$' "$(frames)"
    wm "RESTORE_WINDOW $id"; sleep 2.5
    has "$kind: back, it goes on" '^[3-9][0-9]$' "$(callbacks $kind.txt)"
    kill $p; wait $p 2>/dev/null; sleep 1
done
echo finished
