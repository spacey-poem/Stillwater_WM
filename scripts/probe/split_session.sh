#!/usr/bin/env bash
# The installed session with the interface in a process of its own (as shipped; `interface=core` in core-session.conf is the old way;
# docs/split-plan.md stage 5), headless, from a staged install, by the session script itself:
#   up      the relay is what the core loads, the process runs, settingsd and Files too; the mark goes after 20 s
#   crash   the process killed: another takes its place, settingsd, Files and an open window stay
#   update  an install over the running session (scripts/install-tree.sh): taken up in place, nothing else ends
#   refused an update whose relay wants a newer core than the one that runs: the old relay goes on, with the program it
#           started with and the new interface
#   mark    a sign-in that never came up: the next one is the old way, says so, and the one after tries again
#   files   without the relay installed: the old way, and it is said
#   off     with interface=core: the old way
# No system bus, idle daemon or backlight: nothing reaches the machine or the session you run it in.
#   ./install.sh --stage build/stage && [ONLY="up crash"] scripts/probe/split_session.sh [STAGE]
# Files in /tmp/msc-split-session: answers.txt, the session logs (NAME.log), NAME.png.
set -uo pipefail
# Started from a terminal of a running session: `msg` would go to that session's core (its `quit` too), not to this one's.
unset MYSHELL_CORE_SOCKET
root="$(cd "$(dirname "$0")/../.." && pwd)"
stage="$(cd "${1:-$root/build/stage}" && pwd)" || exit 1
[ -x "$stage/usr/local/bin/stillwater-interface" ] || { echo "no stillwater-interface in $stage (./install.sh --stage build/stage)" >&2; exit 1; }
run=/tmp/msc-split-session
rm -rf "$run"
mkdir -p "$run"/{home/.config/stillwater,bin,shots} && mkdir -m 700 "$run/r"
# A copy of its own, to install over.
cp -a "$stage" "$run/i"
prefix="$run/i/usr/local"
for b in kbd-backlight screen-backlight systemctl; do printf '#!/bin/sh\nexit 1\n' >"$run/bin/$b"; done
chmod +x "$run"/bin/*
conf="$run/home/.config/stillwater/core-session.conf"
state="$run/home/.local/state/stillwater-core"
mark="$state/interface-apart.starting"
fails=0
check() { local n=$1; shift; if eval "$@"; then echo "PASS $n"; else echo "FAIL $n ($*)"; fails=$((fails + 1)); fi; }
envs=(HOME="$run/home" USER="$(id -un)" LOGNAME="$(id -un)" LANG="${LANG:-C.UTF-8}" PATH="$run/bin:$prefix/bin:/usr/bin:/bin"
    XDG_RUNTIME_DIR="$run/r" XDG_DATA_DIRS="$prefix/share:/usr/share" DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent
    STILLWATER_STATE_DIR="$run/machine-state" STILLWATER_CORE_BACKEND=headless MYSHELL_CORE_HEADLESS_SHOTS="$run/shots"
    MYSHELL_NO_IDLE=1 RUST_LOG=info,smithay=warn)
msg() { env -i "${envs[@]}" WAYLAND_DISPLAY="$sock" timeout 5 "$prefix/bin/stillwater-core" msg "$@" 2>&1; }
wanted() { [ -z "${ONLY:-}" ] || [[ " $ONLY " == *" $1 "* ]]; }
# This run's processes by its own runtime folder, never by name alone.
mine() { local p; for p in $(pgrep -f "$1"); do grep -qzs "^XDG_RUNTIME_DIR=$run/r\$" "/proc/$p/environ" && echo "$p"; done | sort | tr '\n' ' '; }
# (Its /proc is closed, as the core's is: by its parent and its name.)
core() { pgrep -o -f "^$prefix/bin/stillwater-core --headless"; }
kids() { pgrep -P "$(core)" 'sw-interfac.' | wc -l; }
process() { msg plugin status | sed -n 's/^interface: .* pid \([1-9][0-9]*\).*/\1/p'; }
wait_for() { local i; for i in $(seq "$1"); do eval "$2" && return 0; sleep 0.5; done; return 1; }

