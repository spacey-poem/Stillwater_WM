#!/bin/bash
# Runs the core headless with the interface layer and a shell, isolated from
# the live session, takes screenshots, and leaves everything in one folder.
#
#   scripts/headless-shell.sh [-w] [-S] [-t SECONDS] [-s SHELL] [-p PLUGIN.so] [-n NAME] [-C DIR] [-- CMD...]
#
#   -w  nested in a window on the current desktop instead of headless (the
#       same isolation otherwise; for looking and clicking yourself)
#   -S  the real system bus and PulseAudio server (for the plugin's
#       ui_service: UPower, NetworkManager, BlueZ, audio; read only unless
#       you send it actions). Only with -s true: no shell, so nothing else
#       in the run can change the machine's state through them. MPRIS stays
#       on the run's private session bus
#   -t  how long the run lasts (default 20); `timeout` ends it, nothing is
#       killed by name (the live session runs programs with the same names)
#   -s  an extra shell command, unsupervised (default none: the plugin's
#       supervisor starts the shell; another one would stack a second
#       strip, dock and popouts over the first)
#   -p  the plugin (default build/myshell/libmyshell-interface.so)
#   -n  the run's folder: /tmp/msc-NAME (short: Unix socket paths are limited)
#   -C  copied into the run's XDG_CONFIG_HOME first (settings to start from,
#       e.g. DIR/MyShell/TelemetryService.conf)
#   CMD run inside the session after the shell has had 6 s (e.g. a client)
#
# Screenshots: shot-<n>s.png every 5 s in the run's folder; layers.txt and
# settings.txt (msg plugin layers / settings) at 10 s. Logs: core.log
# (core + plugin), and an -s shell's own output in shell.log.
#
# Isolation (see the headless-testing notes): private XDG_RUNTIME_DIR (the
# live myshell-wm.sock stays untouched), temp HOME/XDG_* set on the private
# bus itself (D-Bus-activated services get them too), /usr/local activation
# files hidden, no system bus, no WAYLAND_DISPLAY/DISPLAY inherited, the
# split-components flag of the live session dropped, kbd-backlight stubbed.
# The live session's components list (MYSHELL_COMPONENTS_FILE) is dropped
# too: the shell comes from -s (default telemetry-service; -s true for none),
# unsupervised, never from the session you run this in.
set -euo pipefail

here="$(cd "$(dirname "$0")/.." && pwd)"
secs=20
shell_cmd="telemetry-service"
plugin="$here/build/stillwater/libstillwater-interface.so"
name="run"
backend="--headless"
host_display=""
seed=""
sysbus=""
while getopts "wSt:s:p:n:C:" o; do
    case "$o" in
    w) backend="--winit"
       host_display="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/${WAYLAND_DISPLAY:-wayland-0}" ;;
    S) sysbus=1 ;;
    t) secs="$OPTARG" ;;
    s) shell_cmd="$OPTARG" ;;
    p) plugin="$OPTARG" ;;
    n) name="$OPTARG" ;;
    C) seed="$OPTARG" ;;
    *) exit 2 ;;
    esac
done
shift $((OPTIND - 1))
if [ -n "$sysbus" ] && [ "$shell_cmd" != "true" ]; then
    echo "-S needs -s true (no shell on the real system bus)" >&2
    exit 2
fi
[ "${1:-}" = "--" ] && shift
extra="$*"

run="/tmp/msc-$name"
rm -rf "$run"
mkdir -m 700 -p "$run"/{home,config,state,cache,bin}
# Logs its calls (epoch seconds, arguments) to $run/kbd.log: the keyboard idle / media focus tests read it.
printf '#!/bin/sh\necho "$(date +%%s.%%N) $*" >>"$(dirname "$0")/../kbd.log"\nexit 0\n' >"$run/bin/kbd-backlight"
chmod +x "$run/bin/kbd-backlight"
[ -n "$seed" ] && cp -r "$seed"/. "$run/config/"

# What runs inside the session, once the core is up.
cat >"$run/inside.sh" <<'EOF'
#!/bin/bash
run="$1"; secs="$2"; extra="$3"
sleep 6
[ -n "$extra" ] && (bash -c "$extra" >"$run/extra.log" 2>&1 &)
t=5
while [ "$t" -lt "$secs" ]; do
    grim "$run/shot-${t}s.png" 2>>"$run/grim.log" || true
    if [ "$t" -eq 10 ]; then
        "$MSC_BIN" msg plugin layers >"$run/layers.txt" 2>&1
        "$MSC_BIN" msg plugin settings >"$run/settings.txt" 2>&1
    fi
    sleep 5
    t=$((t + 5))
done
EOF
chmod +x "$run/inside.sh"

echo "run folder: $run"
bus_env="DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent"
pulse_env="MSC_NO_PULSE=1"
if [ -n "$sysbus" ]; then
    bus_env="MSC_SYSTEM_BUS=1"
    pulse_env="PULSE_SERVER=unix:${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/pulse/native"
fi
# Screen capture is for listed clients only (users.rs): grim, which the shots use, is listed
# for this run (MYSHELL_CORE_CAPTURE_ALLOW, colon-separated; a caller's own comes first).
grim_bin=$(command -v grim || true)
capture_allow="${MYSHELL_CORE_CAPTURE_ALLOW:-}${grim_bin:+${MYSHELL_CORE_CAPTURE_ALLOW:+:}$(readlink -f "$grim_bin")}"
env -u WAYLAND_DISPLAY -u DISPLAY -u MYSHELL_SPLIT_COMPONENTS -u MYSHELL_COMPONENTS_FILE \
    HOME="$run/home" XDG_CONFIG_HOME="$run/config" XDG_STATE_HOME="$run/state" XDG_CACHE_HOME="$run/cache" \
    XDG_RUNTIME_DIR="$run" XDG_DATA_DIRS=/usr/share \
    STILLWATER_STATE_DIR="$run/machine-state" \
    MYSHELL_CORE_CAPTURE_ALLOW="$capture_allow" \
    "$bus_env" "$pulse_env" \
    PATH="$run/bin:$PATH" MSC_BIN="$here/target/release/stillwater-core" \
    ${host_display:+WAYLAND_DISPLAY="$host_display"} \
    RUST_LOG="${RUST_LOG:-info,plugin=debug,smithay=warn}" \
    QT_FORCE_STDERR_LOGGING=1 \
    timeout "$secs" dbus-run-session -- \
    "$here/target/release/stillwater-core" "$backend" --plugin "$plugin" \
    ${shell_cmd:+--shell "$shell_cmd >$run/shell.log 2>&1"} \
    -c "$run/inside.sh $run $secs '$extra'" >"$run/core.log" 2>&1 || true
echo "done: $(ls "$run"/shot-*.png 2>/dev/null | wc -l) screenshots"
