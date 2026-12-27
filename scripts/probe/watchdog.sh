#!/bin/bash
# A core that stops answering is ended (crates/compositor/src/watchdog.rs), headless, three sessions side by side, with a
# limit of 4 s: stuck on a lock it holds itself, stuck in a loop, and one that only stands still for 2.5 s and goes on.
# About half a minute. PASS/FAIL lines; logs in /tmp/msc-wd-{lock,spin,nap}/.
#   [SPLIT=1] scripts/probe/watchdog.sh [<interface .so>]
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    [ -x "$here/build/probe/cover_probe" ] || "$here/scripts/probe/build.sh" >/dev/null
    tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
    one() {
        PART=$1 STUCK="$tmp/$1" STILLWATER_WATCHDOG=4 MYSHELL_CORE_HEADLESS_STUCK="$tmp/$1" MYSHELL_CORE_HEADLESS=1280x800 \
            "$here/scripts/headless-shell.sh" -n "wd-$1" -t 40 -s true -p "$so" -- "$(realpath "$0")" >/dev/null 2>&1
    }
    for p in lock spin nap; do one $p & done
    wait
    bad=0
    for p in lock spin nap; do
        grep -E '^(PASS|FAIL)' "$tmp/$p.out" || echo "FAIL $p: nothing said"
        grep -qx finished "$tmp/$p.out" && ! grep -q ^FAIL "$tmp/$p.out" || bad=1
    done
    exit $bad
fi
# (Not to the session's own output: it ends with the core.)
exec >"$STUCK.out" 2>&1
trap '' HUP TERM PIPE
ok() { if eval "$2"; then echo "PASS $PART: $1"; else echo "FAIL $PART: $1 (${3:-$2})"; fi; }
core=$(pgrep -f "^[^ ]*stillwater-core .*" -P "$(ps -o ppid= -p $PPID | tr -d ' ')" | head -1); [ -n "$core" ] || core=$PPID
log="${XDG_STATE_HOME:-$HOME/.local/state}/stillwater-core/stuck.log"; mkdir -p "$(dirname "$log")"
"$here/build/probe/cover_probe" 60 >"$STUCK.client" 2>&1 & client=$!
sleep 6
ok "runs" '"$MSC_BIN" msg stats >/dev/null 2>&1'
echo "$PART" >"$STUCK"; from=$SECONDS
if [ "$PART" = nap ]; then
    sleep 14
    ok "left alone" '"$MSC_BIN" msg stats >/dev/null 2>&1'
    ok "nothing written" '[ ! -s "$log" ]'
else
    while kill -0 $client 2>/dev/null && [ $((SECONDS - from)) -lt 25 ]; do sleep 0.5; done
    took=$((SECONDS - from))
    ok "ended by itself after 4 to 16 s" '[ $took -ge 4 ] && [ $took -le 16 ]' "$took s"
    ok "says so" 'grep -q "watchdog: .*answer for 4 s" "$log"' "$(head -c 300 "$log")"
    [ "$PART" = lock ] && where=stuck_on_a_lock || where=test_stuck
    ok "and where it stood" 'grep -q "$where" "$log"' "$(grep -m5 -E "^ +[0-9]+:" "$log" | tr "\n" " ")"
    ok "down to the main loop" 'grep -q "stillwater_core::main" "$log"'
    cp "$log" "/tmp/msc-wd-$PART/stuck.txt"
fi
echo finished
"$MSC_BIN" msg quit >/dev/null 2>&1
