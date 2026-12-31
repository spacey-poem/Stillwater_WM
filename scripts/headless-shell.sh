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
#   -p  the plugin (default build/plugin/stillwater/libstillwater-interface.so); there must be one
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
# Started from a terminal of a running session: `msg` would go to that session's core (its `quit` too), not to this one's.
unset MYSHELL_CORE_SOCKET
# Nor is it one of several people's, as the session it is started from may be. MYSHELL_TEST_PERSON=1: it is.
unset STILLWATER_PERSON; [ -z "${MYSHELL_TEST_PERSON:-}" ] || export STILLWATER_PERSON=1

here="$(cd "$(dirname "$0")/.." && pwd)"
secs=20
shell_cmd="telemetry-service"
plugin="$here/build/plugin/stillwater/libstillwater-interface.so"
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
# A session that was killed leaves its document portal's and gvfs's mounts: dead, and in the way.
awk -v r="$run/" 'index($2, r) == 1 {print $2}' /proc/mounts | while read -r m; do fusermount3 -uz "$m" || true; done
rm -rf "$run"
# The core runs without an interface as well: a probe would test nothing and say it went fine. (After the last run's answers
# are gone; "FAIL": scripts/probe/all.sh counts it, also from a probe that goes on.)
[ -f "$plugin" ] || { echo "FAIL no interface layer at $plugin (cmake --build build --target stillwater-interface)" >&2; exit 2; }
mkdir -m 700 -p "$run"/{home,config,state,cache,bin}
# Logs its calls (epoch seconds, arguments) to $run/kbd.log: the keyboard idle / media focus tests read it.
printf '#!/bin/sh\necho "$(date +%%s.%%N) $*" >>"$(dirname "$0")/../kbd.log"\nexit 0\n' >"$run/bin/kbd-backlight"
chmod +x "$run/bin/kbd-backlight"
# The interface stops and finds its own helpers by account (policy/languages.cpp: pkill/pgrep -f -u UID PATTERN): here
# only those of this run, never the live session's.
for tool in pkill pgrep; do
    cat >"$run/bin/$tool" <<STUB
#!/bin/bash
[ "\$1 \$2" = "-f -u" ] || exec $(command -v $tool) "\$@"
rc=1
for p in \$($(command -v pgrep) "\$@"); do
    tr '\0' '\n' <"/proc/\$p/environ" 2>/dev/null | grep -qx "XDG_RUNTIME_DIR=$run" || continue
    rc=0; if [ $tool = pkill ]; then kill "\$p"; else echo "\$p"; fi
done
exit \$rc
STUB
    chmod +x "$run/bin/$tool"
done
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
bus_env="DBUS_SYSTEM_BUS_ADDRESS=${MSC_BUS:-unix:path=/nonexistent}"  # MSC_BUS: a stand-in of the probe's own
pulse_env="MSC_NO_PULSE=1"
if [ -n "$sysbus" ]; then
    bus_env="MSC_SYSTEM_BUS=1"
    pulse_env="PULSE_SERVER=unix:${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/pulse/native"
fi
# Screen capture is for listed clients only (users.rs): grim, which the shots use, is listed
# for this run (MYSHELL_CORE_CAPTURE_ALLOW, colon-separated; a caller's own comes first).
grim_bin=$(command -v grim || true)
capture_allow="${MYSHELL_CORE_CAPTURE_ALLOW:-}${grim_bin:+${MYSHELL_CORE_CAPTURE_ALLOW:+:}$(readlink -f "$grim_bin")}"
# Input methods and virtual keyboards likewise (MYSHELL_CORE_INPUT_ALLOW): autocorrect, built or installed.
input_allow="${MYSHELL_CORE_INPUT_ALLOW:-}:$here/build/tools/autocorrect/myshell-autocorrect:$here/build/cpp-install/tools/autocorrect/myshell-autocorrect:/usr/local/bin/myshell-autocorrect"
# The drivers' compiled shaders are kept over runs (12 s of each start on NVIDIA else, out of -t). They
# go by the shader's text: a changed one is compiled again. A copy each, as NVIDIA's cache serves one
# process at a time; a run that had to compile gives its own back below. Fine to delete.
kept="${MSC_SHADER_CACHE:-$here/build/probe/shader-cache}"
shaders="$run/shader-cache"
cp -r "$kept" "$shaders" 2>/dev/null || mkdir -p "$shaders"
# SPLIT=1: the interface in a process of its own (plugin/split; built by cmake -S plugin/split -B build/split).
split_env="MSC_SPLIT=0"
if [ -n "${SPLIT:-}" ]; then
    split_dir="${SPLIT_DIR:-$here/build/split}"
    # What the interface starts from its own folder (besideCore), as installed.
    for p in target/release/stillwater-capture target/release/stillwater-pictures; do
        [ -e "$split_dir/${p##*/}" ] || ln -sfn "$here/$p" "$split_dir/${p##*/}" || true  # (sessions side by side)
    done
    export STILLWATER_INTERFACE="$(readlink -f "$plugin")" STILLWATER_INTERFACE_HOST="${HOSTILE_EXE:-$split_dir/stillwater-interface}"
    plugin="$split_dir/librelay.so"
    split_env="MSC_SPLIT=1"
