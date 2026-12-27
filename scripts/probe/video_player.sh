#!/usr/bin/env bash
# The system's video player (packages/player in stillwater-app, tools/app-host/player.*, the PiP role's films) as apps use it,
# headless: started by D-Bus, its window's place and shape, the keyboard staying with the app one is in, clicks, the seek bar, the
# app's buttons, moving and resizing, small windows, a queue, full screen and its keys, an interface reload under a playing film, another shape, a new
# owner, the owner gone, a player that dies, the process ending by itself, the system's
# media controls (MPRIS), a package that isn't the system's, no package.
#   scripts/probe/video_player.sh [PLUGIN.so]      (SPLIT=1, ONLY="window full small life mpris")
# Needs target/release/{stillwater-core,libstillwater_wasm.so}, stillwater-app, packages/player/build.sh, ffmpeg, python3 with gi and
# PIL, build/probe/key_probe. Pictures: /tmp/msc-video-player-*/*.png.
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    # Its parts in sessions of their own, side by side.
    fail=0
    for part in ${ONLY:-window full small life mpris}; do
        (VIDEO_PART=$part MYSHELL_CORE_HEADLESS=1280x720 STILLWATER_PLAYER_IDLE_S=3 "$here/scripts/headless-shell.sh" -s true -n "video-player-$part" -t 75 \
            -p "$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")" -- "$(realpath "$0")" >/dev/null 2>&1) &
    done
    wait
    for part in ${ONLY:-window full small life mpris}; do
        out="/tmp/msc-video-player-$part/extra.log"
        grep -E '^(PASS|FAIL)' "$out" || true
        grep -q '^FAIL' "$out" && fail=1
        grep -qx finished "$out" || { echo "FAIL the run was cut off: $out"; fail=1; }
    done
    exit $fail
fi
exec python3 "$here/scripts/probe/video_player.py" "$here" "$MSC_BIN" "$VIDEO_PART"
