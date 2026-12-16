#!/usr/bin/env bash
# Screen capture by apps, headless: only listed clients capture, the portal only what the
# person picked (core users.rs, screencopy.rs, image_capture.rs; plugin glue/cast_pick_glue.cpp).
# image_capture_probe stands in for xdg-desktop-portal-wlr (MYSHELL_CAST_PORTAL_EXE): it runs
# stillwater-cast-picker as its child with dmenu labels, as the portal does.
#   a  an unlisted client sees no capture global; grim (listed for the run) captures
#   b  the portal with no grant: its output capture is gray
#   c  the picker: Down Down Enter picks the window; the portal captures it (not gray), 3 frames
#   d  another process of the same program has no grant: gray
#   e  the portal's captures stopped: its grant ends
#   f  Escape cancels: nothing granted
#   g  a picker the portal didn't start is refused
#   h  SET_CAPTURE_APPS add (Settings' way) waits for Allow on the compositor's card; then the
#      tool captures anything
#   i  SET_CAPTURE_APPS remove: it sees no capture global again
# Answers in /tmp/msc-screen-capture/answers.txt (PASS/FAIL); the cards in picker.png and
# confirm.png, Settings > Screen capture in settings.png.
#   scripts/probe/screen_capture.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/image_capture_probe"
app="$root/build/probe/key_probe"
picker="$root/build/tools/cast-picker/stillwater-cast-picker"
settings="$root/build/tools/settings/stillwater-settings"
for b in "$probe" "$app" "$picker"; do [ -x "$b" ] || { echo "no $b (scripts/probe/build.sh, cmake --build build)" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-screen-capture
k() { "\$MSC_BIN" msg realkey "\$@" >/dev/null; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
nudge() { "\$MSC_BIN" msg pointer 5 5; sleep 0.1; "\$MSC_BIN" msg pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
sleep 16
PROBE_APP_ID=shareme "$app" 120 >\$run/app.log 2>&1 &
sleep 2.5
{
"\$MSC_BIN" msg plugin capture | tee \$run/list0.txt

echo "--- a. unlisted clients see nothing"
cp "$probe" \$run/bin/other_probe
\$run/bin/other_probe globals | tee \$run/a.txt
check a-hidden '[ ! -s \$run/a.txt ]'
"$probe" globals | tee \$run/a2.txt
check a-portal-sees 'grep -q ext_image_copy_capture_manager_v1 \$run/a2.txt && grep -q ext_foreign_toplevel_image_capture_source_manager_v1 \$run/a2.txt'
grim \$run/grim.png && check a-grim '[ -s \$run/grim.png ]' || echo "FAIL a-grim (grim failed)"

echo "--- b. the portal, nothing granted"
"$probe" output \$run/b.ppm | tee \$run/b.txt
check b-gray 'grep -q "ready .* gray=1" \$run/b.txt'

echo "--- c. the picker"
"$probe" pick "$picker" \$run/c.ppm 3 >\$run/c.txt 2>&1 &
sleep 2
} >\$run/answers.txt 2>&1
shot picker
{
k 108; sleep 0.2; k 108; sleep 0.2; k 28
sleep 6
cat \$run/c.txt
check c-picked 'grep -q "^picked Window: .*(" \$run/c.txt'
check c-window 'grep -c "ready .* gray=0" \$run/c.txt | grep -qx 3'
"\$MSC_BIN" msg plugin capture | tee \$run/c2.txt

echo "--- d. another process: no grant"
"$probe" window shareme \$run/d.ppm | tee \$run/d.txt
check d-gray 'grep -q "ready .* gray=1" \$run/d.txt'

echo "--- e. the grant ends with the captures"
sleep 4
"\$MSC_BIN" msg plugin capture | tee \$run/e.txt
check e-ended '! grep -q "^grant:" \$run/e.txt'

echo "--- f. Escape cancels"
"$probe" pick "$picker" \$run/f.ppm >\$run/f.txt 2>&1 &
sleep 2; k 1; sleep 1.5
cat \$run/f.txt
check f-cancel 'grep -q "^cancelled" \$run/f.txt'
"\$MSC_BIN" msg plugin capture | tee \$run/f2.txt
check f-no-grant '! grep -q "^grant:" \$run/f2.txt'

echo "--- g. a picker the portal didn't start"
printf "Monitor: headless-1 x\n" | "$picker" >\$run/g.txt 2>\$run/g.err; echo "exit \$?" >>\$run/g.txt
cat \$run/g.txt \$run/g.err
check g-refused 'grep -q "exit 1" \$run/g.txt && grep -q "not-the-portal" \$run/g.err'

echo "--- h. a tool added: only after Allow on the compositor's card"
python3 "$root/scripts/probe/sock.py" 0.5 "SET_CAPTURE_APPS add \$run/bin/other_probe" | tee \$run/h.txt
sleep 1
check h-asks '! grep -q other_probe \$run/h.txt'
} >>\$run/answers.txt 2>&1
shot confirm
{
k 28; sleep 1   # Enter: the filled button, Allow
"\$MSC_BIN" msg plugin capture | tee \$run/h2.txt
check h-allowed 'grep -q "^allowed: .*other_probe" \$run/h2.txt'
\$run/bin/other_probe output \$run/h.ppm | tee \$run/h3.txt
check h-free 'grep -q "ready .* gray=0" \$run/h3.txt'

echo "--- i. taken off the list"
python3 "$root/scripts/probe/sock.py" 0.5 "SET_CAPTURE_APPS remove \$run/bin/other_probe" | tee \$run/i.txt
\$run/bin/other_probe globals | tee \$run/i2.txt
check i-removed '[ ! -s \$run/i2.txt ] && ! grep -q other_probe \$run/i.txt'
} >>\$run/answers.txt 2>&1
"$settings" --page capture >\$run/settings.log 2>&1 & sp=\$!
sleep 7
shot settings
kill \$sp 2>/dev/null
EOS
chmod +x "$seed/drive.sh"

MYSHELL_CAST_PORTAL_EXE="$probe" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-screen-capture/shots \
    "$root/scripts/headless-shell.sh" -t 125 -s true -p "$plugin" -n screen-capture -C "$seed" -- "mkdir -p /tmp/msc-screen-capture/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-screen-capture/answers.txt"
grep -E "^(PASS|FAIL)" /tmp/msc-screen-capture/answers.txt 2>/dev/null || true