fi
# The system's video player as installed (packages/player): a system package, started by D-Bus when something is played
# (MSC_NO_PLAYER=1: a machine without it).
player_pkg="$here/build/plugin-pkg/dev.stillwater.player"
if [ -f "$player_pkg/app.wasm" ] && [ -z "${MSC_NO_PLAYER:-}" ]; then
    mkdir -p "$run/player-pkg" "$run/dbus-1/services"
    cp -r "$player_pkg" "$run/player-pkg/"
    export STILLWATER_SYSTEM_PLUGINS="${STILLWATER_SYSTEM_PLUGINS:+$STILLWATER_SYSTEM_PLUGINS:}$run/player-pkg"
    cat >"$run/bin/start-player" <<STUB
#!/bin/bash
# (A session's setup tells D-Bus of its display; here nobody does.)
for s in "$run"/wayland-?; do [ -S "\$s" ] && export WAYLAND_DISPLAY="\${s##*/}"; done
export STILLWATER_WASM_LIB="\${STILLWATER_WASM_LIB:-$here/target/release/libstillwater_wasm.so}"
exec "$here/build/tools/app-host/stillwater-app" dev.stillwater.player player >>"$run/player.log" 2>&1
STUB
    chmod +x "$run/bin/start-player"
    printf '[D-BUS Service]\nName=org.myshell.Player\nExec=%s\n' "$run/bin/start-player" >"$run/dbus-1/services/org.myshell.Player.service"
fi
# The sound engine as installed (packages/spatial), when it is built.
if [ -f "$here/build/plugin-pkg/dev.stillwater.spatial/spatial.wasm" ] && [ -n "${STILLWATER_SPATIAL:-}" ]; then
    mkdir -p "$run/spatial-pkg"
    cp -r "$here/build/plugin-pkg/dev.stillwater.spatial" "$run/spatial-pkg/"
    export STILLWATER_SYSTEM_PLUGINS="${STILLWATER_SYSTEM_PLUGINS:+$STILLWATER_SYSTEM_PLUGINS:}$run/spatial-pkg"
fi
# STILLWATER_STORAGE_DIR: apps' storage and keys are the run's own, never asked of this machine's stillwater-storaged.
# MYSHELL_NO_SHELL: as the session has it (no old Qt shell, so the interface draws the bar), whatever started this.
env -u WAYLAND_DISPLAY -u DISPLAY -u MYSHELL_SPLIT_COMPONENTS -u MYSHELL_COMPONENTS_FILE \
    HOME="$run/home" XDG_CONFIG_HOME="$run/config" XDG_STATE_HOME="$run/state" XDG_CACHE_HOME="$run/cache" \
    XDG_RUNTIME_DIR="$run" XDG_DATA_DIRS=/usr/share \
    STILLWATER_NET_SOCKET="${STILLWATER_NET_SOCKET:--}" STILLWATER_STATE_DIR="$run/machine-state" STILLWATER_STORAGE_DIR="${STILLWATER_STORAGE_DIR:-$run/app-storage}" \
    MYSHELL_NO_SHELL="${MYSHELL_NO_SHELL-1}" \
    MYSHELL_CORE_CAPTURE_ALLOW="$capture_allow" \
    MYSHELL_CORE_INPUT_ALLOW="$input_allow" \
    "$bus_env" "$pulse_env" "$split_env" \
    __GL_SHADER_DISK_CACHE_PATH="$shaders" MESA_SHADER_CACHE_DIR="$shaders" \
    PATH="$run/bin:$PATH" MSC_BIN="${MSC_CORE:-$here/target/release/stillwater-core}" \
    ${host_display:+WAYLAND_DISPLAY="$host_display"} \
    RUST_LOG="${RUST_LOG:-info,plugin=debug,smithay=warn}" \
    QT_FORCE_STDERR_LOGGING=1 \
    timeout "$secs" dbus-run-session -- \
    "${MSC_CORE:-$here/target/release/stillwater-core}" "$backend" --plugin "$plugin" \
    ${shell_cmd:+--shell "$shell_cmd >$run/shell.log 2>&1"} \
    -c "$run/inside.sh $run $secs '$extra'" >"$run/core.log" 2>&1 || true
if grep -qE 'effect shaders compiled in [0-9.]+s' "$run/core.log"; then  # (seconds, not ms)
    mkdir -p "$(dirname "$kept")"
    if cp -r "$shaders" "$kept.$$" 2>/dev/null; then
        mv "$kept" "$kept.$$.old" 2>/dev/null || true
        mv -T "$kept.$$" "$kept" 2>/dev/null || rm -rf "$kept.$$"
        rm -rf "$kept.$$.old"
    fi
fi
rm -rf "$shaders"
echo "done: $(ls "$run"/shot-*.png 2>/dev/null | wc -l) screenshots"