pid="" sock="" status=""
login() { # NAME
    env -i "${envs[@]}" setsid timeout 200 "$prefix/bin/stillwater-session" </dev/null >/dev/null 2>&1 &
    pid=$! name=$1 sock="" status=""
    for _ in $(seq 60); do
        sleep 1
        sock="$(cd "$run/r" && ls wayland-* 2>/dev/null | grep -v '\.lock$' | head -n1)"
        [ -n "$sock" ] || continue
        status="$(msg plugin status)"
        [[ $status == *"loaded: true"* ]] && break
    done
    check "[$name] the core has its plugin" '[[ $status == *"loaded: true"* ]]'
}
logout() {
    touch "$run/shots/shot"; sleep 2; mv "$run"/shots/*.png "$run/$name.png" 2>/dev/null
    kill -TERM -- "-$pid" 2>/dev/null
    for _ in $(seq 20); do kill -0 -- "-$pid" 2>/dev/null || break; sleep 0.5; done
    kill -KILL -- "-$pid" 2>/dev/null
    cp "$state/session.log" "$run/$name.log" 2>/dev/null
    rm -rf "$run/r" && mkdir -m 700 "$run/r"
}
in_core() { [[ $status != *"interface: "*pid* ]] && [ "$(kids)" = 0 ]; }

{
    rm -f "$conf"
    if wanted up || wanted crash || wanted update || wanted refused; then
        login up
        wait_for 40 '[ -n "$(process)" ] && [ -n "$(mine stillwater-settingsd)" ] && [ -n "$(mine stillwater-files-neo)" ]'
        one="$(process)"
        check "[up] the relay is what it loads" '[[ $status == *libstillwater-relay.so* ]]'
        check "[up] the process runs, the installed one" '[ "$(cat /proc/$one/comm)" = sw-interface ] && [ -n "$one" ]'
        check "[up] one of it" '[ "$(kids)" = 1 ]'
        check "[up] settingsd and Files run" '[ -n "$(mine stillwater-settingsd)" ] && [ -n "$(mine stillwater-files-neo)" ]'
        check "[up] the mark is there while it starts" '[ -e "$mark" ]'
        check "[up] and gone once it works" 'wait_for 80 "[ ! -e $mark ]"'
        core="$(core)"
        check "[up] the core is found" '[ -n "$core" ]'
        others="$(mine stillwater-settingsd)/$(mine stillwater-files-neo)"
        if wanted crash; then
            kill -KILL "$one"
            check "[crash] another takes its place" 'wait_for 40 "[ -n \"\$(process)\" ] && [ \"\$(process)\" != $one ]"'
            sleep 3
            check "[crash] settingsd and Files are the same" '[ "$(mine stillwater-settingsd)/$(mine stillwater-files-neo)" = "$others" ]'
            check "[crash] the core too" '[ "$(core)" = "$core" ]'
        fi
        if wanted update; then
            # Other bytes in all three, as a new release has.
            cp -a "$stage" "$run/new"
            for f in lib/stillwater/libstillwater-interface.so lib/stillwater/libstillwater-relay.so bin/stillwater-interface; do
                printf 'x' >>"$run/new/usr/local/$f"
            done
            sed -i 's/sw-interface/sw-interfacE/' "$run/new/usr/local/bin/stillwater-interface"  # what it calls itself
            two="$(process)" gone="$(msg plugin status | sed -n 's/^interface: .* start \([0-9]*\).*/\1/p')"
            for f in bin/stillwater-interface lib/stillwater/libstillwater-relay.so lib/stillwater/libstillwater-interface.so; do
                cp "$run/new/usr/local/$f" "$prefix/$f.new" && mv "$prefix/$f.new" "$prefix/$f"  # as install-tree.sh puts them
            done
            check "[update] a new process" 'wait_for 60 "[ -n \"\$(process)\" ] && [ \"\$(process)\" != $two ]"'
            sleep 6
            three="$(process)"
            check "[update] of the new program" '[ "$(cat /proc/$three/comm)" = sw-interfacE ]'
            ps -o pid,stat,etimes,comm --ppid "$(core)" | grep sw-int; check "[update] and only one is left" '[ "$(kids)" = 1 ]'
            check "[update] settingsd and Files are the same" '[ "$(mine stillwater-settingsd)/$(mine stillwater-files-neo)" = "$others" ]'
            check "[update] the core too" '[ "$(core)" = "$core" ]'
            echo "     process $two (start $gone) -> $three"
        fi
        if wanted refused; then
            two="$(process)" name2="$(cat "/proc/$two/comm")"
            printf '#include "stillwater/plugin.h"\n__attribute__((visibility("default"))) int myshell_module_init(const ms_host *h, const void *s, size_t n, ms_module *m) { return 1; }\n' >"$run/no.c"
            cc -shared -fPIC -I"$root/plugin/include" "$run/no.c" -o "$run/no.so"
            printf 'not a program' >"$prefix/bin/stillwater-interface.new" && mv "$prefix/bin/stillwater-interface.new" "$prefix/bin/stillwater-interface"
            mv "$run/no.so" "$prefix/lib/stillwater/libstillwater-relay.so"
            check "[refused] the interface is started again" 'wait_for 60 "[ -n \"\$(process)\" ] && [ \"\$(process)\" != $two ]"'
            sleep 3
            check "[refused] by the program it had" '[ "$(cat /proc/$(process)/comm)" = "$name2" ] && [ "$(kids)" = 1 ]'
            check "[refused] and is up" '[[ "$(msg plugin status)" == *"interface: up"* ]]'
            check "[refused] settingsd and Files are the same" '[ "$(mine stillwater-settingsd)/$(mine stillwater-files-neo)" = "$others" ]'
            for f in bin/stillwater-interface lib/stillwater/libstillwater-relay.so; do cp -p "$stage/usr/local/$f" "$prefix/$f.new" && mv "$prefix/$f.new" "$prefix/$f"; done
        fi
        logout
    fi
    if wanted mark; then
        mkdir -p "$state" && : >"$mark"
        login mark
        check "[mark] this one is in the core" in_core
        logout
        check "[mark] and it is said" 'grep -q "in a process of its own it didn.t come up last time" "$run/mark.log"'
        login again
        wait_for 20 '[ -n "$(process)" ]'
        check "[mark] the next one is apart again" '[ -n "$(process)" ]'
        logout
        rm -f "$mark"
    fi
    if wanted files; then
        mv "$prefix/lib/stillwater/libstillwater-relay.so" "$run/relay.away"
        login files
        check "[files] in the core" in_core
        logout
        check "[files] and it is said" 'grep -q "a process of its own needs" "$run/files.log"'
        mv "$run/relay.away" "$prefix/lib/stillwater/libstillwater-relay.so"
    fi
    if wanted off; then
        echo "interface=core" >"$conf"
        login off
        check "[off] in the core" in_core
        check "[off] no mark" '[ ! -e "$mark" ]'
        logout
    fi
    check "no crash" '! grep -E "panicked at|Segmentation fault|undefined symbol|error while loading shared" "$run"/*.log'
    rm -rf "$run/i" "$run/new"
    echo "$fails failure(s)"
} 2>&1 | tee "$run/answers.txt"
grep -q '^0 failure' "$run/answers.txt"
