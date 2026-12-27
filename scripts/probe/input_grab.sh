#!/usr/bin/env bash
# Who may read keys and window pictures, headless (users.rs input_tool; protocols.rs
# SessionLockHandler::lock; plugin captureWindow):
#   a  a program that isn't an input method sees neither the input method nor the virtual keyboard
#   b  a listed one's grab gets the keys, but none once the session locks, nor may it grab again
#      until the unlock
#   c  CAPTURE_WINDOW answers programs on the capture list only, and nobody while locked
# Answers in /tmp/msc-input-grab{,-unlisted}/answers.txt (PASS/FAIL).
#   scripts/probe/input_grab.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/input_grab_probe"; app="$root/build/probe/key_probe"
for b in "$probe" "$app"; do [ -x "$b" ] || { echo "no $b (scripts/probe/build.sh)" >&2; exit 1; }; done
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cat >"$work/drive.sh" <<EOS
#!/bin/bash
set -u
listed=\$1 run=\$XDG_RUNTIME_DIR
m() { "\$MSC_BIN" msg "\$@"; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
shot() { python3 "$root/scripts/probe/capture_window.py" 0 2>&1 | head -1; }
keys() { for k in "\$@"; do m realkey "\$k" >/dev/null; sleep 0.1; done; sleep 0.4; }
got() { grep -c "^key \$1\$" \$run/grab.log; }
{
"$app" 60 >\$run/app.log 2>&1 &
sleep 3
s=\$(shot); echo "CAPTURE_WINDOW: \$s"
"$probe" grab >\$run/grab.log 2>&1 & gp=\$!
sleep 1
if [ \$listed = 0 ]; then
    check a-hidden 'grep -q "^input method hidden, virtual keyboard hidden" \$run/grab.log'
    check c-unlisted '[[ "\$s" == CAPTURE_ERROR* ]]'
else
    check b-visible 'grep -q "^input method visible, virtual keyboard visible" \$run/grab.log'
    check c-listed '[[ "\$s" == "CAPTURE "* ]]'
    keys 30; check b-grabs '[ \$(got 30) = 1 ]'
    "$probe" lock 8 >\$run/lock.log 2>&1 & lp=\$!
    sleep 0.5; keys 31  # locked at once, before the locker has covered the screen
    sleep 2
    check b-locked 'grep -q "^locked" \$run/lock.log'
    keys 31; check b-lock-ends-grab '[ \$(got 31) = 0 ]'
    kill -USR1 \$gp; sleep 0.5
    check b-asked-again '[ \$(grep -c "grab asked" \$run/grab.log) = 2 ]'
    keys 32; check b-no-grab-locked '[ \$(got 32) = 0 ]'
    s=\$(shot); check c-locked '[[ "\$s" == CAPTURE_ERROR* ]]'
    wait \$lp
    kill -USR1 \$gp; sleep 0.5
    keys 33; check b-grabs-after '[ \$(got 33) = 1 ]'
fi
} >\$run/answers.txt 2>&1
m quit
EOS
python="$(readlink -f "$(command -v python3)")"
one() { "$root/scripts/headless-shell.sh" -t 40 -s true -p "$plugin" -n "$1" -- "bash $work/drive.sh $2" >/dev/null || true; }
one input-grab-unlisted 0 &
MYSHELL_CORE_INPUT_ALLOW="$probe" MYSHELL_CORE_CAPTURE_ALLOW="$python" one input-grab 1 &
wait
cat /tmp/msc-input-grab-unlisted/answers.txt /tmp/msc-input-grab/answers.txt
! grep -q FAIL /tmp/msc-input-grab-unlisted/answers.txt /tmp/msc-input-grab/answers.txt
