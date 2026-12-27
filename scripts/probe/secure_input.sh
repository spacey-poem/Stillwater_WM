#!/usr/bin/env bash
# Who gets what is typed and clicked while a card of the critical overlay is up, headless (the core's
# secure_input.rs, host.secureInput, MS_NODE_SET_PRIVATE). Two sessions side by side:
#   keys   an ordinary window, and one that holds the shortcuts (keyboard-shortcuts-inhibit): neither
#          gets a key typed in the prompt, both get theirs back after; a non-modal card takes the
#          keyboard only once its field is clicked; a made-up (uinput) key is refused while a card is
#          up only; CAPTURE_KEYS: a stranger refused, "Settings" (MYSHELL_KEY_CAPTURE_EXE) gets keys,
#          never a card's
#   view   grim gets a plain box where the card is, the screen shows it; the program behind a card;
#          clicks on another monitor's window; the plugin is loaded from sealed memory, no file; a
#          reload with a card up gives the keyboard back; capture.conf edited by hand counts for nothing
# Not covered: the grab of the real devices (EVIOCGRAB needs hardware: unit tests in secure_input.rs).
# Answers in /tmp/msc-secure-{keys,view}/answers.txt (PASS/FAIL lines).
#   scripts/probe/secure_input.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="$(readlink -f "${1:-$root/build/plugin/stillwater/libstillwater-interface.so}")"
probe="$root/build/probe/key_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cp "$plugin" "$seed/interface.so"  # the reload case touches it

cat >"$seed/common.sh" <<EOS
root="$root"; probe="$probe"; seed="$seed"
EOS
cat >>"$seed/common.sh" <<'EOS'
m() { "$MSC_BIN" msg "$@"; }
k() { m realkey "$@" >/dev/null; sleep 0.08; }
sock() { python3 "$root/scripts/probe/sock.py" "$@"; }
check() { local name=$1; shift; if eval "$@"; then echo "PASS $name"; else echo "FAIL $name ($*)"; fi; }
mark() { echo "-- $1" >>"$2"; }
between() { awk -v a="-- $1" -v b="-- $2" '$0==b {f=0} f; $0==a {f=1}' "$3"; }
prompt() { m plugin polkit test >/dev/null; sleep 0.7; }
gen() { m plugin status | grep -oE "generation[^0-9]*[0-9]+|^interface: .* pid [0-9]+" | tail -1; }  # split: the process changes, not the relay
gone() { m plugin polkit close >/dev/null; sleep 0.5; }
up() { for _ in $(seq 60); do m plugin polkit 2>/dev/null | grep -q . && break; sleep 0.25; done; sleep 1; }
EOS

cat >"$seed/keys.sh" <<'EOS'
#!/bin/bash
. "$(dirname "$0")/common.sh"; run=/tmp/msc-secure-keys
up
{
for w in plain inhibit; do
    log=$run/$w.log
    if [ $w = inhibit ]; then export PROBE_INHIBIT=1; fi
    "$probe" $([ $w = inhibit ] && echo 6 || echo 13) >>$log 2>&1 & p=$!
    sleep 1.5
    mark before $log; k 30; mark up $log; prompt
    m plugin overlay | tee $run/$w-overlay.txt
    mark typed $log; k 25; k 30; k 31; mark closing $log; gone
    mark after $log; k 48; sleep 0.2; mark end $log
    check $w-before 'between before up $log | grep -q "key 30 down"'
    check $w-card-up 'grep -qi modal $run/$w-overlay.txt'
    check $w-nothing-typed '! between typed closing $log | grep -q "^key"'
    check $w-after 'between after end $log | grep -q "key 48 down"'
    unset PROBE_INHIBIT
    if [ $w = inhibit ]; then wait $p; break; fi
    # The same ordinary window: made-up keys.
    mark fake $log; k 46 uinput-press; k 46 uinput-release; mark fakeup $log
    sock 3 'OVERLAY_SHOW ask {"title":"Name","input":{"placeholder":"Name"}}' >$run/typed.txt & s=$!
    sleep 1; k 30; k 25 uinput-press; k 25 uinput-release; k 31; k 28; wait $s; cat $run/typed.txt
    mark fakeend $log
    check fake-works-otherwise 'between fake fakeup $log | grep -q "key 46 down"'
    check card-gets-real-only 'grep -q "\"text\":\"as\"" $run/typed.txt'
    check fake-not-to-window '! between fakeup fakeend $log | grep -q "^key"'
    wait $p
done
echo "--- CAPTURE_KEYS"
sock 2 "CAPTURE_KEYS 1" >$run/stranger.txt & sleep 0.6; k 30; k 31; wait $!
cat $run/stranger.txt
check stranger-refused 'grep -q "EVENT:CAPTURE_KEYS 0" $run/stranger.txt && ! grep -q CAPTURED_KEY $run/stranger.txt'
PYTHONHOME=/usr $seed/setter "$root/scripts/probe/sock.py" 4.5 "CAPTURE_KEYS 1" >$run/setter.txt & p=$!
sleep 0.6; k 30; prompt; k 25; k 25; gone; k 31; wait $p
cat $run/setter.txt
check setter-gets-keys 'grep -q "EVENT:CAPTURE_KEYS 1" $run/setter.txt && grep -qE "CAPTURED_KEY (0x)?61 " $run/setter.txt && grep -qE "CAPTURED_KEY (0x)?73 " $run/setter.txt'
check setter-not-the-cards '! grep -qE "CAPTURED_KEY(_UP)? (0x)?70 " $run/setter.txt'
} >$run/answers.txt 2>&1
EOS

