#!/usr/bin/env bash
# Tidebar (packages/tidebar, built by its build.sh), a whole bar drawn by the plugin with egui, headless
# (docs/plugins.md "Bars that draw their content"): PASS/FAIL lines and screenshots in /tmp/msc-tidebar/.
# It draws its content; the host's targets sit where it placed them; the tide comes to rest and then no
# frame is painted; hovering and pressing reach it; clicks focus a window; the start button opens the
# launcher in its frame; many windows scroll; the weather feed shows; after a reload it is back; without
# desktop.read the host draws the content.
#   scripts/probe/plugin_tidebar.sh [PLUGIN.so]        DARK=1: the dark theme; NAME=x: another run folder
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
name="${NAME:-tidebar}"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.example.tidebar/shell.wasm" ] || { echo "no $pkgs/dev.example.tidebar (packages/tidebar/build.sh)" >&2; exit 1; }
[ -x "$root/build/probe/window_probe" ] || { echo "no build/probe/window_probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
run=/tmp/msc-$name
q() { "\$MSC_BIN" msg plugin "\$@"; }
state() { q pkg run dev.example.tidebar/state; }
shot() { sleep 0.4; touch \$run/shots/shot; sleep 1; for f in \$run/shots/*.png; do mv "\$f" "\$run/\$1.png"; done; }
centre() { q skiabar target "\$1" | { read -r x y w h && echo \$((x + w / 2)) \$((y + h / 2)); }; }
move() { "\$MSC_BIN" msg pointer "\$@" >/dev/null; }
click() { move \$1 \$2; sleep 0.2; move \$1 \$2 press; sleep 0.1; move \$1 \$2 release; }
has() { if grep -qE -- "\$2" <<<"\$3"; then echo "PASS \$1"; else echo "FAIL \$1: \$(head -c 900 <<<"\$3")"; fi; }
win() { PROBE_APP_ID=\$1 PROBE_TITLE="\$2" $root/build/probe/window_probe 100 >>\$run/probe.log 2>&1 & }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r $pkgs/dev.example.tidebar "\$HOME/.local/share/stillwater/plugins/"
[ -d $pkgs/dev.example.tidegauge ] && cp -r $pkgs/dev.example.tidegauge "\$HOME/.local/share/stillwater/plugins/"
for i in \$(seq 60); do q pkg list 2>/dev/null | grep -q tidebar && break; sleep 0.5; done
[ -z "${DARK:-}" ] || q dark on >/dev/null
q pkg enable dev.example.tidebar
win probe.one "Harbour notes, a long title that has to be cut somewhere"; sleep 0.5
win probe.two "Second – 港の記録"; sleep 0.5
q barstyle ext-dev-example-tidebar-tide
for i in \$(seq 20); do state | grep -q 'draws=true' && break; sleep 0.5; done
sleep 1; s=\$(state)
has "draws its content" 'draws=true' "\$s"
has "has the apps, titles and the clock" 'app=probe.one title="Harbour' "\$s"
has "the clock's text" 'Clock.*label="[0-9]' "\$s"
shot bar
# The host's target is where it was placed.
read -r tx ty tw th < <(q skiabar target start)
has "the host has the start button there" "Start#[0-9]+ \$tx,[0-9]+,\$tw,\$th " "\$s"
move 640 200; sleep 6; state >/dev/null; sleep 3; s=\$(state)
has "at rest nothing is painted" '^paints=0 ' "\$s"
# (An unknown word after "skiabar" turns the bar off and on: ask only for keys.) The app's middle, from the
# report; the host's own target for it is checked by the click.
ax=\$(grep -m1 'app=probe.one' <<<"\$s" | sed -E 's/^[^ ]+ ([0-9]+),.*/\1/'); ax=\$((ax + 21)); ay=770
move \$ax \$ay; sleep 0.7; s=\$(state)
has "hover reaches it" 'App#.* rf?h' "\$s"; head -1 <<<"\$s"
shot hover
click \$ax \$ay; sleep 0.8; s=\$(state)
has "a click focuses that window" 'App#.* rfh.*probe.one' "\$s"; head -1 <<<"\$s"
read -r x y < <(centre start); click \$x \$y; sleep 1.2
has "start open" 'Start#.*o icon' "\$(state)"
shot launcher
"\$MSC_BIN" msg key 0xff1b; sleep 0.6
if [ -d $pkgs/dev.example.tidegauge ]; then
    q pkg enable dev.example.tidegauge; sleep 2; q pkg run dev.example.tidegauge/weather >/dev/null; sleep 1
    has "the weather" 'weather=partly-cloudy,1[45]°' "\$(state)"
fi
for i in \$(seq 3 26); do id=probe.app\$i; case \$i in 4) id=org.gnome.Nautilus;; 6) id=google-chrome;; 9) id=org.gnome.Calculator;; esac; win \$id "Window \$i"; sleep 0.15; done
sleep 3; s=\$(state); has "many apps scroll" 'scrolls=true offset=0' "\$s"
move 640 \$ay; sleep 0.2; for i in 1 2 3; do "\$MSC_BIN" msg axis 60 120 wheel >/dev/null; sleep 0.15; done; sleep 0.6
s=\$(state); has "the wheel moves them" 'offset=[1-9]' "\$s"; head -1 <<<"\$s"
shot many
q reload >/dev/null; sleep 0.5; q reload >/dev/null 2>&1
for i in \$(seq 20); do state 2>/dev/null | grep -q 'draws=true' && break; sleep 0.5; done
has "back after a reload" 'draws=true' "\$(state)"
# desktop.read taken back: the host draws the content again, over the plugin's band.
list=\$(ls "\${XDG_CONFIG_HOME:-\$HOME/.config}"/stillwater/plugins.json "\$HOME"/.config/stillwater/plugins.json 2>/dev/null | head -1)
python3 - "\$list" <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); j["enabled"]["dev.example.tidebar"]["permissions"] = []
json.dump(j, open(sys.argv[1], "w"))
PY
sleep 3; s=\$(state)
has "permission taken back: the host draws" 'draws=false' "\$s"
has "and nothing is named" '^\$|x' "\$(grep -c 'app=probe' <<<"\$s" | sed 's/^0\$/x/')"
shot back
q pkg list | grep tidebar
q pkg log dev.example.tidebar | tail -8
EOS
rm -rf /tmp/msc-$name; mkdir -p /tmp/msc-$name
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-$name/shots \
    "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n "$name" -C "$seed" -- "mkdir -p /tmp/msc-$name/shots; bash $seed/drive.sh > /tmp/msc-$name/answers.txt 2>&1" >/tmp/msc-$name/run.log 2>&1 || true
cat /tmp/msc-$name/answers.txt
