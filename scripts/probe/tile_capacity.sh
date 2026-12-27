#!/usr/bin/env bash
# Per-monitor tile capacity, headless (plugin/stillwater/roles/capacity.cpp, util/tile_capacity.hpp,
# roles/lanes.hpp):
# the main monitor's limit from its room (640x480 logical cells), halves, quarters, then the third column, the
# person's per-monitor choice (SET_MONITOR_MAX_WINDOWS by connector; nothing else limits), and a scale change that
# fits fewer: the newest windows over the limit go to new workspaces on the strip.
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-tilecap/.
#   scripts/probe/tile_capacity.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
"$root/scripts/probe/build.sh" >/dev/null
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/drive.sh" <<EOS2
#!/bin/bash
T=$tmp; M="\$MSC_BIN"; KEYS=$root/build/probe/key_probe
EOS2
cat >>"$tmp/drive.sh" <<'EOS2'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
wm() { python3 -I - "$@" <<'PY'
import os, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(("HELLO test 1\n" + "\n".join(sys.argv[1:]) + "\n").encode()); time.sleep(0.4)
PY
}
limit() { "$M" msg plugin tiles | sed -n 's/^limit \([0-9]*\) .*/\1/p'; }
grid() { "$M" msg plugin tiles | sed -n 's/^limit [0-9]* grid \([0-9x]*\).*/\1/p'; }
# The most windows any strip workspace tiles, and how many workspaces have tiles.
most() { "$M" msg plugin tiles | awk '/^workspace/{n=gsub(/[0-9]+[,|=]/,"&",$3); if(n>m)m=n} END{print m+0}'; }
spaces() { "$M" msg plugin tiles | grep -c '^workspace' || true; }
sleep 1
"$M" msg plugin tiles >"$T/tiles-start.txt"
check "1280x800 @1: 2 columns, 1 row" "$(grid)" "2x1"
# Room for more: 1920x1200 logical.
"$M" msg '{"type":"set_monitor_scale","name":"headless","scale":0.6667}' >/dev/null; sleep 1.5
"$M" msg plugin tiles >"$T/tiles-0.txt"
check "1920x1200 logical: 3 columns, 2 rows" "$(grid)" "3x2"
check "  holds 6" "$(limit)" 6
wm "SET_SPAWN_LIMIT 1"  # gone: does nothing
for i in 1 2 3 4 5 6; do PROBE_APP_ID=cap.$i "$KEYS" 90 >/dev/null 2>&1 & sleep 1.2; done
sleep 1
"$M" msg plugin tiles >"$T/tiles-6.txt"
check "six on one workspace" "$(most)" 6
check "three columns of two" "$(sed -n 's/^workspace [0-9]*: //p' "$T/tiles-6.txt" | tr '0-9' 'n' | sed 's/nn*/n/g')" "|n,n|n,n|n,n|"
PROBE_APP_ID=cap.7 "$KEYS" 90 >/dev/null 2>&1 & sleep 1.5
check "the seventh opens on a new workspace" "$(most)" 6
check "  two workspaces" "$(spaces)" 2
# The person's choice: four on this monitor.
"$M" msg '{"type":"set_monitor_max_windows","name":"headless","max_windows":4}' >/dev/null; sleep 1
"$M" msg plugin tiles >"$T/tiles-limit4.txt"
check "chosen four" "$(limit)" 4
check "  the two newest overflow" "$(most)" 4
check "  onto new workspaces" "$(spaces)" 4
"$M" msg '{"type":"set_monitor_max_windows","name":"headless","max_windows":0}' >/dev/null; sleep 0.5
check "auto again" "$(limit)" 6
# A scale that fits fewer: 1 -> 1280x800, 2x1.
"$M" msg '{"type":"set_monitor_scale","name":"headless","scale":1}' >/dev/null; sleep 1.5
"$M" msg plugin tiles >"$T/tiles-scale.txt"
check "at 1: 2x1" "$(grid)" "2x1"
check "  at most two a workspace" "$(most)" 2
check "  every window still tiled" "$("$M" msg plugin tiles | sed -n 's/^workspace [0-9]*: //p' | grep -oE '[0-9]+' | wc -l)" 7
# An extra monitor: its own limit.
"$M" msg output create 1280x800 1 side >/dev/null; sleep 1
"$M" msg plugin tiles >"$T/tiles-extra.txt"
grep -q '^output side limit 2 grid 2x1' "$T/tiles-extra.txt" && pass "the extra monitor: 2x1" || fail "extra: $(grep output "$T/tiles-extra.txt")"
"$M" msg plugin splits >"$T/splits.txt" || true
grep -q panicked "$T/../core.log" 2>/dev/null && fail "core panicked" || true
touch "$T/finished"
EOS2
chmod +x "$tmp/drive.sh"
log="$(mktemp)"
"$root/scripts/headless-shell.sh" -n tilecap -t "${SECONDS_RUN:-45}" -s true -p "$plugin" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >"$log" 2>&1 || true
cp "$tmp"/*.txt /tmp/msc-tilecap/ 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-tilecap/core.log)"
grep -E "panicked|protocol error" /tmp/msc-tilecap/core.log && echo "FAIL core.log" || true
rm -f "$log"
