#!/usr/bin/env bash
# Touchscreens (crates/compositor/src/touch.rs, touch_areas.rs) and pens (pen.rs), headless, with `msg touch` and `msg pen` as the hand. Sessions side by side:
#   pointer  an app that only knows a pointer: tap, double tap, held, held and dragged, scrolled and thrown, two fingers, three
#   native   one that knows touch gets the fingers; its window moved by one; its pop-up; a swipe over it
#   ours     Settings: a slider and the title bar at once, the page scrolled, a slider passed upwards
#   shell    the desktop's menu, the launcher, workspaces and the overview by three fingers, a slider in a popout, a card over all
#   edge     a bar hidden by a maximized window drawn out of the edge by a finger: top, bottom, left; it stays, goes back, goes after its popout
#   lock     three fingers do nothing there, a tap does
#   pen      an app that knows pens gets it all, one that doesn't gets a mouse; fingers don't count meanwhile
#   feel     Settings > Mouse & touchpad > Pen: each choice, and what the pen does then
# Pictures: /tmp/msc-touch-*/
#   [DARK=1] [SPLIT=1] [ONLY="pointer native ours shell edge lock pen feel"] scripts/probe/touch.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    export MYSHELL_LOCK_BIN="$here/build/tools/lock/stillwater-lock" STILLWATER_LOCK_THEMES="$here/crates/lock-view/themes" STILLWATER_LOCK_TEST_PASSWORD=right
    export STILLWATER_LOCK_VIEW="$here/target/release/stillwater-lock-view"
    all=${ONLY:-pointer native ours shell edge lock pen feel}
    for s in $all; do
        TOUCH_PART=$s "$here/scripts/headless-shell.sh" -s true -n "touch-$s" -t 75 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for s in $all; do
        out="/tmp/msc-touch-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
[ -z "${DARK:-}" ] || "$MSC_BIN" msg plugin dark on >/dev/null
if [[ "$TOUCH_PART" = ours || "$TOUCH_PART" = feel ]]; then
    export PYTHONDONTWRITEBYTECODE=1
    gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
    /usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
    "$here/build/tools/settings/stillwater-settings" --page pointer >"$HOME/app.log" 2>&1 &
    sleep 2.5
fi
python3 "$here/scripts/probe/touch.py" "$TOUCH_PART" "$here" "$(dirname "$HOME")" && echo finished
"$MSC_BIN" msg quit
