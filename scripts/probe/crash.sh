#!/usr/bin/env bash
# What a core that goes writes down (crates/compositor/src/crash.rs), headless, a core of its own for each case and no interface: a
# fault, a panic and an abort in a program's request; a fault while drawing; a fault signal sent to it; a hang; an ordinary end.
# Four at a time, about half a minute. How it is told to the person: ONLY=crash scripts/probe/display.sh.
#   [ONLY="segv hang"] [CORE=<stillwater-core>] scripts/probe/crash.sh          left in /tmp/msc-crash-<case>/
set -uo pipefail
unset MYSHELL_CORE_SOCKET WAYLAND_DISPLAY DISPLAY WAYLAND_SOCKET
here="$(cd "$(dirname "$0")/../.." && pwd)"; core="$(realpath "${CORE:-$here/target/release/stillwater-core}")"
[ -x "$here/build/probe/key_probe" ] || "$here/scripts/probe/build.sh" >/dev/null 2>&1
ok() { if eval "$2" >/dev/null 2>&1; then echo "PASS $c: $1"; else echo "FAIL $c: $1 ($2): $(tr '\t\n' '|;' <"$run/line" 2>/dev/null)"; fi; }
one() {
    c=$1 run=/tmp/msc-crash-$1; rm -rf "$run"; mkdir -m 700 -p "$run"/{rt,home}; cd "$run" || return
    cp -r "$here/build/probe/shader-cache" . 2>/dev/null
    state="$run/home/state/stillwater-core"
    env HOME="$run/home" XDG_STATE_HOME="$run/home/state" XDG_CONFIG_HOME="$run/home/config" XDG_RUNTIME_DIR="$run/rt" STILLWATER_STATE_DIR="$run/home/machine" \
        __GL_SHADER_DISK_CACHE_PATH="$run/shader-cache" MESA_SHADER_CACHE_DIR="$run/shader-cache" STILLWATER_WATCHDOG=4 \
        MYSHELL_CORE_HEADLESS_CRASH="$run/crash" MYSHELL_CORE_HEADLESS_STUCK="$run/stuck" MYSHELL_CORE_HEADLESS=800x600 "$core" --headless >core.log 2>&1 &
    pid=$!
    for _ in $(seq 100); do sock="$(ls rt 2>/dev/null | grep -E '^wayland-[0-9]+$')"; [ -n "$sock" ] && break; sleep 0.2; done
    XDG_RUNTIME_DIR="$run/rt" WAYLAND_DISPLAY="$sock" timeout 40 "$here/build/probe/key_probe" 40 >client.log 2>&1 & client=$!
    sleep 4; probe="$(pgrep -P $client)"
    ok "runs" 'kill -0 $pid && [ -n "$probe" ]'
    # The test's word is taken by the next commit: another window's, for one, as this one rests.
    case $c in
    segv | panic | abort) echo "commit $c" >crash
        XDG_RUNTIME_DIR="$run/rt" WAYLAND_DISPLAY="$sock" timeout 20 "$here/build/probe/key_probe" 20 >second.log 2>&1 & client=$!; sleep 0.3; probe="$(pgrep -P $client)" ;;
    draw) echo "draw segv" >crash; XDG_RUNTIME_DIR="$run/rt" WAYLAND_DISPLAY="$sock" timeout 20 "$here/build/probe/key_probe" 20 >second.log 2>&1 & ;;
    sent) kill -SEGV $pid ;;
    hang) echo spin >stuck ;;
    ends) kill -TERM $pid ;;
    esac
    for _ in $(seq 100); do kill -0 $pid 2>/dev/null || break; sleep 0.2; done
    ok "is gone" '! kill -0 $pid'; kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null; how=$?
    cp "$state/crash.now" line 2>/dev/null; log="$state/crash.log"
    f() { cut -f"$1" line; }
    case $c in
    segv) ok "ended by that signal" '[ $how = 139 ]'; reason="segmentation fault" ;;
    panic) reason=panic; ok "the message is in the log" 'grep -q "told to by the test" core.log' ;;
    abort) ok "ended by that signal" '[ $how = 134 ]'; reason=abort ;;
    draw | sent) reason="segmentation fault" ;;
    hang) reason=hang ;;
    ends) ok "an ordinary end leaves nothing" '[ ! -e line ] && [ ! -s "$log" ]' ;;
    esac
    [ $c = ends ] || ok "why" '[ "$(f 1)" = "$reason" ]'
    case $c in
    segv | panic | abort)
        ok "whose request, and which" '[ "$(f 2)" = "$probe" ] && [ "$(f 3)" = "$(id -u)" ] && [ "$(f 4)" = key_probe ] && [ "$(f 5)" = wl_surface.commit ]'
        ok "once" '[ "$(grep -c "^crash: 2" "$log")" = 1 ]' ;;
    draw) ok "nobody's; it was drawing" '[ "$(f 2)" = 0 ] && [ "$(f 3)" = -1 ] && [ "$(f 6)" = drawing ]' ;;
    sent) ok "who sent it" 'grep -q "sent by process $BASHPID\|sent by process $$" "$log"' ;;
    esac
    case $c in segv | panic | draw) ok "where, by name" 'grep -q "crash::spoil" "$log" && grep -q "crash.rs:" "$log"' ;; hang) ok "where" 'grep -q test_stuck "$state/stuck.log"' ;; esac
    [ $c = ends ] || ok "in the session's log too" 'grep -q "^crash: serving" core.log'
    kill $client 2>/dev/null; rm -rf shader-cache
}
out="$(mktemp -d)"; trap 'rm -rf "$out"' EXIT
for p in ${ONLY:-segv panic abort draw sent hang ends}; do while [ "$(jobs -rp | wc -l)" -ge 4 ]; do wait -n; done; (one $p) >"$out/$p" 2>/dev/null & done; wait
cat "$out"/*; ! grep -q ^FAIL "$out"/*
