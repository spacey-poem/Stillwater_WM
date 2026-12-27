#!/usr/bin/env bash
# The scratchpad plugin (packages/scratchpad, dev.stillwater.scratchpad), headless: installed as a
# preinstalled package (STILLWATER_PREINSTALLED_PLUGINS), so enabled the first time it is seen; the old
# built-in's scratchpad.json carried over; its bar button opens it on the PiP layer beside the
# button; typing is saved in its storage; Ctrl+F finds across pages; the palette's Scratchpad group
# (timed) and a pick that opens the app with args; folded by the overview; moved by its header, closed, reopened where it
# was (place "last", app-places.conf); resized from its corner (remembered); it opens out of its
# button (the popout morph: "opening" while the box grows); Escape closes it; its shortcut and control tile
# come from the plugin: they go when it is disabled and come back when it is enabled.
# Answers and screenshots in /tmp/msc-plugin-scratchpad/.
#   scripts/probe/plugin_scratchpad.sh [PLUGIN.so]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so,
# build/tools/app-host/stillwater-app and the package (packages/scratchpad/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
for f in "$plugin" "$app"; do
    [ ! -f "$f" ] || grep -q STILLWATER_PREINSTALLED_PLUGINS "$f" ||
        { echo "$f ignores STILLWATER_PREINSTALLED_PLUGINS: cmake -S . -B build -DMYSHELL_DEV_OVERRIDES=ON, then build" >&2; exit 1; }
