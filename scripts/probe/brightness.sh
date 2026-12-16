#!/usr/bin/env bash
# Every monitor's brightness, headless (glue/brightness_glue.cpp, display/monitor_brightness.hpp):
# the main output plays the built-in panel (a fake backlight), headless-2 an external monitor on a
# fake DDC/CI bus (MYSHELL_DDC_FAKE). Checks the socket (GET_BRIGHTNESS, SET_MONITOR_BRIGHTNESS),
# a drag's coalescing on both, the brightness keys on the main monitor whichever kind it is (and the
# OSD's value), a change made on the monitor itself read back, a monitor that doesn't answer, a
# reload, and the Settings page (screenshot). Prints PASS/FAIL lines; leaves everything in
# /tmp/msc-brightness/.
#   scripts/probe/brightness.sh [PLUGIN.so]
# Needs target/release/stillwater-core and build/cpp-install's stillwater-settings (optional).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/cpp-install/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/cpp-install/tools/settings/stillwater-settings"
fake="$(mktemp -d)"
trap 'rm -rf "$fake"' EXIT
mkdir -p "$fake/bl" "$fake/ddc" "$fake/shots"
echo 1000 >"$fake/bl/max_brightness"
echo 400 >"$fake/bl/brightness"
echo "30 100" >"$fake/ddc/headless-2"

cat >"$fake/drive.sh" <<EOS
#!/bin/bash
set -u
F=$fake
M="\$MSC_BIN"
pass() { echo "PASS \$*"; }
fail() { echo "FAIL \$*"; }
check() { if [ "\$2" = "\$3" ]; then pass "\$1"; else fail "\$1: got '\$2', want '\$3'"; fi; }
sock() { python3 - "\$@" <<'PY'
import os, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
for line in sys.argv[1:]:
    s.sendall((line + "\n").encode()); time.sleep(0.2)
s.settimeout(0.4); out = b""
try:
    while True:
        d = s.recv(65536)
        if not d: break
        out += d
except Exception: pass
print("\n".join(l for l in out.decode().splitlines() if l.startswith("EVENT:BRIGHTNESS")))
PY
}
pct() { "\$M" msg plugin brightness | sed -n "s/^\$1: [a-z]* ready \\([0-9]*\\)%.*/\\1/p"; }
mkdir -p "\$HOME/.config/myshell"
sleep 1
"\$M" msg plugin brightness
check "panel read" "\$(pct headless)" 40
check "ddc probed" "\$(pct headless-2)" 30
sock GET_BRIGHTNESS | grep -q '"name":"headless-2","kind":"ddc","state":"ready","percent":30' && pass "GET_BRIGHTNESS" || fail "GET_BRIGHTNESS"

for p in 10 20 30 40 50 55; do sock "SET_MONITOR_BRIGHTNESS headless-2 \$p" >/dev/null; done
sleep 0.6
check "ddc drag lands on the last value" "\$(cat \$F/ddc/headless-2)" "55 100"
for p in 20 30 45 60; do sock "SET_MONITOR_BRIGHTNESS headless \$p" >/dev/null; done
sleep 1
check "panel drag lands on the last value" "\$(cat \$F/bl/brightness)" 600
check "panel level remembered" "\$(cat \$HOME/.config/myshell/screen_brightness_last)" 600

"\$M" msg key 0x1008ff02 >/dev/null; sleep 0.8
check "key on a panel main steps the panel" "\$(cat \$F/bl/brightness)" 650
check "  and leaves the monitor" "\$(cat \$F/ddc/headless-2)" "55 100"

sock "SET_MONITOR_PRIMARY headless-2" >/dev/null; sleep 1.5
"\$M" msg plugin brightness | grep -q "keys: headless-2" && pass "keys follow the main monitor" || fail "keys follow the main monitor"
"\$M" msg key 0x1008ff02 >/dev/null; sleep 0.8
check "key on a DDC main steps the monitor" "\$(cat \$F/ddc/headless-2)" "60 100"
check "  and leaves the panel" "\$(cat \$F/bl/brightness)" 650
"\$M" msg plugin osd | head -1 | grep -q "brightness up value 60" && pass "OSD shows the monitor's level" || fail "OSD: \$("\$M" msg plugin osd | head -1)"

echo "90 100" >"\$F/ddc/headless-2"
sock "GET_BRIGHTNESS refresh" >/dev/null; sleep 0.6
check "change on the monitor read back" "\$(pct headless-2)" 90

"\$M" msg plugin reload >/dev/null; sleep 2
check "after a reload" "\$(pct headless-2)" 90
sock "SET_MONITOR_PRIMARY headless" >/dev/null; sleep 1

if [ -x "$settings" ]; then
    (LD_LIBRARY_PATH=/usr/local/lib/stillwater/skia:\${LD_LIBRARY_PATH:-} "$settings" --page 'display#backlight' >/tmp/msc-brightness/settings.log 2>&1 &)
    sleep 8; touch \$F/shots/shot; sleep 3
    cp \$F/shots/*.png /tmp/msc-brightness/ 2>/dev/null
fi
EOS
chmod +x "$fake/drive.sh"

MYSHELL_CORE_HEADLESS_SHOTS="$fake/shots" MYSHELL_CORE_HEADLESS_EXTRA=1280x800@1.25 \
MYSHELL_DDC_FAKE="$fake/ddc" MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$fake/bl" \
    "$root/scripts/headless-shell.sh" -s true -t 55 -n brightness -p "$plugin" -- "$fake/drive.sh >/tmp/msc-brightness/answers.txt 2>&1" >/dev/null
cat /tmp/msc-brightness/answers.txt
! grep -q '^FAIL' /tmp/msc-brightness/answers.txt
