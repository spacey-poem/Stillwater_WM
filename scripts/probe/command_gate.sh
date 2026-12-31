#!/usr/bin/env bash
# What any program of the account may do to the running compositor, headless with
# MYSHELL_CORE_TEST_INPUT=0 (as on a live session):
#   a  the core's socket (`myshell-core msg`): states and looks answer; pictures, recordings, made-up
#      input, a hidden window shown to captures again and a plugin's permissions don't
#      (interface.cpp liveCommand, ipc.rs)
#   b  a line that never ends costs the client its connection, not the compositor its memory
#   c  the compositor's and the lock's memory are closed to other programs (PR_SET_DUMPABLE)
#   d  the lock PIN: set with the password, unlocks, and three wrong ones want the password
# Answers in /tmp/msc-command-gate{,-pin}/answers.txt (PASS/FAIL).
#   scripts/probe/command_gate.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/probe/key_probe"
[ -x "$app" ] || { echo "no $app (scripts/probe/build.sh)" >&2; exit 1; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cat >"$work/drive.sh" <<EOS
#!/bin/bash
set -u
run=\$XDG_RUNTIME_DIR
p() { "\$MSC_BIN" msg plugin "\$@" 2>&1; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
no() { local out; out=\$(p "\$@"); check "a-refused \$*" '[[ "\$out" == "test runs only"* ]]'; }
yes() { local out; out=\$(p "\$@"); check "a-answers \$*" '[[ -n "\$out" && "\$out" != "test runs only"* && "\$out" != Error* ]]'; }
sock() { python3 "$root/scripts/probe/sock.py" "\$@"; }
{
PROBE_APP_ID=secret "$app" 60 >\$run/app.log 2>&1 & ap=\$!
sleep 3
yes status; yes windows; yes tiles; yes layers; yes lens; yes dark; yes "pkg list"; yes "overview close"; yes "scrollcap status"; yes webagent
yes capture hide focused
no capture show focused
check a-still-hidden 'p capture | grep -q "^hidden: .*secret"'
no "scrollcap focused 100 100"; no "shot save"; no "shot copy"; no "cast record"; no "session dryrun true"
no "pkg enable dev.stillwater.music"; no "shellopen dock capturehide 1 off"; no "launches expect - - here token"
no "skiabar shortcut shot"; no "palette key enter"; no "uiservice do wifi off"; no "webagent answer text"; no "no-such-thing"
for c in "testkey 30" "realkey 30" "pointer 5 5" "axis 10"; do
    out=\$("\$MSC_BIN" msg \$c 2>&1); check "a-refused \$c" '[[ "\$out" == *"test input is off"* ]]'
done

core=\$(python3 - <<'EOP'
import os, socket, struct
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
print(struct.unpack("3i", s.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[0])
EOP
)
rss() { awk '/VmRSS/{print \$2}' /proc/\$core/status; }
before=\$(rss)
python3 - >\$run/flood.txt 2>&1 <<'EOP'
import glob, os, socket
s = socket.socket(socket.AF_UNIX); s.connect(glob.glob(os.environ["XDG_RUNTIME_DIR"] + "/myshell-core-*.sock")[0])
s.settimeout(5); sent = 0
try:
    while sent < 200 << 20: sent += s.send(b"x" * 65536)
    print("took it all")
except OSError as e: print("dropped after", sent >> 20, "MiB")
EOP
after=\$(rss); echo "\$(cat \$run/flood.txt); core \$before -> \$after KiB"
check b-dropped 'grep -q "^dropped after [0-9] MiB" \$run/flood.txt'
check b-memory '[ \$((after - before)) -lt 40000 ]'
yes status

check c-control "cat /proc/\$ap/environ >/dev/null 2>&1"
check c-core "! cat /proc/\$core/environ >/dev/null 2>&1"

kill \$ap
sock 3 LOCK >/dev/null
lock=\$(sed -n 's/.*session locked (pid Some(\([0-9]*\))).*/\1/p' \$run/core.log | tail -1)
check c-lock '[ -n "\$lock" ] && [ -d /proc/\$lock ] && ! cat /proc/\$lock/environ >/dev/null 2>&1'
} >\$run/answers.txt 2>&1
"\$MSC_BIN" msg quit
EOS
cat >"$work/pin.sh" <<EOS
#!/bin/bash
set -u
run=\$XDG_RUNTIME_DIR
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
sock() { python3 "$root/scripts/probe/sock.py" "\$@"; }
key() { local k; for k in "\$@"; do "\$MSC_BIN" msg realkey \$k >/dev/null; sleep 0.05; done; sleep 1.5; }
locks() { grep -ac "session locked" \$run/core.log; }
unlocks() { grep -ac "session unlocked" \$run/core.log; }
ask() { python3 - "\$1" <<'EOP'
import os, socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/helper.sock"); s.sendall(sys.argv[1].encode() + b"\n"); print(s.recv(99).decode().strip())
EOP
}
{
python3 "$root/scripts/probe/fake_helper.py" \$run & helper=\$!
sleep 1
sock 1 "SET_LOCK_PIN 4821 nope" GET_LOCK_PIN >\$run/pin1.txt
check d-needs-password 'grep -q "LOCK_PIN_RESULT wrong_password" \$run/pin1.txt && grep -q "LOCK_PIN 0" \$run/pin1.txt'
sock 1 "SET_LOCK_PIN 4821 secret" GET_LOCK_PIN >\$run/pin2.txt
check d-set 'grep -q "LOCK_PIN_RESULT set" \$run/pin2.txt && grep -q "LOCK_PIN 1" \$run/pin2.txt'
sock 3 LOCK >/dev/null
key 2 2 2 2;  check d-wrong-stays '[ \$(locks) = 1 ] && [ \$(unlocks) = 0 ]'
key 5 9 3 2;  check d-unlocks '[ \$(unlocks) = 1 ]'
for _ in 1 2 3; do ask "PIN \$(id -un) CHECK 1111"; done
check d-spent '[ "\$(ask "PIN \$(id -un) CHECK 4821")" = "ERR password" ]'
sock 3 LOCK >/dev/null
key 5 9 3 2;  check d-not-after-three '[ \$(locks) = 2 ] && [ \$(unlocks) = 1 ]'
kill \$helper
} >\$run/answers.txt 2>&1
"\$MSC_BIN" msg quit
EOS
export MYSHELL_LOCK_BIN="$root/build/tools/lock/stillwater-lock"  # a session sets its own
one() { "$root/scripts/headless-shell.sh" -t 50 -s true -p "$plugin" -n "$1" -- "bash $work/$2" >/dev/null || true; }
MYSHELL_CORE_TEST_INPUT=0 one command-gate drive.sh &
MYSHELL_USER_SWITCH_SOCKET=/tmp/msc-command-gate-pin/helper.sock one command-gate-pin pin.sh &
wait
cat /tmp/msc-command-gate/answers.txt /tmp/msc-command-gate-pin/answers.txt
! grep -q FAIL /tmp/msc-command-gate/answers.txt /tmp/msc-command-gate-pin/answers.txt
