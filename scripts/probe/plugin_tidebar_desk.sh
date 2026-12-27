#!/usr/bin/env bash
# Tidebar's launcher, menus and notifications (packages/tidebar src/popouts/desk.rs), headless
# (docs/plugins.md "Bars that draw their popouts"): PASS/FAIL lines and screenshots in /tmp/msc-tidedesk-*/.
# Four short runs side by side: the launcher (search, keys), an app's menu in it and the swipe, the menus of a
# window and a tray icon, the notifications.
#   scripts/probe/plugin_tidebar_desk.sh [PLUGIN.so]        DARK=1: the dark theme; ONLY=launcher|sheet|menus|notes
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.example.tidebar/shell.wasm" ] || { echo "no $pkgs/dev.example.tidebar (packages/tidebar/build.sh)" >&2; exit 1; }
[ -x "$root/build/probe/hosted_probe" ] || "$root/scripts/probe/build.sh" >/dev/null
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
# The helpers are the other popouts probe's.
sed -n "/common.sh\" <<'EOS'/,/^EOS/p" "$root/scripts/probe/plugin_tidebar_popouts.sh" | sed '1d;$d' >"$seed/common.sh"
cat >>"$seed/common.sh" <<'EOS'
rclick() { move $1 $2; sleep 0.15; move $1 $2 press right; sleep 0.08; move $1 $2 release right; }
key() { "$MSC_BIN" msg key $1 ${2:-} >/dev/null; sleep ${T:-0.25}; }
type() { local i; for ((i = 0; i < ${#1}; i++)); do T=0.06 key $(printf '0x%x' "'${1:i:1}"); done; sleep 0.4; }
app() {  # ID NAME GENERIC: a made-up app; opening it leaves a line in $run/ran
    mkdir -p "$HOME/.local/share/applications"
    printf '[Desktop Entry]\nType=Application\nName=%s\nGenericName=%s\nIcon=applications-games\nExec=sh -c "echo %s >>%s/ran"\nActions=ferry;\n[Desktop Action ferry]\nName=Call the ferry\nExec=sh -c "echo %s-ferry >>%s/ran"\n' \
        "$2" "$3" "$1" "$run" "$1" "$run" >"$HOME/.local/share/applications/$1.desktop"
}
ran() { sleep 0.8; cat $run/ran 2>/dev/null || true; }
notify() { gdbus call --session -d org.freedesktop.Notifications -o /org/freedesktop/Notifications -m org.freedesktop.Notifications.Notify "$@" >/dev/null; }
# Where the bar drew the slot whose line in its report matches $1 (the tray icon: its key is the app's bus name).
slot() {
    local b; b=$(q skiabar target start | { read -r x y w h && echo $((y + h / 2)); })
    q pkg run dev.example.tidebar/state | grep -E "$1" | head -1 | sed -E 's/^[^ ]+ ([0-9]+),[0-9]+,([0-9]+),.*/\1 \2/' | { read -r x w && echo $((x + w / 2)) $b; }
}
EOS

cat >"$seed/launcher.sh" <<'EOS'
app probe-harbour "Zz Harbour Viewer" "Chart viewer"; app probe-tide "Zz Tide Tables" "Almanac"
start
open start; s=$(pop); has "the start tile opens the plugin's launcher" '^launcher apps [1-9]' "$s"
shot launcher
on power; sleep 0.6; has "its power button opens the system's own power menu" 'session: menu' "$(q session)"; shot power
has "and the launcher closes for it" '^closed' "$(pop)"; key 0xff1b; sleep 0.4; has "which Escape closes" 'session: idle' "$(q session)"; open start
type "zz har"; s=$(pop); has "typing searches" "query 'zz har' shown 1 picked 'Zz Harbour Viewer'" "$s"
shot search
key 0xff0d; has "Enter opens it" '^probe-harbour$' "$(ran)"; has "and the launcher closes" '^closed' "$(pop)"
open start; type "almanac"; has "by what it is, too" "picked 'Zz Tide Tables'" "$(pop)"
key 0xff1b; has "Escape clears the search first" "^launcher .*query ''" "$(pop)"
type "qqqq"; has "nothing by that name" "shown 0 " "$(pop)"; shot nothing; key 0xff1b
key 0xff54; key 0xff53; has "the arrows pick" "picked '[^']+'" "$(pop)"; tail -1 <<<"$(pop)"
pop >/dev/null; sleep 3; has "at rest nothing is painted" 'frames=[0-2] ' "$(pop)"
key 0xff1b; has "Escape closes it" '^closed' "$(pop)"
EOS

cat >"$seed/sheet.sh" <<'EOS'
app probe-harbour "Zz Harbour Viewer" "Chart viewer"; app probe-tide "Zz Tide Tables" "Almanac"
start
open start
type "tide tab"; rclick $(spot "app/Zz Tide Tables"); sleep 0.7
s=$(pop); has "a right click brings the app's menu up in it" "sheet menu 'Zz Tide Tables'" "$s"
shot sheet
on "menu/Pinned here"; has "the menu stays for a switch" "sheet menu" "$(pop)"; sleep 2.5
on "menu/Call the ferry"; has "the app's own action" '^probe-tide-ferry$' "$(ran)"
open start; s=$(pop); has "it is a buoy now" 'pinned/Zz Tide Tables=' "$s"; shot pinned
key 0xff1b
"$MSC_BIN" msg swipe 0 -300 >/dev/null; sleep 1; a=$(pop | head -1); "$MSC_BIN" msg swipe 0 300 >/dev/null; sleep 1; b=$(pop | head -1)
if [ "${a%% *}" != "${b%% *}" ] && grep -q launcher <<<"$a$b"; then echo "PASS a swipe opens it, the other way closes it"; else echo "FAIL swipes: '$a' then '$b'"; fi
key 0xff1b
revoke apps.control
open start; has "without apps.control the built-in one opens" '^closed|^$' "$(pop | head -1)"
shot builtin
EOS

cat >"$seed/menus.sh" <<'EOS'
app probe-harbour "Zz Harbour Viewer" "Chart viewer"
start
$probes/hosted_probe 50 probe-harbour@0 >$run/hosted.log 2>&1 &
python3 -u $scripts/sni_tray.py >$run/tray.log 2>&1 & tray=$!
sleep 2
win=$(q launches | grep -oE '^window [0-9]+' | tail -1 | cut -d' ' -f2)
rclick $(centre win:$win); sleep 1
s=$(pop); has "a right click on a window's icon: the plugin's menu" "^menu 'Zz Harbour Viewer'" "$s"
shot window
on "menu/Pinned to the bar"; sleep 2; has "a switch keeps it open" '^menu' "$(pop)"; shot switched
key 0xff1b; sleep 0.4; rclick $(centre win:$win); sleep 1
on "menu/Force stop"; sleep 0.6; shot sure; has "force stop: the plugin's menu is gone, the host asks" '^closed' "$(pop)"
key 0xff1b; sleep 0.5; has "Escape says no" "window $win " "$(q launches)"; grep -qh 'force stop of Zz Harbour Viewer: no' $run/*.log && echo "PASS on the host's own card" || echo "FAIL on the host's own card"
rclick $(centre win:$win); sleep 1
on "menu/Minimize"; has "it minimizes, and the menu goes" '^closed' "$(pop)"
sleep 0.5; has "the window is minimized" '[0-9]' "$(q skiabar target min:$win)"
rclick $(centre min:$win); sleep 1; has "its tile's menu offers it back" 'menu/Restore=' "$(pop)"
on "menu/Call the ferry"; has "the app's own action" '^probe-harbour-ferry$' "$(ran)"

rclick $(slot 'Status.*icon= '); sleep 1.2
s=$(pop); has "a tray icon's menu is the plugin's too" 'menu/Quit Test Tray=' "$s"; shot tray
on "menu/Submenu"; s=$(pop); has "its submenu" 'page 1' "$s"; has "with its items" 'menu/Subitem Beta=' "$s"; shot submenu
on "menu/Subitem Beta"; has "one of them reaches the app" '32' "$(cat $run/tray.log)"; has "and closes it" '^closed' "$(pop)"
EOS

cat >"$seed/notes.sh" <<'EOS'
start
notify Harbour 0 "" "Ferry at the pier" "Boarding from <b>gate 2</b> in ten minutes. Bring the ticket, the bicycle and something warm: it is windy out on the water tonight, and the kiosk is shut until spring." '["board","Board now","later","Later"]' "{\"image-path\":<\"$run/pic.png\">}" 3000
notify Harbour 0 "" "Tide is turning" "Low water at 18:40." '["default","Open"]' '{}' 3000
notify Harbour 0 "" "Gale warning" "Stay ashore." '[]' '{"urgency":<byte 2>}' 3000
gdbus monitor --session -d org.freedesktop.Notifications >$run/monitor.log 2>&1 & sleep 0.6
open sc:notifications; s=$(pop); has "the bell opens the plugin's list" '^notifications 3' "$s"; shot notes
on "action/Board now"; has "an action reaches the app" "ActionInvoked.*'board'" "$(cat $run/monitor.log)"; has "and the note is dealt with" '^notifications 2' "$(pop)"
move $(spot "note/Gale warning"); sleep 0.4; on "dismiss/Gale warning"; has "the cross dismisses one" '^notifications 1' "$(pop)"
on do-not-disturb; has "do not disturb" 'dnd true' "$(pop)"; on do-not-disturb
on clear; has "clear all" '^notifications 0' "$(pop)"; shot calm
key 0xff1b
has "an action nobody asked for is refused" 'unasked: false' "$(q pkg run dev.example.tidebar/unasked)"
revoke notifications.read
open sc:notifications; has "without the permission it isn't the plugin's" '^closed|^$' "$(pop | head -1)"; shot builtin
EOS
python3 -c "from PIL import Image; im = Image.new('RGB', (300, 200), (30, 90, 160)); im.paste((240, 160, 60), (90, 40, 210, 160)); im.save('$seed/pic.png')"
one() {
    local run=/tmp/msc-tidedesk-$1; rm -rf "$run"; mkdir -p "$run"
    { echo '#!/bin/bash'; echo "run=$run pkgs=$pkgs probes=$root/build/probe scripts=$root/scripts/probe"; cat "$seed/common.sh"; echo "mkdir -p \$run/shots; cp $seed/pic.png \$run/"; cat "$seed/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/$1.run.sh"
    MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n "tidedesk-$1" -- "bash $seed/$1.run.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-launcher sheet menus notes}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-launcher sheet menus notes}; do echo "== $r"; cat "/tmp/msc-tidedesk-$r/answers.txt"; grep -qx finished "/tmp/msc-tidedesk-$r/answers.txt" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }; grep -q '^FAIL' "/tmp/msc-tidedesk-$r/answers.txt" && rc=1; done
exit $rc
