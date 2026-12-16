#!/usr/bin/env bash
# Sticky modifiers, Shift's double tap and the Caps Lock key, headless (plugin.h ms_key_modes;
# the core's sticky.rs, the plugin's onKeyGesture and ui/modifier_hint). A key_probe client logs
# what its keyboard gets; keys go the whole way a keyboard's do (`msg realkey`); the settings
# go in as Settings sends them (SET_INPUT). Checks:
#   a. Shift tapped: held (the pill says "Shift"), the next key gets it, then Shift goes up
#   b. Ctrl then Shift tapped: both held ("Ctrl + Shift"), let go when the wait runs out
#   c. Alt tapped twice, slowly: the second cancels
#   d. Shift held down through a key: an ordinary hold, no pill
#   e. Shift double-tapped (shift_caps): Caps Lock locked, "Caps Lock on"
#   f. the Caps Lock key as Escape; as the launcher's (no client sees it)
#   g. a click uses the hold up
#   i. Super: a lone tap that runs out opens nothing, a double tap opens the launcher
# Answers in /tmp/msc-sticky-keys/answers.txt (PASS/FAIL lines), a picture of the pill there too.
#   scripts/probe/sticky_keys.sh [PLUGIN.so]
# Needs target/release/stillwater-core and build/probe/key_probe (scripts/probe/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/key_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-sticky-keys
log=\$run/client.log
k() { "\$MSC_BIN" msg realkey "\$@" >/dev/null; }
set_input() { python3 "$root/scripts/probe/sock.py" 0.4 "SET_INPUT \$1 \$2" >/dev/null; }
hint() { "\$MSC_BIN" msg plugin modhint; }
mark() { echo "-- \$1" >>\$log; }
check() {  # check NAME CONDITION...
    local name=\$1; shift
    if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi
}
since() { awk -v m="-- \$1" 'f; \$0==m {f=1}' \$log; }
nudge() { "\$MSC_BIN" msg pointer 5 5; sleep 0.1; "\$MSC_BIN" msg pointer 6 6; }
shot() { sleep 0.6; nudge; touch \$run/shots/shot; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
sleep 14
"$probe" 120 >>\$log 2>&1 &
sleep 3
set_input sticky_keys 1
set_input sticky_ms 10000
sleep 0.5
{
echo "--- settings"; hint

echo "--- a. Shift tapped, then a"
mark a; k 42; sleep 0.3
hint | tee \$run/a.txt
check a-held 'grep -q "held 1 " \$run/a.txt && grep -q "up \"Shift\"" \$run/a.txt'
} >\$run/answers.txt 2>&1
shot pill-shift
{
k 30; sleep 0.4
since a
check a-client 'since a | grep -A1 "key 42 down" | grep -q "mods 0x1 " && since a | grep -B3 "key 30 down" | grep -q "mods 0x1 " && since a | grep -A3 "key 30 down" | grep -q "key 42 up"'
check a-order '[ "\$(since a | grep -n "key 30 down" | cut -d: -f1)" -lt "\$(since a | grep -n "key 42 up" | cut -d: -f1)" ]'
hint | tee \$run/a2.txt
check a-gone 'grep -q "held 0 " \$run/a2.txt && grep -q "^down" \$run/a2.txt'

echo "--- b. Ctrl then Shift tapped: both, then the wait runs out"
set_input sticky_ms 1500; sleep 0.3
mark b; k 29; sleep 0.6; k 42; sleep 0.3
hint | tee \$run/b.txt
check b-both 'grep -q "held 3 " \$run/b.txt && grep -q "Ctrl + Shift" \$run/b.txt'
} >>\$run/answers.txt 2>&1
shot pill-ctrl-shift
{
sleep 1.6
hint | tee \$run/b2.txt
since b
check b-timeout 'grep -q "held 0 " \$run/b2.txt && since b | grep -q "key 29 up" && since b | grep -q "key 42 up" && since b | tail -1 | grep -q "mods 0x0 "'

echo "--- c. Alt tapped twice, slowly: cancelled"
mark c; k 56; sleep 0.7; k 56; sleep 0.3
hint | tee \$run/c.txt
since c
check c-cancel 'grep -q "held 0 " \$run/c.txt && [ "\$(since c | grep -c "key 56 up")" = 2 ]'

echo "--- d. Shift held down through a: no hold"
mark d; k 42 press; sleep 0.1; k 30; sleep 0.1; k 42 release; sleep 0.3
hint | tee \$run/d.txt
since d
check d-plain 'grep -q "held 0 " \$run/d.txt && grep -q "^down" \$run/d.txt && since d | tail -2 | grep -q "key 42 up"'

echo "--- e. Shift double-tapped: Caps Lock"
set_input shift_caps 1; sleep 0.3
mark e; k 42; k 42; sleep 0.4
hint | tee \$run/e.txt
since e
check e-caps 'since e | grep -q "mods 0x0 0x0 0x2" && grep -q "Caps Lock on" \$run/e.txt && grep -q "held 0 " \$run/e.txt'
} >>\$run/answers.txt 2>&1
shot pill-caps
{
k 42; k 42; sleep 0.4   # off again
mark e2
hint

echo "--- f. the Caps Lock key as Escape, then as the launcher's"
set_input caps_key 2; sleep 0.3
mark f; k 58; sleep 0.3
since f
check f-escape 'since f | grep -q "key 1 down" && ! since f | grep -q "key 58"'
set_input caps_key 1; sleep 0.3
python3 "$root/scripts/probe/sock.py" 1.2 >\$run/ev0.txt 2>&1 & lp=\$!
sleep 0.4; mark f2; k 58; wait \$lp
since f2; cat \$run/ev0.txt
check f-launcher '! since f2 | grep -q "^key " && grep -qE "TOGGLE_LAUNCHER|palette opened" \$run/ev0.txt'
k 1; sleep 0.3   # Escape: the palette shut again
set_input caps_key 0; sleep 0.3

echo "--- g. a click uses the hold up"
mark g; k 42; sleep 0.2
"\$MSC_BIN" msg pointer 300 300 press; sleep 0.1; "\$MSC_BIN" msg pointer 300 300 release; sleep 0.3
hint | tee \$run/g.txt
since g
check g-click 'grep -q "held 0 " \$run/g.txt && since g | grep -q "key 42 up"'

echo "--- i. Super: one tap left to run out opens nothing; a double tap opens the launcher"
python3 "$root/scripts/probe/sock.py" 2.6 >\$run/ev1.txt 2>&1 & lp=\$!
sleep 0.4; k 125; wait \$lp
cat \$run/ev1.txt
check i-single '! grep -qE "TOGGLE_LAUNCHER|palette opened" \$run/ev1.txt'
python3 "$root/scripts/probe/sock.py" 1.5 >\$run/ev2.txt 2>&1 & lp=\$!
sleep 0.4; k 125; k 125; wait \$lp
cat \$run/ev2.txt
check i-double 'grep -qE "TOGGLE_LAUNCHER|palette opened" \$run/ev2.txt'

echo "--- sticky off: a tap is just a tap"
set_input sticky_keys 0; sleep 0.3
mark h; k 42; sleep 0.3
hint | tee \$run/h.txt
check h-off 'grep -q "held 0 " \$run/h.txt && since h | grep -q "key 42 up"'
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-sticky-keys/shots "$root/scripts/headless-shell.sh" -t 70 -s true -p "$plugin" -n sticky-keys -C "$seed" -- "mkdir -p /tmp/msc-sticky-keys/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-sticky-keys/answers.txt"
grep -E "^(PASS|FAIL)" /tmp/msc-sticky-keys/answers.txt 2>/dev/null || true
