#!/usr/bin/env bash
# A UI library inside a plugin, headless (docs/plugins.md "UI libraries"): Tidepool
# (sdk/examples/egui-popout), a bar widget whose popout is egui, drawn through canvas.draw-mesh. Checks:
#   - a click on its bar button opens it, and egui draws (text, a mesh of its own, 200 rows);
#   - the slider follows a drag, the button and the box a click, the field takes keys, the wheel
#     scrolls the list (the pointer's motion and the wheel reach a popout);
#   - Escape leaves the field first, then closes the popout;
#   - with the waves off nothing is redrawn while nothing happens;
#   - how long frames take ("bench": without the drawing; "frames": in the session, the plugin's part).
# Answers and screenshots in /tmp/msc-egui/. Takes about 40 s.
#   scripts/probe/plugin_egui.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pool="$root/build/plugin-pkg/dev.example.tidepool"
[ -f "$pool/shell.wasm" ] || { echo "no $pool (sdk/examples/egui-popout/build.sh build/plugin-pkg)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-egui
id=dev.example.tidepool
c() { "\$MSC_BIN" msg "\$@"; }
q() { c plugin "\$@"; }
state() { echo "--- \$1"; q pkg run \$id/state; }
shot() { sleep 0.3; touch \$run/shots/shot; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
spot() {  # NAME FX FY: a point in a control, on the screen
    q pkg run \$id/state | grep -o "\$1=[0-9,-]*" | tr '=,' '  ' | {
        read -r _ x y w h
        read -r bx by < <(q pkg popout | sed 's/.* at \([0-9-]*\),\([0-9-]*\) .*/\1 \2/')
        echo \$((bx + x + w * \$2 / 100)) \$((by + y + h * \$3 / 100))
    }
}
click() { c pointer \$1 \$2; sleep 0.15; c pointer \$1 \$2 press; sleep 0.1; c pointer \$1 \$2 release; sleep 0.3; }
open() { read -r x y w h < <(q skiabar target status:ext:\$id/pool); click \$((x + w / 2)) \$((y + h / 2)); sleep 1; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$pool" "\$HOME/.local/share/stillwater/plugins/"
{
for i in \$(seq 30); do q pkg list >/dev/null 2>&1 && break; sleep 0.5; done
sleep 4
echo "enable: \$(q pkg enable \$id)"
q pkg log \$id
sleep 1
q pkg run \$id/bench 20; q pkg run \$id/bench 40
open
q pkg popout
state "open"; sleep 2; state "2 s of waves"
} >\$run/answers.txt 2>&1
shot open
{
read -r x y < <(spot slider 25 50); read -r x2 y2 < <(spot slider 75 50)
c pointer \$x \$y; c pointer \$x \$y press; for i in 1 2 3 4; do c pointer \$((x + (x2 - x) * i / 4)) \$y; sleep 0.05; done; c pointer \$x2 \$y release; sleep 0.3
state "the slider dragged to about 0.8"
read -r x y < <(spot button 50 50); click \$x \$y; state "the button: clicks=1"
read -r x y < <(spot field 50 50); click \$x \$y
for k in 20 23 32 18; do c realkey \$k; sleep 0.1; done
state "typed 'tide'"
read -r x y < <(spot list 30 50); c pointer \$x \$y; sleep 0.2; for i in 1 2 3; do c axis 15 120 wheel; sleep 0.1; done; sleep 0.5
state "the wheel: scrolled > 0"
click \$x \$y; state "a row: picked > 0"
} >>\$run/answers.txt 2>&1
shot used
{
read -r x y < <(spot check 20 50); click \$x \$y; sleep 1; state "waves off"
sleep 2; state "2 s idle: frames=0"
read -r x y < <(spot field 50 50); click \$x \$y
c realkey 1; sleep 0.3; echo "Escape in the field: \$(q pkg popout)"
c realkey 1; sleep 0.5; echo "Escape again: \$(q pkg popout)"
q pkg list; q pkg log \$id
} >>\$run/answers.txt 2>&1
touch \$run/done
EOS
chmod +x "$seed/drive.sh"
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-egui/shots \
    "$root/scripts/headless-shell.sh" -t 42 -s true -p "$plugin" -n egui -C "$seed" -- "mkdir -p /tmp/msc-egui/shots; bash $seed/drive.sh" >/dev/null 2>&1 || true
[ -e /tmp/msc-egui/done ] || echo "it did not get to the end"
cat /tmp/msc-egui/answers.txt
