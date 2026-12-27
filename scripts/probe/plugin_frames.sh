#!/usr/bin/env bash
# App window frames, headless (docs/plugins.md "Apps: frames", sdk/wit/frame.wit): the frames
# example (sdk/examples/app-frames, dev.stillwater.frames) opens one window per style. Checks
# the areas each is given (the app logs them), the glass, the player's pages and fold button (and
# that both are kept for the next start), its controls in the areas, maximize from the button and
# a double click on the header, and the close button. Answers and screenshots in /tmp/msc-plugin-frames/.
#   scripts/probe/plugin_frames.sh [PLUGIN.so]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so,
# build/tools/app-host/stillwater-app and the example built (sdk/examples/app-frames/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
pkg="$root/build/plugin-pkg/dev.stillwater.frames"
[ -x "$app" ] || { echo "no $app (ninja -C build stillwater-app)" >&2; exit 1; }
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (sdk/examples/app-frames/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-plugin-frames
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 0.8; }
dclick() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.05; m pointer \$1 \$2 release; sleep 0.1; m pointer \$1 \$2 press; sleep 0.05; m pointer \$1 \$2 release; sleep 1; }
# The window of app id sw.dev.stillwater.frames.<app>: x y width height
win() { m plugin windows | python3 -c 'import json,sys
def walk(o):
    if isinstance(o, dict):
        if o.get("app_id") == "sw.dev.stillwater.frames." + sys.argv[1]: yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])' "\$1"; }
said() { grep -a "\$1" \$run/app.log | sed 's/^.*frames[^ ]* info: //' | tail -\${2:-1}; }
areas() { for a in content header left right bottom; do said "area \$1 \$a " 1; done; }
alive() { pgrep -f "stillwater-app dev.stillwater.frames" >/dev/null && echo "app: running" || echo "app: ended"; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/.local/share/stillwater/plugins"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
printf '{"enabled": {"dev.stillwater.frames": {"permissions": []}}}\n' >"\$cfg/stillwater/plugins.json"
rm -f "\${XDG_STATE_HOME:-\$HOME/.local/state}/stillwater/app-frames"
sleep 15
: >\$run/app.log
open() { "$app" dev.stillwater.frames \$1 >>\$run/app.log 2>&1 & sleep 4; }
probe="$root/build/probe/apps_probe"
{
echo "--- the session's own apps (zmyshell_apps_v1): the package's four"
"\$probe" list
icon=\$("\$probe" list | sed -n 's/^app sw.dev.stillwater.frames.player | .* | \(.*\)\$/\1/p')
[ -n "\$icon" ] && [ -f "\$icon" ] && echo "player's icon: a file (\$(basename "\$icon"))" || echo "player's icon: missing (\$icon)"
echo "no .desktop file written anywhere: \$(find "\$HOME" /usr/share/applications -name 'sw.dev.stillwater.frames*' 2>/dev/null | grep -c . )"
echo "--- launched through the protocol"
"\$probe" launch sw.dev.stillwater.frames.titlebar
sleep 4
echo "window: \$(win titlebar)"
read -r wx wy ww wh < <(win titlebar)
click \$((wx + ww - 22)) \$((wy + 26)); sleep 1; alive
echo "--- launched from the app list (the start panel's launch)"
m plugin shellopen launch sw.dev.stillwater.frames.sheet.desktop
sleep 4
echo "window: \$(win sheet)"
read -r wx wy ww wh < <(win sheet)
click \$((wx + ww - 22)) \$((wy + 26)); sleep 1; alive
} >>\$run/answers.txt 2>&1
for s in sheet titlebar sidebar; do
{
    echo "--- \$s"
    open \$s
    echo "window: \$(win \$s)"
    areas \$s
    m plugin glass | grep -a "frames.\$s" || echo "(no glass line)"
} >>\$run/answers.txt 2>&1
    shot \$s
{
    read -r wx wy ww wh < <(win \$s)
    echo "close button"
    click \$((wx + ww - 22)) \$((wy + 26))
    sleep 1; alive
} >>\$run/answers.txt 2>&1
done
{
echo "--- player (all four pieces: top and bottom bars, left and right panes)"
open player
read -r wx wy ww wh < <(win player)
echo "window: \$wx \$wy \$ww \$wh"
areas player
m plugin glass | grep -a "frames.player" || echo "(no glass line)"
} >>\$run/answers.txt 2>&1
shot player
{
echo "--- the History page (a click in the sidebar)"
click \$((wx + 80)) \$((wy + 52 + 8 + 44 + 20))
said "page " 1
} >>\$run/answers.txt 2>&1
shot player-history
{
echo "--- play (the app's button in the bottom bar)"
click \$((wx + ww / 2)) \$((wy + wh - 88 + 10 + 20))
said "playing " 1
echo "--- the fold button: the left pane becomes a rail"
click \$((wx + 34)) \$((wy + 26))
sleep 1
areas player
} >>\$run/answers.txt 2>&1
shot player-rail
{
echo "--- maximize (the button)"
click \$((wx + ww - 58)) \$((wy + 26))
sleep 1
echo "window: \$(win player)"
said "area player content " 1
} >>\$run/answers.txt 2>&1
shot player-max
{
echo "--- a double click on the header: back"
read -r mx my mw mh < <(win player)
dclick \$((mx + mw / 2)) \$((my + 26))
sleep 1
echo "window: \$(win player)"
said "area player content " 1
read -r wx wy ww wh < <(win player)
echo "--- close, start again: still a rail, still on History"
click \$((wx + ww - 22)) \$((wy + 26))
sleep 1; alive
cp \$run/app.log \$run/app1.log; : >\$run/app.log
open player
areas player
echo "kept: \$(cat "\${XDG_STATE_HOME:-\$HOME/.local/state}/stillwater/app-frames")"
} >>\$run/answers.txt 2>&1
shot player-again
{
read -r wx wy ww wh < <(win player)
click \$((wx + ww - 22)) \$((wy + 26))
sleep 1; alive
echo "--- the package off, then on: removed, then back (a client watching)"
"\$probe" watch 9 >\$run/watch.txt 2>&1 &
sleep 1.5
printf '{"enabled": {}}\n' >"\$cfg/stillwater/plugins.json"
sleep 3
printf '{"enabled": {"dev.stillwater.frames": {"permissions": []}}}\n' >"\$cfg/stillwater/plugins.json"
sleep 4
cat \$run/watch.txt | sed 's/ | .*//'
echo "--- warnings or errors from the app"
cat \$run/app1.log \$run/app.log | grep -a -E "warn|error" || echo "(none)"
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-plugin-frames
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-frames/shots \
    "$root/scripts/headless-shell.sh" -t 190 -s true -p "$plugin" -n plugin-frames -C "$seed" -- "mkdir -p /tmp/msc-plugin-frames/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-frames/answers.txt"
