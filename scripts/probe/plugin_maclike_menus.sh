#!/usr/bin/env bash
# The focused app's menus on Mac-like's strip (bar-layout.menus, glue/strip_menu_glue.cpp), headless, on real apps with
# the pointer and keys. PASS/FAIL lines, pictures in /tmp/msc-macmenu-<app>/ (-dark/). The runs go side by side, under a minute and a half.
#   [DARK=1] [HOSTED=1] [ONLY="nautilus chrome code calc few"] scripts/probe/plugin_maclike_menus.sh [PLUGIN.so]
#   nautilus  no menus of its own: its controls, read once the focus rests there; the desktop's; seen before, up at once
#   chrome    exported menus: nothing is read; the app's name; File > New Tab
#   code      titles whose menus fill as they open
#   calc      a long menu bar: the song gives way to it, keys, passing over titles, a submenu, too little room, an entry run
#   few       menus.read taken back: only the name, and the corner has its menu pill again
# The bar draws the menus too; HOSTED=1: without "menus.control", the host does.
# An app that isn't installed is skipped. Build first: packages/maclike/build.sh. Calc starts as in app_menu.sh.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg="$root/build/plugin-pkg/dev.example.maclike"
[ -f "$pkg/shell.wasm" ] || { echo "no $pkg (packages/maclike/build.sh)" >&2; exit 1; }
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
echo '<!doctype html><title>Probe page</title><h1>Orders</h1>' >"$tmp/page.html"
cat >"$tmp/lib.sh" <<'H'
M="$MSC_BIN" id=dev.example.maclike
q() { "$M" msg plugin "$@"; }
# The bar draws them itself ("menus.control"): its rows are where it says, inside its card.
S() {
    local s x y; s=$(q skiabar menus); echo "$s"
    grep -q "^the bar's own" <<<"$s" || return 0
    read -r x y _ <<<"$(q skiabar target card:menu)"
    q pkg run $id/popout | sed -n 's/^spots //p' | sed -E 's/=(-?[0-9]+),(-?[0-9]+) /\t\1\t\2\n/g' | awk -F'\t' -v x="$x" -v y="$y" '/^menu\// && !/^menu\/back/ {print "row", $2 + x, $3 + y, substr($1, 6)}'
}
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $(head -c 500 <<<"$3" | tr '\n' '|')"; fi; }
until_ok() { local n=$1; shift; for _ in $(seq "$n"); do if eval "$*" >/dev/null 2>&1; then return 0; fi; sleep 0.25; done; return 1; }
at() { "$M" msg pointer "$@" >/dev/null; sleep 0.1; }
key() { "$M" msg key "$@" >/dev/null; sleep 0.4; }
titles() { S | sed -nE 's/^title [0-9]+ [0-9]+ [0-9]+ [0-9]+ //p' | tr '\n' '|'; }
mid() { S | grep -E "^title [0-9]+ [0-9]+ [0-9]+ [0-9]+ $1\$" | { read -r _ x y w h _ && echo $((x + w / 2)) $((y + h / 2)); }; }
title() { local p; p=$(mid "$1"); [ -n "$p" ] || { echo "  no title $1 in $(titles)"; return; }; at $p; at $p press; at $p release; sleep 0.6; }
row() { local p; p=$(S | grep -E "^row [0-9-]+ [0-9-]+ $1\$" | head -1 | cut -d' ' -f2,3); [ -n "$p" ] || { echo "  no row $1 in $(S | tr '\n' '|')"; return; }; at $p; at $p press; at $p release; sleep 0.5; }
rows() { S | grep -c '^row' || true; }
open() { S | sed -n 's/^open //p'; }
shot() { sleep 0.2; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
win() { "$M" msg windows | grep -qE "$1"; }
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
trap 'kill $(jobs -p) 2>/dev/null' EXIT
printf '#!/bin/sh\nexit 1\n' >"$XDG_RUNTIME_DIR/bin/wsdd"; chmod +x "$XDG_RUNTIME_DIR/bin/wsdd"
mkdir -p "$HOME/.local/share/stillwater/plugins"; cp -r $pkg "$HOME/.local/share/stillwater/plugins/"
until_ok 60 'q pkg list | grep -q $id'; [ -z "${DARK:-}" ] || q dark on >/dev/null
q pkg enable $id; q barstyle ext-dev-example-maclike-dock; until_ok 40 'q pkg run $id/state | grep -q draws=true'
if [ -n "${HOSTED:-}" ]; then
    python3 -I - "$XDG_CONFIG_HOME/stillwater/plugins.json" $id <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); e = j["enabled"][sys.argv[2]]
