#!/usr/bin/env bash
# Scroll capture's UI, headless (shell_ui/capture/scroll_capture.*, the screenshot menu's third row):
#   a  the menu (long press on the screenshot button: `shot menu`) has Scrolling capture; a click on it
#      opens the picker, which outlines the window under the pointer; a click on the probe's panel
#      captures it into the screenshot editor, open at once with its tools off (Save refused) while
#      the picture grows; then the tools come on, nothing was saved by itself; the editor's Save gives
#      the panel's whole content, pixel for pixel; the page is back where it was
#   b  Esc in the picker cancels: nothing starts
#   c  the editor's Stop keeps what was captured ("stopped"), the tools on
#   d  a click on the editor while it runs changes nothing; Esc cancels: nothing kept, the editor gone
# Pictures: pick.png, running.png, done.png. Answers in /tmp/msc-scroll-capture-ui/answers.txt.
#   scripts/probe/scroll_capture_ui.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/scroll_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
# The pixel comparison is scroll_capture.sh's.
sed -n "/^cat >\"\$seed\/compare.py\" <<'EOP'$/,/^EOP$/p" "$root/scripts/probe/scroll_capture.sh" | sed '1d;$d' >"$seed/compare.py"

cat >"$seed/drive.sh" <<EOS2
#!/bin/bash
set -u
run=/tmp/msc-scroll-capture-ui
M="\$MSC_BIN"
cap() { "\$M" msg plugin scrollcap "\$@"; }
at() { "\$M" msg pointer "\$1" "\$2" \${3:-} >/dev/null; sleep "\${4:-0.15}"; }
click() { at \$1 \$2; at \$1 \$2 press 0.05; at \$1 \$2 release 0.3; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
shot() { sleep 0.6; touch \$run/shots/shot; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; rm -f \$run/shots/*.png; }
waitcap() { for i in \$(seq 1 150); do case "\$(cap status)" in idle*) return;; esac; sleep 0.2; done; }
num() { echo "\$1" | grep -oE "\$2 [0-9-]+,[0-9-]+ [0-9]+x[0-9]+" | head -1 | sed -E 's/.* ([0-9-]+),([0-9-]+) ([0-9]+)x([0-9]+)/\1 \2 \3 \4/'; }
probe() { local name=\$1; shift; env "\$@" PROBE_DUMP=\$run/\$name.ppm "$probe" 60 >\$run/\$name.log 2>&1 & sleep 2.5; }
done_probe() { kill \$! 2>/dev/null; sleep 1; }
ed() { "\$M" msg plugin shot "\$@"; }
for i in \$(seq 120); do ed 2>/dev/null | grep -q "^editor" && break; sleep 0.25; done  # the bar is up
sleep 2
{
echo "--- a. menu, pick, capture"
probe a PROBE_CONTENT=2400
m=\$("\$M" msg plugin shot menu); echo "\$m"
read bx by bw bh <<<"\$(echo "\$m" | sed -E 's/.*at ([0-9-]+),([0-9-]+) ([0-9]+)x([0-9]+).*/\1 \2 \3 \4/')"
check a-menu-three-rows '[ "\$bh" -ge 100 ]'
at \$((bx + bw / 2)) \$((by + 4 + 2 * 36 + 17)) "" 0.4
click \$((bx + bw / 2)) \$((by + 4 + 2 * 36 + 17))
at 640 400 "" 0.4
u=\$(cap ui); echo "\$u"
check a-picking 'echo "\$u" | grep -q "picking over"'
read wx wy ww wh <<<"\$(num "\$u" over)"
at \$((wx + 300)) \$((wy + 200)) "" 0.4
shot pick
click \$((wx + 300)) \$((wy + 200))
sleep 0.8; e=\$(ed); echo "\$e"
check a-busy 'echo "\$e" | grep -q "editor busy"'
check a-save-refused '[ "\$(ed save)" = "not saved" ]'
shot running
waitcap
e=\$(ed); echo "\$e"; cap status | tee \$run/a.txt
check a-ready 'echo "\$e" | grep -q "editor open 1096x2400"'
check a-no-autosave 'grep -q "in the editor" \$run/a.txt && [ -z "\$(find ~/Pictures -name "scroll-*.png" 2>/dev/null)" ]'
shot done
png=\$(ed save | sed -n 's/^saved //p'); echo "\$png"
check a-pixels 'python3 $seed/compare.py "\$png" \$run/a.ppm'
sleep 0.5
check a-restored '[ "\$(tail -1 \$run/a.log)" = "offset 0" ]'
ed close >/dev/null
done_probe

echo "--- b. Esc cancels the picker"
cap ui pick >/dev/null; sleep 0.3
"\$M" msg realkey 1 >/dev/null; sleep 0.5
u=\$(cap ui); echo "\$u"
check b-esc 'echo "\$u" | grep -q "ui idle" && cap status | grep -q "^idle"'

echo "--- c. Stop keeps what was captured"
probe c PROBE_CONTENT=30000
cap ui pick >/dev/null; at 640 400 "" 0.3
read wx wy ww wh <<<"\$(num "\$(cap ui)" over)"
click \$((wx + 300)) \$((wy + 200)); sleep 3
e=\$(ed); echo "\$e"
read sx sy <<<"\$(echo "\$e" | sed -E 's/.* stop ([0-9-]+),([0-9-]+) .*/\1 \2/')"
click \$sx \$sy; waitcap
e=\$(ed); echo "\$e"; cap status | tee \$run/c.txt
check c-stopped 'grep -q "in the editor .*stopped" \$run/c.txt && echo "\$e" | grep -q "editor open 1096x"'
ed close >/dev/null
done_probe

echo "--- d. a click on the editor changes nothing, Esc cancels"
probe d PROBE_CONTENT=30000
cap ui pick >/dev/null; at 640 400 "" 0.3
read wx wy ww wh <<<"\$(num "\$(cap ui)" over)"
click \$((wx + 300)) \$((wy + 200)); sleep 3
click \$((wx + 300)) \$((wy + 200)); sleep 1.5
check d-click-ignored 'cap status | grep -q "^running: capture" && ed | grep -q "editor busy"'
"\$M" msg realkey 1 >/dev/null; waitcap
cap status | tee \$run/d.txt
check d-cancelled 'grep -q "nothing kept" \$run/d.txt && ed | grep -q "editor closed"'
done_probe
} >\$run/answers.txt 2>&1
"\$M" msg quit
EOS2
chmod +x "$seed/drive.sh"
MYSHELL_NO_SHELL=1 MYSHELL_CORE_TEST_INPUT=1 MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-scroll-capture-ui/shots "$root/scripts/headless-shell.sh" -t 130 -s true -p "$plugin" -n scroll-capture-ui -C "$seed" -- "mkdir -p /tmp/msc-scroll-capture-ui/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-scroll-capture-ui/answers.txt"
grep -E "^(PASS|FAIL)" /tmp/msc-scroll-capture-ui/answers.txt 2>/dev/null || true
