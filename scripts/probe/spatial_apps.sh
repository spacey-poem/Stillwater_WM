#!/usr/bin/env bash
# Sound follows its window, for our own apps, whose sound is mpv's (its PipeWire output names no process: audio_pulse.cpp asks the
# connection): the system's video player (at its corner, dragged, full screen, a reload), Files (a page's player; two windows), Music (beside
# another window, its window closed while it plays, opened again). On a PipeWire of the test's own, a session a part.
#   [SPLIT=1] [ONLY="film files music"] [JOBS=3] scripts/probe/spatial_apps.sh [PLUGIN.so]
# Needs stillwater-app, files-neo, stillwater-spatial, packages/{player,music}/build.sh, scripts/probe/build.sh, ffmpeg, python3 with gi.
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    export STILLWATER_SPATIAL="$here/build/tools/spatial/stillwater-spatial"
    for f in "$STILLWATER_SPATIAL" "$here/build/probe/window_probe" "$here/build/tools/app-host/stillwater-app" "$here/build/tools/files-neo/stillwater-files-neo" "$here/build/plugin-pkg/dev.stillwater."{player,music}/app.wasm; do
        [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")" fail=0
    part() { (  # its sound server ends with it
        rig=$(mktemp -d /tmp/spatial-XXXX); . "$here/scripts/probe/pipewire_rig.sh"
        trap 'kill "${rig_pids[@]}" 2>/dev/null; wait 2>/dev/null; rm -rf "$rig"' EXIT
        [ "$1" = files ] && export MYSHELL_CORE_HEADLESS=1920x1080  # (Files is too wide for half of less)
        SPATIAL_PART=$1 "$here/scripts/headless-shell.sh" -s true -n "spatial-apps-$1" -t 58 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1
    ) & }
    for p in ${ONLY:-film files music}; do
        while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-3}" ]; do wait -n; done
        part "$p"
    done
    wait
    for p in ${ONLY:-film files music}; do
        out="/tmp/msc-spatial-apps-$p/extra.log"
        grep -E '^(PASS|FAIL)' "$out" | sed "s/^..../& $p:/" || true
        grep -q '^FAIL' "$out" && fail=1
        grep -qx finished "$out" || { echo "FAIL $p: the run was cut off: $out"; fail=1; }
    done
    exit $fail
fi
export ROOT="$here"
exec python3 "$here/scripts/probe/spatial_apps.py" "$SPATIAL_PART"
