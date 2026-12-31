#!/usr/bin/env bash
# How windows go between their tile (or where they float), maximized and full screen, with several windows on several
# workspaces, headless: where each is on the screen in every frame (the core's MYSHELL_CORE_HEADLESS_TRACE), not pictures.
#   tiled1 float1 ssd1 row1   maximized and full screen, there and back: alone, from a number, one over the other, turned
#                             round half-way (float: full UI mode, ssd: with our titlebars, row: the strip runs across)
#   tiled2 float2 ssd2 row2   out of view, the view on its way or sent elsewhere meanwhile, several at once, the tray
#   wild1 wild2 fwild1        any of it in any order, any time apart (SEED=N)
#   s-...                     any of them with the interface in a process of its own (needs build/split)
# What is asked of each frame, and how a line of it reads: window_flights.py. A session each, side by side.
#   [ONLY="tiled1 s-float2"] [JOBS=4] scripts/probe/window_flights.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ] && [ -z "${PART:-}" ]; then
    out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
    parts="${ONLY:-tiled1 tiled2 float1 float2 ssd1 ssd2 row1 row2 wild1 wild2 fwild1 s-tiled1 s-tiled2 s-float2 s-wild1 s-fwild1}"
    for p in $parts; do
        while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do sleep 0.3; done
        PART=$p "$0" "$@" >"$out/$p" 2>&1 || touch "$out/$p.failed" &
    done; wait
    for p in $parts; do sed "s/^/[$p] /" "$out/$p"; done
    ! ls "$out"/*.failed >/dev/null 2>&1; exit
fi
export PART MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1280x800}"
if [ -z "${MSC_BIN:-}" ]; then
    [[ $PART != s-* ]] || export SPLIT=1
    export MYSHELL_CORE_HEADLESS_TRACE="/tmp/msc-flights-$PART.trace"
fi
. "$here/scripts/probe/in_session.sh" "flights-$PART" 110 true "$@"
for i in $(seq 60); do "$core" msg plugin status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 0.5
python3 "$here/scripts/probe/window_flights.py" "$PART" "$here" "$core"
echo finished
"$core" msg quit >/dev/null
