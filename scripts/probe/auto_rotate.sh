#!/usr/bin/env bash
# The screen turning with the machine (glue/rotation_glue.cpp), headless, on a made-up accelerometer with two axes:
#   turn     when it turns and when not: folded or not, a touchscreen, flat, always, never; what was chosen in Settings stays
#   held     the bar's shortcut holds it; a sensor put right (upright, mirrored); a reload while turned
#   lock     turned while locked
#   proxy    no sensor of the kernel's: iio-sensor-proxy (a stand-in) is asked, and let go again
#   settings the Rotation card, live
#   hand     no sensor: the shortcut's menu, turned by hand and back, its keys, Settings' choice; a sensor that comes later; what
#            the menu offers while it turns by itself
# Pictures in /tmp/msc-rotate-<part>/.
#   [DARK=1] [SPLIT=1] [ONLY="turn held lock proxy settings hand"] scripts/probe/auto_rotate.sh [PLUGIN.so]
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="${1:-$here/build/plugin/stillwater/libstillwater-interface.so}"
    export MYSHELL_LOCK_BIN="$here/build/tools/lock/stillwater-lock" STILLWATER_LOCK_THEMES="$here/crates/lock-view/themes" STILLWATER_LOCK_TEST_PASSWORD=right
    export STILLWATER_LOCK_VIEW="$here/target/release/stillwater-lock-view" MYSHELL_BRIGHTNESS_INTERNAL=headless
    all=${ONLY:-turn held lock proxy settings hand}
    work="$(mktemp -d)"; trap 'kill $(jobs -p) 2>/dev/null; rm -rf "$work"' EXIT
    mkdir -p "$work/seed/MyShell" "$work/seed/myshell" "$work/seed/stillwater"
    printf '[TopBar]\nquickPins="[\\"clipboard\\",\\"rotation\\"]"\n' >"$work/seed/MyShell/TelemetryService.conf"
    n=0
    for a in rotate_left_up rotate_upside_down rotate_right_up rotate_upright rotation_auto; do
        printf 'super 0x%x %s\n' $((0xffbe + n++)) $a  # Super+F1 on
    done | tee "$work/seed/myshell/shortcuts.conf" >"$work/seed/stillwater/shortcuts.conf"
    for s in $all; do
        rm -rf "/tmp/msc-rotate-$s"; mkdir -p "$work/$s/iio" "$work/$s/udev"
        bus="unix:path=/nonexistent"
        if [ "$s" = proxy ]; then
            bus="unix:path=$work/$s/bus"
            dbus-daemon --session --nofork --address="$bus" >/dev/null 2>&1 &
            for _ in $(seq 30); do [ -S "$work/$s/bus" ] && break; sleep 0.1; done
            DBUS_SYSTEM_BUS_ADDRESS="$bus" "${GI_PYTHON:-python3}" "$here/scripts/probe/sensor_proxy.py" "$work/$s/side" "$work/$s/claimed" &
            sleep 0.7
        elif [ "$s" != hand ]; then
            d="$work/$s/iio/iio:device0"; mkdir -p "$d"
            echo made-up >"$d/name"; echo 0 >"$d/in_accel_x_raw"; echo -1000 >"$d/in_accel_y_raw"; echo 0.0098 >"$d/in_accel_scale"
        fi
        ROTATE_PART=$s ROTATE_WORK="$work/$s" STILLWATER_IIO_DEVICES="$work/$s/iio" STILLWATER_UDEV_DATA="$work/$s/udev" MSC_BUS="$bus" \
            "$here/scripts/headless-shell.sh" -s true -C "$work/seed" -n "rotate-$s" -t 58 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
        pids+=" $!"
        while [ "$(for p in $pids; do kill -0 "$p" 2>/dev/null && echo; done | wc -l)" -ge 3 ]; do sleep 0.3; done
    done
    wait $pids
    bad=0
    for s in $all; do
        out="/tmp/msc-rotate-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
[ -z "${DARK:-}" ] || "$MSC_BIN" msg plugin dark on >/dev/null
export PYTHONDONTWRITEBYTECODE=1
python3 "$here/scripts/probe/auto_rotate.py" "$ROTATE_PART" "$here" "$(dirname "$HOME")" "$ROTATE_WORK" && echo finished
"$MSC_BIN" msg quit
