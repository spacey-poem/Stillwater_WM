#!/usr/bin/env bash
# A plugin's app by keyboard alone and on the accessibility bus (tools/app-host/reach.*, docs/plugins.md "Keyboard and screen readers"),
# headless: Music, on a library made here. Four sessions side by side: read (what a screen reader finds: names, what plays, presses, the menu,
# a slider), keys (Tab, F6, arrows, a list longer than the window), menu (a row's menu, the app's own keys, a dialog, the folder picker), install (the installer). DARK=1.
# Pictures: /tmp/msc-pa11y-*/ka-*.png. Needs ffmpeg and packages/music/build.sh.
#   [ONLY="read keys menu install"] [SPLIT=1] scripts/probe/plugin_a11y.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
pkg="$here/build/plugin-pkg/dev.stillwater.music"
if [ -z "${MSC_BIN:-}" ]; then
    [ -f "$pkg/app.wasm" ] || { echo "no $pkg (packages/music/build.sh)" >&2; exit 1; }
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    seed="$(mktemp -d)"
    trap 'rm -rf "$seed"' EXIT
    ff() { ffmpeg -nostdin -loglevel error -y "$@"; }
    ff -f lavfi -i "sine=frequency=330:duration=20" "$seed/tone.mp3"
    mkdir -p "$seed/Music/Long Way" "$seed/Music/Paper Boats"
    for n in $(seq -w 1 40); do  # one list longer than the window
        if [ "$n" -le 34 ]; then album="Long Way" artist="Aurora Lanes" t=$((10#$n)); else album="Paper Boats" artist="The Harbour" t=$((10#$n - 34)); fi
        ff -i "$seed/tone.mp3" -c copy -metadata title="Song $n" -metadata artist="$artist" -metadata album="$album" -metadata track=$t "$seed/Music/$album/$n.mp3" &
        [ $((10#$n % 4)) = 0 ] && wait
    done
    export A11Y_SEED="$seed" STILLWATER_APP_BIN="$here/build/tools/app-host/stillwater-app"
    for s in ${ONLY:-read keys menu install}; do
        A11Y_PART=$s "$here/scripts/headless-shell.sh" -s true -n "pa11y-$s" -t 80 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for s in ${ONLY:-read keys menu install}; do
        out="/tmp/msc-pa11y-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
export STILLWATER_A11Y_DEBUG=3000 PYTHONDONTWRITEBYTECODE=1 STILLWATER_MEDIA_AO=null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
if [ -n "${DARK:-}" ]; then
    mkdir -p "$XDG_CONFIG_HOME/MyShell"
    sed 's/^lastDarkMode=.*/lastDarkMode=true/' "$here/data/defaults/TelemetryService.conf" >"$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
    "$MSC_BIN" msg plugin dark on >/dev/null
fi
cp -r "$A11Y_SEED/Music" "$HOME/Music"
mkdir -p "$XDG_CONFIG_HOME/stillwater"
printf '{"enabled": {"dev.stillwater.music": {"permissions": ["files", "media"], "folders": {"music": {"path": "%s", "access": "read"}}}}}\n' "$HOME/Music" >"$XDG_CONFIG_HOME/stillwater/plugins.json"
if [ "$A11Y_PART" = install ]; then
    "$STILLWATER_APP_BIN" --install "$pkg/../Music.swapp" >"$HOME/app.log" 2>&1 &
    sleep 1
else
    "$here/build/libs/plugins/stillwater-pkg" install "$pkg/../Music.swapp" >/dev/null
    "$STILLWATER_APP_BIN" dev.stillwater.music music >"$HOME/app.log" 2>&1 &
    for _ in $(seq 60); do grep -q "scan done" "$HOME/app.log" && break; sleep 0.2; done
fi
python3 "$here/scripts/probe/plugin_a11y.py" "$A11Y_PART" "$(dirname "$HOME")" && echo finished
"$MSC_BIN" msg quit
