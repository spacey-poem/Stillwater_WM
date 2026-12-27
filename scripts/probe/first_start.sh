#!/usr/bin/env bash
# An account's first session, headless, from a staged install: the installed session script itself
# (stillwater-session) with an empty home, then a second login over what the first one left.
#   a  the plugin loads, settingsd and Files run
#   b  data/defaults' look is in TelemetryService.conf, [Time] format with it
#   c  the top bar is the layout in force
#   d  a wallpaper is generated and set, and the palette made from it, light
#   e  the second login changes none of the settings and makes no second wallpaper
# No system bus, idle daemon or backlight: nothing reaches the machine or the session you run it in.
#   ./install.sh --stage build/stage && scripts/probe/first_start.sh [STAGE/usr/local]
# Files in /tmp/msc-first-start: first.png, second.png, answers.txt, the session logs.
set -uo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
prefix="$(cd "${1:-$root/build/stage/usr/local}" && pwd)" || exit 1
[ -x "$prefix/bin/stillwater-session" ] || { echo "no $prefix/bin/stillwater-session (./install.sh --stage build/stage)" >&2; exit 1; }
run=/tmp/msc-first-start
rm -rf "$run"
mkdir -p "$run"/{home,bin,shots} && mkdir -m 700 "$run/r"
for b in kbd-backlight screen-backlight; do printf '#!/bin/sh\nexit 1\n' >"$run/bin/$b"; done
printf '#!/bin/sh\nexit 1\n' >"$run/bin/systemctl"
chmod +x "$run"/bin/*
conf="$run/home/.config/MyShell/TelemetryService.conf"
fails=0
check() { local n=$1; shift; if eval "$@"; then echo "PASS $n"; else echo "FAIL $n ($*)"; fails=$((fails + 1)); fi; }
ini() { awk -v s="[$1]" -v k="$2" '/^\[/ { in_s = $0 == s } in_s && index($0, k "=") == 1 { print substr($0, length(k) + 2); exit }' "$conf"; }
envs=(HOME="$run/home" USER="$(id -un)" LOGNAME="$(id -un)" LANG="${LANG:-C.UTF-8}" PATH="$run/bin:$prefix/bin:/usr/bin:/bin"
    XDG_RUNTIME_DIR="$run/r" XDG_DATA_DIRS="$prefix/share:/usr/share" DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent
    STILLWATER_STATE_DIR="$run/machine-state" STILLWATER_CORE_BACKEND=headless MYSHELL_CORE_HEADLESS_SHOTS="$run/shots"
    MYSHELL_NO_IDLE=1 RUST_LOG=info,smithay=warn)
msg() { env -i "${envs[@]}" WAYLAND_DISPLAY="$sock" timeout 5 "$prefix/bin/stillwater-core" msg "$@" 2>&1; }

# (One by one: Files' own /proc is closed, its parent's isn't.)
mine() { local p; for p in $(pgrep -f "$1"); do grep -qzs "^XDG_RUNTIME_DIR=$run/r\$" "/proc/$p/environ" && echo "$p"; done; }
session() { # NAME SECONDS: a login that lasts that long after the plugin is up; its screenshot
    env -i "${envs[@]}" setsid timeout 150 "$prefix/bin/stillwater-session" </dev/null >/dev/null 2>&1 &
    local pid=$! status="" core=""
    sock=""
    for _ in $(seq 60); do
        sleep 1
        sock="$(cd "$run/r" && ls wayland-* 2>/dev/null | grep -v '\.lock$' | head -n1)"
        [ -n "$sock" ] || continue
        status="$(msg plugin status)"
        [[ $status == *"loaded: true"* ]] && break
    done
    check "$1-plugin" '[[ $status == *"loaded: true"* ]]'
    sleep "$2"
    msg plugin settings >"$run/$1.settings.txt"
    msg plugin layers >"$run/$1.layers.txt"
    # This run's processes by its own runtime folder, never by name alone.
    for c in stillwater-settingsd stillwater-files-neo; do
        check "$1-$c" '[ -n "$(mine "$c")" ]'
    done
    touch "$run/shots/shot"
    sleep 3
    mv "$run"/shots/*.png "$run/$1.png" 2>/dev/null
    check "$1-screenshot" "[ -s $run/$1.png ]"
    kill -TERM -- "-$pid" 2>/dev/null
    for _ in $(seq 20); do kill -0 -- "-$pid" 2>/dev/null || break; sleep 0.5; done
    kill -KILL -- "-$pid" 2>/dev/null
    cp "$run/home/.local/state/stillwater-core/session.log" "$run/$1.log" 2>/dev/null
    rm -rf "$run/r" && mkdir -m 700 "$run/r"
}

{
    session first 45
    missing=""
    section=""
    while IFS= read -r l; do
        case "$l" in
            \[*) section="${l:1:-1}" ;;
            *=*) [ "$(ini "$section" "${l%%=*}")" = "${l#*=}" ] || missing="$missing $section/${l%%=*}" ;;
        esac
    done <"$prefix/share/stillwater-core/defaults/TelemetryService.conf"
    check look '[ -z "$missing" ]'
    check clock '[[ "$(ini Time format)" == 12h || "$(ini Time format)" == 24h ]]'
    check layout 'grep -q "^$(id -u) topbar compact" "$run/home/.config/stillwater/shell_layout.conf"'
    wall="$(ini Desktop wallpaperPath | tr -d '"')"
    check wallpaper '[ -s "$wall" ]'
    theme="$run/home/.config/stillwater/app_theme.json"
    check light 'grep -q "\"isDarkMode\": *false" "$theme"'
    check palette 'grep -q "\"wallpaperSeedColor\"" "$theme"'
    cp "$conf" "$run/first.conf"
    made="$(ls "$run/home/.local/share/stillwater/wallpapers" | wc -l)"

    session second 12
    check second-settings 'diff <(sort "$run/first.conf") <(sort "$conf")'
    check second-wallpaper '[ "$(ls "$run/home/.local/share/stillwater/wallpapers" | wc -l)" = "$made" ]'
    check no-crash '! grep -E "panicked at|Segmentation fault|undefined symbol|error while loading shared" "$run"/*.log'
    echo "$fails failure(s)"
} 2>&1 | tee "$run/answers.txt"
grep -q '^0 failure' "$run/answers.txt"