cat >"$seed/view.sh" <<'EOS'
#!/bin/bash
. "$(dirname "$0")/common.sh"; run=/tmp/msc-secure-view
click() { m pointer $1 $2; sleep 0.1; m pointer $1 $2 press; sleep 0.1; m pointer $1 $2 release; sleep 0.2; }
shot() { rm -f $run/shots/*.png; touch $run/shots/shot; sleep 1; for f in $run/shots/*.png; do mv "$f" "$run/$1-$(basename "$f")"; done; }
up
{
core=$(pgrep -f -- "--plugin ($seed/interface|[^ ]*librelay)\.so" | while read -r p; do [ "$(tr '\0' '\n' </proc/$p/cmdline | head -1)" = "$MSC_BIN" ] && echo $p; done | head -1)
echo "core $core"
# The core's memory is closed to its own account, so the seal itself is a unit test (sealed_image in plugin/mod.rs).
check core-found '[ -n "$core" ]'
check maps-closed '[ -n "$core" ] && ! cat /proc/$core/maps >/dev/null 2>&1 && ! cat /proc/$core/mem >/dev/null 2>&1'
check no-copy-on-disk '! ls $XDG_RUNTIME_DIR | grep -q "core-plugin"'

echo "--- a click on the other monitor"
log=$run/extra.log
PROBE_POINTER=1 "$probe" 45 >>$log 2>&1 &
sleep 1.5; m plugin outputs move focused "$(m plugin outputs | sed -n 's/^extra \([0-9]*\) headless-2 .*/\1/p')"; sleep 1
m plugin outputs
mark free $log; click 1900 400; mark up $log; prompt
mark blocked $log; click 1900 400; k 30; mark closing $log
grim -g "0,0 1280x800" $run/grim.png; shot screen
gone; mark after $log; click 1900 400; mark end $log
check click-before 'between free up $log | grep -q "^button"'
check click-blocked '! between blocked closing $log | grep -qE "^(button|key|pointer motion)"'
check click-after 'between after end $log | grep -q "^button"'

echo "--- the card in a capture"
python3 - $run <<'PY'
import sys, glob
from PIL import Image
r = sys.argv[1]
a = Image.open(r + "/grim.png").convert("RGB")
s = [f for f in glob.glob(r + "/screen-*.png") if "headless-2" not in f][0]
b = Image.open(s).convert("RGB")
def tones(i):
    w, h = i.size; c = i.crop((w//2 - 120, h//2 - 60, w//2 + 120, h//2 + 60))
    return len(c.getcolors(1 << 20))
ta, tb = tones(a), tones(b)
print("colours in the middle: capture", ta, "screen", tb)
print("PASS capture-is-a-box" if ta <= 4 < tb else "FAIL capture-is-a-box")
PY

echo "--- who asked"
sock 4 'OVERLAY_SHOW ask {"title":"Your password","input":{"placeholder":"Password","password":true}}' >$run/ask.txt & p=$!
sleep 1.5; shot ask; m plugin overlay | tee $run/ask-overlay.txt; wait $p
check requester 'grep -q "asked for by python3" $run/ask-overlay.txt'

echo "--- capture.conf by hand"
conf="$XDG_CONFIG_HOME/stillwater"; mkdir -p "$conf"; echo "allow=/usr/bin/true" >>"$conf/capture.conf"; echo "/usr/bin/true" >>"$conf/capture.conf"
echo "--- a reload with a card up"
prompt; gen=$(gen); m plugin reload; sleep 2.5
echo "$gen -> $(gen)"
check reloaded '[ "$gen" != "$(gen)" ]'
mark reload $log; click 1900 400; k 30; mark end2 $log
check input-back 'between reload end2 $log | grep -q "^button" && between reload end2 $log | grep -q "key 30 down"'
sock 0.5 GET_CAPTURE >$run/capstate.txt; m plugin capture | tee $run/cap.txt
check conf-not-live '! grep -q "/usr/bin/true" $run/cap.txt $run/capstate.txt'
prompt; k 30; m plugin overlay; gone
} >$run/answers.txt 2>&1
EOS
cp "$(readlink -f "$(command -v python3)")" "$seed/setter"  # a program of its own path: "Settings"
run_one() { # name, seconds, env...
    local n=$1 t=$2; shift 2
    env "$@" "$root/scripts/headless-shell.sh" -t "$t" -s true -p "$seed/interface.so" -n "secure-$n" -- "mkdir -p /tmp/msc-secure-$n/shots; bash $seed/$n.sh" >"$seed/$n.out" 2>&1 || true
}
run_one keys 52 MYSHELL_KEY_CAPTURE_EXE="$seed/setter" &
run_one view 48 MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-secure-view/shots MYSHELL_CORE_HEADLESS_EXTRA=1280x800 &
wait
for n in keys view; do
    echo "answers: /tmp/msc-secure-$n/answers.txt"
    grep -E "^(PASS|FAIL)" "/tmp/msc-secure-$n/answers.txt" || true
done
! grep -q "^FAIL" /tmp/msc-secure-{keys,view}/answers.txt