e["permissions"] = [p for p in e["permissions"] if p != "menus.control"]; json.dump(j, open(sys.argv[1], "w"))
PY
    sleep 2.5
fi
who() { has "who draws it (HOSTED=${HOSTED:-})" "$([ -n "$HOSTED" ] && echo '^[1-9]' || echo '^0')" "$([ -n "$(open)" ] && q pkg popout | grep -c 'no popout')"; }
H
cat >"$tmp/nautilus.sh" <<'H'
command -v nautilus >/dev/null || { echo "SKIP no nautilus"; exit; }
at 640 400; has "the desktop has a menu of its own" '^app\|$' "$(titles)"; title app; has "with Settings in it" 'row .*Settings' "$(S)"; who; shot desktop; key 0xff1b; has "Escape closes it" '^$' "$(open)"
nautilus >/dev/null 2>&1 &
until_ok 80 'win org.gnome.Nautilus' || echo "FAIL nautilus didn't come up"
until_ok 24 '[ "$(titles | tr -cd "|" | wc -c)" -ge 3 ]'; has "its titles come by themselves" '^app\|.*\|.*\|' "$(titles)"; echo "titles: $(titles)"; at 640 400; shot titles
t=$(titles | cut -d'|' -f2); title "$t"; until_ok 12 '[ "$(rows)" -ge 1 ]'; has "a click opens $t" '^open ' "$(S)"; echo "$(S | grep -v ^title | head -12)"; shot menu
read -r x y w h <<<"$(q skiabar target card:menu)"; read -r _ tx _ <<<"$(S | grep -E " $t\$" | head -1)"; has "under the strip, from its title's left ($x $y, title $tx)" '^yes' "$([ $y -ge 30 ] && [ $((x - tx)) -ge -8 ] && [ $((x - tx)) -le 8 ] && echo yes)"
title "$t"; has "a second click closes it" '^$' "$(open)"
title app; row "New Window"; until_ok 24 '[ "$("$M" msg windows | grep -c org.gnome.Nautilus)" -ge 2 ]' && echo "PASS New Window opens one" || echo "FAIL no second window"
until_ok 24 '[ "$(titles | tr -cd "|" | wc -c)" -ge 3 ]'; key 0xff09 24 ; at 640 400; sleep 0.5
"$M" msg realkey 56 press >/dev/null; "$M" msg realkey 15 press >/dev/null; "$M" msg realkey 15 release >/dev/null; "$M" msg realkey 56 release >/dev/null; sleep 0.25; has "back to a window seen before: they are up at once" '^app\|.*\|.*\|' "$(titles)"
n=$("$M" msg windows | grep -c org.gnome.Nautilus); title app; row "Close Window"; until_ok 12 '[ "$("$M" msg windows | grep -c org.gnome.Nautilus)" -lt '$n' ]' && echo "PASS Close Window closes it" || echo "FAIL still $n windows"
H
cat >"$tmp/chrome.sh" <<'H'
command -v google-chrome >/dev/null || { echo "SKIP no chrome"; exit; }
google-chrome --user-data-dir=$tmp/prof --no-first-run --no-default-browser-check --ozone-platform=wayland file://$tmp/page.html >/dev/null 2>&1 &
until_ok 80 'win "Probe page"' || echo "FAIL chrome didn't come up"
until_ok 24 'titles | grep -q "File|"'; has "its exported menus" '^app\|File\|Edit\|' "$(titles)"; echo "titles: $(titles)"; sleep 3.5
has "and nothing more is read of it" '^0$' "$(q appmenu | grep -c 'Controls >')"
at 640 400; title File; has "File opens" 'row .*New [Tt]ab' "$(S)"; shot menu; row "New [Tt]ab"; until_ok 20 'win "New Tab"' && echo "PASS File > New Tab" || echo "FAIL no new tab"
H
cat >"$tmp/code.sh" <<'H'
command -v code >/dev/null || { echo "SKIP no code"; exit; }
code --user-data-dir=$tmp/code --extensions-dir=$tmp/codeext --ozone-platform=wayland --disable-workspace-trust --skip-welcome $tmp/page.html >/dev/null 2>&1 &
until_ok 100 'win "[Vv]isual [Ss]tudio [Cc]ode"' || echo "FAIL code didn't come up"; sleep 3
until_ok 12 'titles | grep -q "File|"' || { at 640 400; at $(mid app); until_ok 20 'titles | grep -q "File|"'; }; has "its titles" '\|File\|Edit\|' "$(titles)"; echo "titles: $(titles)"
at 640 400; sleep ${WAIT:-0}; title File; until_ok 16 '[ "$(rows)" -gt 5 ]'; has "File fills as it opens ($(rows) rows)" 'row .*New Text File' "$(S)"; shot menu
at $(mid Edit); until_ok 16 '[ "$(open)" = Edit ] && [ "$(rows)" -gt 5 ]'; has "passing over Edit opens that" 'row .*Undo' "$(S)"; shot edit; key 0xff1b; sleep 1.2; shot after; has "Escape closes it in the app too: its titles are all there" "File.*Edit.*View" "$(titles)"
title File; until_ok 16 '[ "$(rows)" -gt 5 ]'; row "New Text File"; until_ok 16 'win Untitled-1' && echo "PASS File > New Text File" || echo "FAIL no new file"
H
{ sed -n '/^L=\/snap/p' "$root/scripts/probe/app_menu.sh"; } >"$tmp/vars"; . "$tmp/vars"
mkdir -p "$tmp/lo"; sed -n "/loaders.cache\" <<H/,/^H\$/p" "$root/scripts/probe/app_menu.sh" >"$tmp/loaders.sh"; . "$tmp/loaders.sh"
sed -n '/^cat >"$tmp\/calc.sh" <<H/,/^H$/p' "$root/scripts/probe/app_menu.sh" | grep -v '^\. $tmp/lib.sh' >"$tmp/calchead.sh"; . "$tmp/calchead.sh"
cat >>"$tmp/calc.sh" <<'H'
until_ok 120 'win "LibreOffice Calc"' || echo "FAIL Calc didn't come up"
until_ok 40 'titles | grep -q "File|"'; has "its menu bar" '^app\|File\|Edit\|View\|Insert\|' "$(titles)"; echo "titles: $(titles)"; at 640 400; shot titles
# What the song has: is it between the menus and the icons on the right, and its line.
gap() { q pkg run $id/state | python3 -I -c 'import re, sys
l = dict(re.findall(r"^([\w-]+) (.*)$", sys.stdin.read(), re.M)); n = lambda s: [tuple(map(int, m)) for m in re.findall(r"(-?\d+)\.\.(-?\d+)", s)]
s = n(l["song"]); r = min(int(m) for m in re.findall(r"=(\d+),", l["strip"])) - 14; print("none" if not s else "clear" if int(l["menus-end"]) + 16 <= s[0][0] and s[0][1] + 16 <= r else "over", l["song"], "after", l["menus-end"], "before", r)'; }
scale() { "$M" msg "{\"type\":\"set_monitor_scale\",\"name\":\"headless\",\"scale\":$1}" >/dev/null; sleep 1.6; }
PLAYER_TITLE="The Long Way Round the Harbour Wall at Low Water in November" python3 $player $run >$run/player.out 2>&1 & player_pid=$!; until_ok 24 'gap | grep -q playing=true'; sleep 0.6
g=$(gap); has "a song beside it is clear of the menus and the icons" '^clear ' "$g"; echo "song: $g"; shot song
scale 1.1; g=$(gap); has "with less room its cover and one button" '^clear .*buttons=1 .*title=0 ' "$g"; echo "song: $g"; shot song-less
scale 1.5; g=$(gap); has "with none it is gone" '^none' "$g"; echo "song: $g"; shot song-none
scale 1; has "and back" '^clear ' "$(gap)"; kill $player_pid; sleep 0.8
title File; has "File" 'row .*Open' "$(S)"; who; shot menu; key 0xff53; has "Right: the next" '^Edit$' "$(open)"; key 0xff51; key 0xff51; has "Left past the first: the app's name" '^app$' "$(open)"
at $(mid View); sleep 0.5; has "a pass over View opens it" '^View$' "$(open)"; a=$(S | grep -E '^row.* >$' | head -1 | cut -d' ' -f4-); row "$a"; has "a submenu in its place ($a)" '^row' "$(S)"; shot submenu; key 0xff51; has "Left is out of it" "row .*$a" "$(S)"
at 700 500; at 700 500 press; at 700 500 release; sleep 0.5; has "a click elsewhere closes it" '^$' "$(open)"
"$M" msg '{"type":"set_monitor_scale","name":"headless","scale":1.5}' >/dev/null; sleep 1.8; has "no room for all: the last title has the rest" '\|more\|$' "$(titles)"; echo "titles: $(titles)"; title more; has "Help among them" 'row .*Help >' "$(S)"; shot more; row "Help >"; has "and it opens there" 'row .*About LibreOffice' "$(S)"; key 0xff1b; key 0xff1b
"$M" msg '{"type":"set_monitor_scale","name":"headless","scale":1}' >/dev/null; sleep 1.5; has "with room again all are out" 'Help\|$' "$(titles)"
if [ -z "$HOSTED" ]; then
    P() { q pkg run $id/popout | head -1; }
    # From one title to the next its glass moves over (manifest `glide`): pictures of the way there and back.
    quick() { touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.01; done; sleep 0.15; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
    title File; for n in 1 2 3; do at $(mid File); sleep 0.5; "$M" msg pointer $(mid Format) >/dev/null; sleep 0.0$((n * 4 - 3)); quick glide-$n; done
    "$M" msg pointer $(mid Edit) >/dev/null; sleep 0.05; "$M" msg pointer $(mid Tools) >/dev/null; sleep 0.06; "$M" msg pointer $(mid View) >/dev/null; quick glide-turned; sleep 0.5; has "passed over quickly, it ends at the last" '^View$' "$(open)"; quick glide-rest
    read -r x y w h <<<"$(q skiabar target card:menu)"; read -r _ tx _ <<<"$(S | grep -E " View\$" | head -1)"; has "in its place ($x, title $tx)" '^yes' "$([ $((x - tx)) -ge -8 ] && [ $((x - tx)) -le 8 ] && echo yes)"; key 0xff1b
    title File; key 0xff54; has "Down: the first" "page 0 on 'New'" "$(P)"; key 0xff53; has "Right: into its submenu" "page 1 on ''" "$(P)"; key 0xff54; has "Down in there" "page 1 on '.+'" "$(P)"
    key 0xff51; has "Left: out, on what it was" "page 0 on 'New'" "$(P)"; key 0xff52; has "Up: round the end" "page 0 on '.+'" "$(P)"; key 0xff53; has "Right on a plain one: the next title" '^Edit$' "$(open)"
    key 0xff1b; has "Escape closes it" '^$' "$(open)"; title Help; for i in $(seq 25); do key 0xff54; P | grep -q "on 'About LibreOffice" && break; done; key 0xff0d
else
    title Help; row "About LibreOffice.*"
fi
until_ok 20 'win "About LibreOffice"' && echo "PASS Help > About" || echo "FAIL no About"
H
cat >"$tmp/few.sh" <<'H'
echo "a line" >$run/a.txt; zenity --text-info --title="Harbour times" --filename=$run/a.txt >/dev/null 2>&1 & until_ok 30 'win "Harbour times"'; sleep 0.8
has "an app with nothing to give has its name" '^app\|' "$(titles)"
python3 -I - "$XDG_CONFIG_HOME/stillwater/plugins.json" $id <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); e = j["enabled"][sys.argv[2]]
e["permissions"] = [p for p in e["permissions"] if p != "menus.read"]; json.dump(j, open(sys.argv[1], "w"))
PY
sleep 2.5; has "menus.read taken back: no menus" 'shows no menus' "$(S)"; s=$(q pkg run $id/state); has "and the bar draws on" 'draws=true' "$s"; has "with the name" 'front=Zenity' "$s"; shot taken-back
at 400 400; at 0 0; at 1 0; until_ok 12 'q appmenu show | grep -q ^shown' && echo "PASS the corner's menu pill is back" || echo "FAIL no pill"
H
one() {
    local run=/tmp/msc-macmenu-$1${HOSTED:+-hosted}${DARK:+-dark}; rm -rf "$run"; mkdir -p "$run/shots" "$tmp/conf-$1/MyShell"
    cp "$root/data/defaults/TelemetryService.conf" "$tmp/conf-$1/MyShell/"; sed -i 's/^appMenuCorner=.*/appMenuCorner=true/' "$tmp/conf-$1/MyShell/TelemetryService.conf"
    printf '\n[AppAutomation]\ncom.microsoft.VSCode=atspi\ncode=atspi\n' >>"$tmp/conf-$1/MyShell/TelemetryService.conf"
    { echo "player=$root/scripts/probe/mpris_player.py WAIT=${WAIT:-0} tmp=$tmp run=$run pkg=$pkg DARK=${DARK:-} HOSTED=${HOSTED:-}"; cat "$tmp/lib.sh" "$tmp/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$M" msg quit >/dev/null'; } >"$tmp/run-$1.sh"
    MYSHELL_CORE_HEADLESS_SHOTS=$run/shots timeout 100 "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n "macmenu-run-$1${HOSTED:+-hosted}${DARK:+-dark}" -C "$tmp/conf-$1" -- "bash $tmp/run-$1.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-nautilus chrome code calc few}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-nautilus chrome code calc few}; do
    f=/tmp/msc-macmenu-$r${HOSTED:+-hosted}${DARK:+-dark}/answers.txt; echo "== $r"; cat "$f"
    grep -q '^SKIP\|^finished' "$f" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }
    ! grep -q '^FAIL' "$f" || rc=1
done
exit $rc