done
pkg="$root/build/plugin-pkg/dev.stillwater.scratchpad"
[ -x "$app" ] || { echo "no $app (ninja -C build stillwater-app)" >&2; exit 1; }
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (packages/scratchpad/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/preinstalled" "$seed/MyShell"
cp -r "$pkg" "$seed/preinstalled/"
# Its shortcut pinned in the bar's quick row (as Settings > Bar does), beside the defaults.
printf '[TopBar]\nquickPins="[\\"settings\\",\\"clipboard\\",\\"scratchpad\\"]"\n' >"$seed/MyShell/TelemetryService.conf"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-scratchpad
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 0.6; }
key() { m testkey "\$@" >/dev/null; sleep 0.12; }        # evdev codes: to the focused client
ctrl() { key 29 press; key \$1; key 29 release; }
alive() { pgrep -f "stillwater-app dev.stillwater.scratchpad scratchpad" >/dev/null && echo "app: running" || echo "app: ended"; }
pip() { m plugin pip; }
box() { m plugin pip | awk '/sw.dev.stillwater.scratchpad/ { print \$5, \$6, \$7, \$8 }'; }
# The scratchpad's shortcut (its pinned quick action): the plugin's opener has no status icon (slot "shortcut").
button() { local k; k=\$(m plugin skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad); read -r bx by bw bh < <(m plugin skiabar target "\$k"); echo "button \$k \$bx \$by \$bw \$bh"; click \$((bx + bw / 2)) \$((by + bh / 2)); }
data="\${XDG_DATA_HOME:-\$HOME/.local/share}"
state="\${XDG_STATE_HOME:-\$HOME/.local/state}"
store="\$data/stillwater/plugin-data/dev.stillwater.scratchpad/storage"
hexkey() { printf '%s' "\$1" | od -An -tx1 | tr -d ' \n'; }
pages() {   # the index and every page, as the app keeps them
    [ -f "\$store/\$(hexkey index)" ] || { echo "(no index)"; return; }
    sed 's/^/  index: /' "\$store/\$(hexkey index)"
    tail -n +3 "\$store/\$(hexkey index)" | while read -r id; do
        printf '  %s: %s\n' "\$id" "\$(tr '\n' '|' <"\$store/\$(hexkey "page/\$id")" 2>/dev/null)"
    done
}
# The old built-in's pages (scratchpad.json version 1), before the session starts the plugin.
mkdir -p "\$data/MyShell/TelemetryService"
printf '{"pages":["Groceries\\\\nmilk eggs","tulips by the window"],"current":1}' >"\$data/MyShell/TelemetryService/scratchpad.json"
sleep 15
{
echo "--- enabled by default (a preinstalled package); a reload carries the old pages over (as a first start would)"
m plugin reload
sleep 4
m plugin pkg list
pages
echo "--- no status icon of its own (slot shortcut)"
m plugin skiabar target status:ext:dev.stillwater.scratchpad/scratchpad || true
echo "--- its shortcut opens it on the PiP layer, out of the button (opening, then landed)"
button
for i in \$(seq 1 40); do pip | grep -q sw.dev.stillwater.scratchpad && break; sleep 0.05; done
pip
sleep 5
alive
pip
} >\$run/answers.txt 2>&1
shot opened
{
echo "--- type: saved 300 ms after the pause"
key 30; key 48; key 46    # "abc" into the current page (tulips…)
sleep 1
pages
echo "--- Ctrl+F, 'milk': the match on page 1"
ctrl 33
key 50; key 23; key 38; key 37
sleep 0.6
} >>\$run/answers.txt 2>&1
shot found
{
pages | head -2
echo "--- Escape closes find, Escape again closes the window (box remembered)"
key 1; sleep 0.4; key 1; sleep 1.5
alive
cat "\$state/stillwater/app-places.conf" 2>/dev/null || echo "(no app-places.conf)"
echo "--- the palette: the Scratchpad group, fetched after the first answer, timed"
m plugin palette open
sleep 0.5
m plugin palette set scpd
sleep 0.3
m plugin palette rows
m plugin palette native | tail -6
echo "--- a search row pick: the app opens finding 'tulips'"
m plugin palette set scpd tulips
sleep 0.3
m plugin palette rows | head -8
m plugin palette key enter
sleep 5
alive
pip
} >>\$run/answers.txt 2>&1
shot palette
{
echo "--- moved by its header: dropped, remembered"
read -r x y w h < <(box)
m pointer \$((x + 60)) \$((y + 20)); sleep 0.3
m pointer \$((x + 60)) \$((y + 20)) press; sleep 0.2
for i in 1 2 3 4 5 6; do m pointer \$((x + 60 - i * 30)) \$((y + 20 + i * 20)); sleep 0.08; done
m pointer \$((x - 120)) \$((y + 140)) release; sleep 0.8
box
cat "\$state/stillwater/app-places.conf" 2>/dev/null
echo "--- the overview: it folds away, and opens again when the overview closes"
m plugin overview open >/dev/null; sleep 0.8
pip
m plugin overview close >/dev/null; sleep 0.8
pip
echo "--- resized from its bottom-right corner (any shape): dropped, remembered"
read -r x y w h < <(box)
m pointer \$((x + w - 2)) \$((y + h - 2)); sleep 0.3
m pointer \$((x + w - 2)) \$((y + h - 2)) press; sleep 0.2
for i in 1 2 3 4 5; do m pointer \$((x + w - 2 + i * 16)) \$((y + h - 2 + i * 10)); sleep 0.08; done
m pointer \$((x + w - 2 + 80)) \$((y + h - 2 + 50)) release; sleep 0.8
echo "was \$x \$y \$w \$h"
box
cat "\$state/stillwater/app-places.conf" 2>/dev/null
echo "--- and from its top-left corner"
read -r x y w h < <(box)
m pointer \$((x + 2)) \$((y + 2)); sleep 0.3
m pointer \$((x + 2)) \$((y + 2)) press; sleep 0.2
for i in 1 2 3; do m pointer \$((x + 2 + i * 10)) \$((y + 2 + i * 10)); sleep 0.08; done
m pointer \$((x + 2 + 30)) \$((y + 2 + 30)) release; sleep 0.8
echo "was \$x \$y \$w \$h"
box
echo "--- closed (Escape closes find, then the window) and reopened from the bar: where it was, its size"
key 1; sleep 0.4; key 1; sleep 1.5
alive
button
sleep 5
box
} >>\$run/answers.txt 2>&1
shot reopened
{
key 1; sleep 1.5
alive
echo "--- the shortcuts list its tile (screenshot control.png)"
m plugin skiabar shortcuts
sleep 1
} >>\$run/answers.txt 2>&1
shot control
{
m plugin skiabar shortcuts close
echo "--- disabled: its shortcut and tile go"
m plugin pkg disable dev.stillwater.scratchpad
sleep 1
echo "scratch-key '\$(m plugin skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad)'"
m plugin skiabar shortcuts
sleep 1
} >>\$run/answers.txt 2>&1
shot disabled
{
m plugin skiabar shortcuts close
echo "--- enabled again: back"
m plugin pkg enable dev.stillwater.scratchpad
sleep 1
echo "scratch-key '\$(m plugin skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad)'"
echo "--- the interface's lines"
grep -h "scratchpad\|palette\|stillwater-app\|app morph" \$run/*.log | grep -v "^\\\$" | head -60
echo "--- the morphs"
grep -h "app morph" \$run/*.log
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_PREINSTALLED_PLUGINS="$seed/preinstalled" STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-scratchpad/shots \
    "$root/scripts/headless-shell.sh" -t 130 -s true -p "$plugin" -n plugin-scratchpad -C "$seed" -- "mkdir -p /tmp/msc-plugin-scratchpad/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-scratchpad/answers.txt"
