#!/usr/bin/env bash
# Virtual outputs, headless (crates/compositor/src/backend/virtual_output.rs): made and removed over
# the core's IPC, seen by clients (wl_output), the plugin and the Settings' monitor list; their
# own size, refresh and scale; a window moved there, captured with grim, and back on the main one
# when the output goes; names, limits and errors; a plugin reload; a capture waiting as the output
# goes. The udev backend runs the same code; its cards' hotplug needs hardware (CLAUDE.md, Multiple monitors).
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-virtout/.
#   scripts/probe/virtual_outputs.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
"$root/scripts/probe/build.sh" >/dev/null
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/shots"
cat >"$tmp/drive.sh" <<EOS2
#!/bin/bash
T=$tmp; M="\$MSC_BIN"; KEYS=$root/build/probe/key_probe; SOCK=$root/scripts/probe/sock.py
EOS2
cat >>"$tmp/drive.sh" <<'EOS2'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
# mon NAME FIELD: of the monitor list; "none" if there's no such monitor.
mon() { "$M" msg outputs | python3 -c '
import json,sys
m=[m for m in json.load(sys.stdin)["monitors"] if m["name"]==sys.argv[1]]
print(m[0][sys.argv[2]] if m else "none")' "$1" "$2"; }
err() { "$M" msg output "$@" 2>&1 | grep -q '"type":"error"' && echo refused || echo taken; }
size() { python3 -I -c 'import sys,struct; d=open(sys.argv[1],"rb").read(24); print("%dx%d"%struct.unpack(">II",d[16:24]))' "$1"; }
sleep 1
"$M" msg output create 1600x900@120 1.25 >/dev/null; sleep 0.5
check "made, named" "$(mon virtual-1 width)x$(mon virtual-1 height)@$(mon virtual-1 refresh_mhz)" "1600x900@120000"
check "its scale" "$(mon virtual-1 logical_width)x$(mon virtual-1 logical_height)" "1280x720"
check "marked virtual, not main" "$(mon virtual-1 is_virtual) $(mon virtual-1 primary)" "True False"
check "the main one stays" "$(mon headless primary) $(mon headless is_virtual)" "True False"
check "beside the main one" "$(mon virtual-1 x)" "$(mon headless logical_width)"
"$M" msg plugin outputs | tee "$T/outputs.txt" | grep -q virtual-1 && pass "the plugin knows it" || fail "the plugin: $(cat "$T/outputs.txt")"
"$M" msg output create 800x600 tablet >/dev/null; sleep 0.3
check "named by the caller" "$(mon tablet width) $(mon tablet refresh_mhz)" "800 60000"
check "a taken name" "$(err create 800x600 Tablet)" refused
check "a name with a path" "$(err create 800x600 ../x)" refused
check "too large" "$(err create 20000x600)" refused
check "no size" "$(err create 0x600)" refused
check "a real monitor can't be removed" "$(err remove headless)" refused
check "an unknown one" "$(err remove nope)" refused
for i in 1 2 3 4 5 6; do "$M" msg output create 320x240 >/dev/null; done
check "eight at most" "$(err create 320x240)" refused
for i in 2 3 4 5 6 7; do "$M" msg output remove virtual-$i >/dev/null; done
sleep 0.3
check "and they go" "$(mon virtual-2 name)$(mon virtual-7 name) $(mon virtual-1 name)" "nonenone virtual-1"

# A window there: drawn, captured, and at the output's scale and size.
grim -o virtual-1 "$T/empty.png"; check "captured at its mode" "$(size "$T/empty.png")" 1600x900
PROBE_APP_ID=vout.probe "$KEYS" 60 >"$T/key.log" 2>&1 & kp=$!
sleep 2
id="$("$M" msg plugin outputs | sed -n 's/^extra \([0-9]*\) virtual-1 .*/\1/p')"
[ -n "$id" ] && "$M" msg plugin outputs move focused "$id" >"$T/move.txt" 2>&1
sleep 1.5
grim -o virtual-1 "$T/window.png"
cmp -s "$T/empty.png" "$T/window.png" && fail "the window shows there" || pass "the window shows there"
"$M" msg plugin reload >/dev/null; sleep 2
"$M" msg plugin outputs | tee "$T/reloaded.txt" | grep -q virtual-1 && pass "after a plugin reload" || fail "after a plugin reload"
check "a new size, live" "$("$M" msg '{"type":"set_monitor_mode","name":"virtual-1","width":1280,"height":800,"refresh_mhz":0}' >/dev/null; mon virtual-1 width)x$(mon virtual-1 height)@$(mon virtual-1 refresh_mhz)" "1280x800@120000"
sleep 0.5; grim -o virtual-1 "$T/resized.png"; check "captured at the new one" "$(size "$T/resized.png")" 1280x800

# Gone, with a window on it and a capture waiting.
"$M" msg output remove virtual-1 >/dev/null; sleep 1.5
check "unplugged" "$(mon virtual-1 name)" none
kill -0 $kp 2>/dev/null && pass "its window lives on" || fail "its window died: $(tail -3 "$T/key.log")"
"$M" msg windows >"$T/windows.txt"; grep -q vout.probe "$T/windows.txt" && pass "  on the main one" || fail "  not listed"
"$M" msg output create 1600x900@120 1.25 >/dev/null; sleep 1.5
check "plugged back under its name" "$(mon virtual-1 width)" 1600
( for i in $(seq 40); do timeout 3 grim -o tablet "$T/race.png" || echo "rc $?"; done ) >"$T/race.log" 2>&1 & gp=$!
for i in $(seq 8); do "$M" msg output remove tablet >/dev/null; "$M" msg output create 800x600 tablet >/dev/null; done
wait $gp
grep -q "rc 124" "$T/race.log" && fail "a capture hung as its output went" || pass "captures end as their output goes"
kill $kp 2>/dev/null
for n in virtual-1 tablet; do "$M" msg output remove $n >/dev/null; done; sleep 0.5
check "only the real one left" "$("$M" msg outputs | grep -o '"name":' | wc -l)" 1

# Settings' socket IPC path (myshell-wm.sock): create, promote to primary, remove case-insensitively.
out="$(python3 "$SOCK" 1 "CREATE_VIRTUAL_OUTPUT 1280 720 60000 1.0 stream-test")"
echo "$out" | grep -q 'EVENT:MONITORS ' && [ "$(mon stream-test is_virtual)" = "True" ] && pass "settings ipc creates virtual screen" || fail "settings ipc create: $out"
python3 "$SOCK" 1 "SET_MONITOR_PRIMARY stream-test" >/dev/null; sleep 0.3
check "virtual can be made primary" "$(mon stream-test primary)" "True"
rem="$(python3 "$SOCK" 1 "REMOVE_VIRTUAL_OUTPUT Stream-Test")"
echo "$rem" | grep -q 'EVENT:MONITORS ' && pass "settings ipc removes virtual screen (case-insensitive)" || fail "settings ipc remove: $rem"
check "virtual removed cleanly" "$(mon stream-test name)" none
check "real monitor is primary again" "$(mon headless primary)" "True"
python3 "$SOCK" 1 "CREATE_VIRTUAL_OUTPUT 1280 720 60000 1.0 stream-test" >/dev/null; sleep 0.3
check "recreated virtual does not steal primary" "$(mon stream-test primary) $(mon headless primary)" "False True"
python3 "$SOCK" 1 "REMOVE_VIRTUAL_OUTPUT stream-test" >/dev/null; sleep 0.3
check "only the real one left after ipc" "$("$M" msg outputs | grep -o '"name":' | wc -l)" 1

grim "$T/end.png" && pass "still drawing"
touch "$T/finished"
EOS2
chmod +x "$tmp/drive.sh"
log="$(mktemp)"
"$root/scripts/headless-shell.sh" -n virtout -t "${SECONDS_RUN:-50}" -s true -p "$plugin" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >"$log" 2>&1 || true
cp "$tmp"/*.txt "$tmp"/*.png "$tmp"/*.log /tmp/msc-virtout/ 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-virtout/core.log)"
grep -E "panicked|protocol error" /tmp/msc-virtout/core.log && echo "FAIL core.log" || true
rm -f "$log"
