#!/usr/bin/env bash
# Sound goes with what is on the screen as the core draws it (ms_host.place_share, libs/spatial/spatial/where.hpp), on a PipeWire of the
# test's own, a session a part:
#   drag     a tiled window carried: heard from the card, both its sides; dropped: from its tile
#   lag      a picture-in-picture window carried to and fro: how far its sound is behind it, and what it costs, moving and at rest
#   chrome   a real Chrome's picture-in-picture window: its page's sound is its, dragged, closed again
#   firefox  a real Firefox's
#   [SPLIT=1] [ONLY="drag lag chrome firefox"] scripts/probe/spatial_live.sh [PLUGIN.so]
# LAG_ONLY=1 STILLWATER_SPATIAL=OLD ... OLD.so: another build's lag, to compare (nothing is checked).
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    export STILLWATER_SPATIAL="${STILLWATER_SPATIAL:-$here/build/tools/spatial/stillwater-spatial}" fail=0
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")" tag="${LAG_ONLY:+old-}"
    for f in "$STILLWATER_SPATIAL" "$here/build/probe/key_probe"; do [ -x "$f" ] || { echo "no $f" >&2; exit 1; }; done
    parts="${ONLY:-drag lag chrome firefox}"; [ -n "${LAG_ONLY:-}" ] && parts=lag
    part() { (  # its sound server ends with it
        rig=$(mktemp -d /tmp/spatial-XXXX); . "$here/scripts/probe/pipewire_rig.sh"
        trap 'kill "${rig_pids[@]}" 2>/dev/null; wait 2>/dev/null; rm -rf "$rig"' EXIT
        export MYSHELL_CORE_HEADLESS=1920x1080
        SPATIAL_PART=$1 "$here/scripts/headless-shell.sh" -s true -n "spatial-live-$tag$1" -t 57 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1
    ) & }
    rm -rf /tmp/msc-spatial-live-"$tag"{drag,lag,chrome,firefox}/extra.log
    for p in $parts; do case $p in
        chrome) command -v google-chrome >/dev/null || { echo "SKIP no chrome"; continue; } ;;
        firefox) command -v firefox >/dev/null || { echo "SKIP no firefox"; continue; }
            snap list firefox >/dev/null 2>&1 && { echo "SKIP firefox is a snap: it can't run in a home of the test's own"; continue; } ;; esac
        part "$p"; done
    wait
    for p in $parts; do
        out="/tmp/msc-spatial-live-$tag$p/extra.log"; [ -e "$out" ] || continue
        grep -E '^(PASS|FAIL)' "$out" | sed "s/^..../& $p:/"
        grep -q '^FAIL' "$out" && fail=1
        grep -qx finished "$out" || { echo "FAIL $p: the run was cut off: $out"; fail=1; }
    done
    exit $fail
fi
export ROOT="$here"
exec python3 "$here/scripts/probe/spatial_live.py" "$SPATIAL_PART"
