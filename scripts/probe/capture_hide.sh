#!/usr/bin/env bash
# Windows hidden from screen capture (ABI window_capture_hide; core Wm::capture_hidden,
# render::compose_redacted; plugin glue/cast_pick_glue.cpp), headless. The window is pure magenta,
# as nothing else is: any magenta in a capture, blurred through glass too, is a leak.
#   a  shown: the capture has it
#   b  hidden: the capture hasn't, the screen still has
#   c  a sheet's glass over it (the control sheet) blurs none of it in; the screen again afterwards
#   d  a capture of the window itself is gray
#   e  the overview
#   f  the flag outlives a plugin reload
#   g  minimizing, carried by the pointer in the overview, its closing picture
#   h  shown again
#   i  an xdg dialog of a hidden window is hidden with it
# Two sessions side by side (a-f, g-i), each over as soon as it is done. Answers in
# /tmp/msc-capture-hide-{1,2}/answers.txt (PASS/FAIL).
#   scripts/probe/capture_hide.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/probe/key_probe"; dialog="$root/build/probe/dialog_probe"; cap="$root/build/probe/image_capture_probe"
for b in "$app" "$dialog" "$cap"; do [ -x "$b" ] || { echo "no $b (scripts/probe/build.sh)" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

# How many pixels are more magenta than any grey, wallpaper or theme colour is.
cat >"$seed/magenta.py" <<'EOP'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
px = im.tobytes()
print(sum(1 for r, g, b in zip(px[::3], px[1::3], px[2::3]) if min(r, b) - g > 40))
EOP
cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-capture-hide-\$1
m() { "\$MSC_BIN" msg "\$@"; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; } >/dev/null
magenta() { python3 $seed/magenta.py "\$1"; }
grab() { grim "\$run/\$1.png"; magenta "\$run/\$1.png"; }
screen() { nudge; touch \$run/shots/shot; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png"; magenta "\$run/\$1.png"; }
idof() { m plugin windows | python3 -c 'import json,sys
d=json.load(sys.stdin)
print(next((w["id"] for s in d["workspaces"] for w in s["windows"] if w["app_id"]==sys.argv[1]),0))' "\$1"; }
for _ in \$(seq 60); do m plugin windows >/dev/null 2>&1 && break; sleep 0.5; done
sleep 5
{
PROBE_COLOR=ffff00ff PROBE_APP_ID=secret "$app" 200 >\$run/app.log 2>&1 & ap=\$!
sleep 3
m plugin windows >\$run/windows.json
id=\$(idof secret); echo "window \$id"; [ "\$id" -gt 0 ] || { echo "FAIL window id"; m quit; }
n=\$(grab a); check a-shown "[ \$n -gt 50000 ]"
if [ \$1 = 1 ]; then
m plugin capture hide \$id
sleep 0.5
n=\$(grab b); check b-capture "[ \$n -eq 0 ]"
n=\$(screen b-screen); check b-screen "[ \$n -gt 50000 ]"
m plugin capture | tee \$run/list.txt; check b-listed 'grep -q "^hidden: .*secret" \$run/list.txt'
echo "--- c. glass over it"
full=\$n
{ m pointer 1252 139; sleep 0.3; m pointer 1252 139 press; sleep 0.1; m pointer 1252 139 release; } >/dev/null; sleep 1.5
touch \$run/shots/shot; sleep 1.2; mv \$run/shots/*.png \$run/c-screen.png; n=\$(magenta \$run/c-screen.png); check c-open "[ \$n -lt \$((full - 20000)) ]"  # the sheet covers some of it
n=\$(grab c); check c-glass "[ \$n -eq 0 ]"
n=\$(screen c-screen2); check c-screen-after "[ \$n -gt 1000 ]"
m realkey 1 >/dev/null; sleep 1
echo "--- d. itself"
"$cap" window secret \$run/d.ppm | tee \$run/d.txt; check d-gray 'grep -q "ready .* gray=1" \$run/d.txt'
echo "--- e. overview"
m plugin overview open; sleep 1
n=\$(grab e); check e-overview "[ \$n -eq 0 ]"
n=\$(screen e-screen); echo "screen: \$n"
m plugin overview close; sleep 1
echo "--- f. reload"
m plugin reload; sleep 4
m plugin capture | tee \$run/list2.txt; check f-reload 'grep -q "^hidden: .*secret" \$run/list2.txt'
n=\$(grab f); check f-capture "[ \$n -eq 0 ]"
echo "--- h. shown again"
m plugin capture show \$id; sleep 0.5
n=\$(grab h); check h-shown "[ \$n -gt 50000 ]"
else
echo "--- g. minimize, close"
m plugin capture hide \$id; sleep 0.5
burst() { local worst=0 n; for k in 1 2 3 4 5 6; do grim -t ppm "\$run/g\$1\$k.ppm"; done; for k in 1 2 3 4 5 6; do n=\$(magenta "\$run/g\$1\$k.ppm"); [ \$n -gt \$worst ] && worst=\$n; done; echo \$worst; }
m plugin shellopen dock minimize \$id; n=\$(burst m); check g-minimize "[ \$n -eq 0 ]"
m plugin shellopen dock restore \$id; n=\$(burst r); check g-restore "[ \$n -eq 0 ]"
sleep 1; n=\$(screen g-screen); check g-screen "[ \$n -gt 50000 ]"
echo "--- carried"
m plugin overview open >/dev/null; sleep 1.2
n0=\$(screen g-overview)
{ m pointer 600 400; sleep 0.2; m pointer 600 400 press; for k in 1 2 3 4 5 6 7 8; do m pointer \$((600 + k * 45)) \$((400 - k * 25)); sleep 0.04; done; } >/dev/null
n=\$(burst d); check g-carried "[ \$n -eq 0 ]"
touch \$run/shots/shot; sleep 1.2; mv \$run/shots/*.png \$run/carried.png; n=\$(magenta \$run/carried.png)
check g-lifted "[ \$n -lt \$((n0 / 2)) ]"  # it really was picked up
{ m realkey 1; m pointer 960 200 release; } >/dev/null; sleep 0.5
m plugin overview close >/dev/null; sleep 1.2
kill \$ap; n=\$(burst c); check g-close "[ \$n -eq 0 ]"
echo "--- i. a dialog"
PROBE_CASES=c PROBE_DIALOG_DELAY=4 "$dialog" 30 >\$run/dialog.log 2>&1 &
sleep 2
m plugin capture hide \$(idof parent); sleep 4
m plugin capture | tee \$run/list3.txt; check i-dialog '[ \$(grep -c "^hidden: " \$run/list3.txt) -ge 2 ]'
fi
} >\$run/answers.txt 2>&1
m quit
EOS
chmod +x "$seed/drive.sh"
one() {
    MYSHELL_CAST_PORTAL_EXE="$cap" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-capture-hide-$1/shots \
        "$root/scripts/headless-shell.sh" -t 75 -s true -p "$plugin" -n "capture-hide-$1" -C "$seed" -- "mkdir -p /tmp/msc-capture-hide-$1/shots; bash $seed/drive.sh $1" >/dev/null || true
}
one 1 & one 2 & wait
cat /tmp/msc-capture-hide-{1,2}/answers.txt
