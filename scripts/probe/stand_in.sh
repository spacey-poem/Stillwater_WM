#!/usr/bin/env bash
# No monitor, headless (backend/virtual_output.rs, "stand-in"): the main output is unplugged and back
# (MYSHELL_CORE_HEADLESS_UNPLUG) and a virtual output takes its place: at start, while running (same
# size and scale, windows stay, captures work), and while locked (covered, the lock gets the keys).
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-standin/.
#   scripts/probe/stand_in.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
"$root/scripts/probe/build.sh" >/dev/null 2>&1
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
touch "$tmp/unplug"  # nothing plugged in at start
cat >"$tmp/drive.sh" <<EOS2
#!/bin/bash
T=$tmp; M="\$MSC_BIN"; KEYS=$root/build/probe/key_probe; LOCK=$root/build/cpp-install/tools/lock/stillwater-lock
EOS2
cat >>"$tmp/drive.sh" <<'EOS2'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
names() { "$M" msg outputs | python3 -c '
import json,sys
print(" ".join("%s:%dx%d@%g%s"%(m["name"],m["width"],m["height"],m["scale"],"*" if m["primary"] else "") for m in json.load(sys.stdin)["monitors"]))'; }
differ() { python3 -I - "$1" "$2" <<'PY'
import sys
from PIL import Image, ImageChops
a, b = (Image.open(p).convert("RGB") for p in sys.argv[1:])
print("same" if a.size == b.size and ImageChops.difference(a, b).getbbox() is None else "differ")
PY
}
sleep 1
check "started with no monitor" "$(names)" "stand-in:1280x800@1*"
timeout 5 grim "$T/start.png" && pass "it can be captured" || fail "it can be captured"
rm "$T/unplug"; sleep 1
check "a monitor comes" "$(names)" "headless:1280x800@1*"
"$M" msg '{"type":"set_monitor_mode","name":"headless","width":1600,"height":1000}' >/dev/null
"$M" msg '{"type":"set_monitor_scale","name":"headless","scale":1.25}' >/dev/null; sleep 0.5
PROBE_APP_ID=standin.probe "$KEYS" 90 >"$T/key.log" 2>&1 & kp=$!
sleep 2; grim "$T/before.png"; "$M" msg windows >"$T/w0.txt"
touch "$T/unplug"; sleep 1.5
check "unplugged: same size and scale" "$(names)" "stand-in:1600x1000@1.25*"
timeout 5 grim "$T/standin.png"; "$M" msg windows >"$T/w1.txt"
cmp -s "$T/w0.txt" "$T/w1.txt" && pass "the windows stay as they are" || fail "the windows stay: $(diff "$T/w0.txt" "$T/w1.txt")"
: >"$T/key.log"; "$M" msg realkey 30 >/dev/null; sleep 0.5
[ -s "$T/key.log" ] && pass "the window still has the keyboard" || fail "the window still has the keyboard"
"$M" msg output remove stand-in >/dev/null; sleep 0.3
check "removed by hand, it comes back" "$(names)" "stand-in:1600x1000@1.25*"
"$M" msg output create 800x600 tv >/dev/null; sleep 0.3
check "one made by hand is an extra" "$(names)" "stand-in:1600x1000@1.25* tv:800x600@1.25"
"$M" msg output remove tv >/dev/null
"$M" msg plugin reload >/dev/null; sleep 2
timeout 5 grim "$T/reload.png" && pass "a plugin reload meanwhile" || fail "a plugin reload meanwhile"
rm "$T/unplug"; sleep 1.5
check "back" "$(names)" "headless:1600x1000@1.25*"
timeout 5 grim "$T/after.png" && pass "drawn again" || fail "drawn again"
for i in 1 2 3 4 5 6; do touch "$T/unplug"; sleep 0.08; rm "$T/unplug"; sleep 0.08; done; sleep 1
check "a loose cable" "$(names)" "headless:1600x1000@1.25*"
kill -0 $kp 2>/dev/null && pass "the client lives" || fail "the client died"

if [ -x "$LOCK" ]; then
    timeout 5 grim "$T/desktop.png"
    "$LOCK" >"$T/lock.log" 2>&1 & lp=$!
    sleep 4
    touch "$T/unplug"; sleep 2
    for i in 1 2; do
        [ $i = 1 ] && what="the stand-in" || what="the monitor back"
        timeout 5 grim "$T/locked$i.png"
        check "locked, $what: the desktop isn't shown" "$(differ "$T/desktop.png" "$T/locked$i.png")" differ
        : >"$T/key.log"
        for k in 30 48 46; do "$M" msg realkey $k >/dev/null; done; sleep 1
        timeout 5 grim "$T/typed$i.png"
        [ -s "$T/key.log" ] && fail "  the window got the keys" || pass "  no key to the window"
        check "  the lock takes the keys" "$(differ "$T/locked$i.png" "$T/typed$i.png")" differ
        rm -f "$T/unplug"; sleep 2
    done
    kill -0 $lp 2>/dev/null && pass "the lock lives" || fail "the lock died: $(tail -3 "$T/lock.log")"
    kill $lp 2>/dev/null
fi
kill $kp 2>/dev/null
touch "$T/finished"
EOS2
chmod +x "$tmp/drive.sh"
MYSHELL_CORE_HEADLESS_UNPLUG="$tmp/unplug" MYSHELL_CORE_HEADLESS=1280x800 \
    "$root/scripts/headless-shell.sh" -n standin -t "${SECONDS_RUN:-60}" -s true -p "$plugin" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >/dev/null 2>&1 || true
cp "$tmp"/*.txt "$tmp"/*.png "$tmp"/*.log /tmp/msc-standin/ 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-standin/core.log)"
if grep -qE "panicked|protocol error" /tmp/msc-standin/core.log; then echo "FAIL core.log"; fi
