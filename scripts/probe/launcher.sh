#!/usr/bin/env bash
# The launcher, headless: the nine places (pins on tiles, what it picked by itself under "Frequent" and "New"), the pin in a
# cell's corner, an app's menu out of the pointer (mouse, keyboard, off its edge, growing and shrinking), search, all apps.
# PASS/FAIL lines, pictures in /tmp/msc-launcher-<part>/. DARK=1: the dark theme. ONLY="bottom top side"
#   scripts/probe/launcher.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/run.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
move() { "$MSC_BIN" msg pointer $1 $2 >/dev/null; sleep 0.15; }
clickat() { move $1 $2; "$MSC_BIN" msg pointer $1 $2 press ${3:-} >/dev/null; sleep 0.06; "$MSC_BIN" msg pointer $1 $2 release ${3:-} >/dev/null; sleep 0.7; }
key() { "$MSC_BIN" msg key $1 ${2:-} >/dev/null; sleep 0.35; }
shot() { sleep 0.3; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $3"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: $3"; else echo "PASS $1"; fi; }
st() { q skiabar state | grep -E '^(start|place) '; }
kinds() { st | sed -n 's/^place [0-9] \([a-z]*\) .*/\1/p' | tr '\n' ' '; }
place() { st | grep "^place $1 " | sed 's/.* \(-\?[0-9]*\),\(-\?[0-9]*\) \([0-9]*\)x\([0-9]*\)$/\1 \2 \3 \4/'; }  # x y w h
who() { st | grep "^place $1 " | cut -d' ' -f4; }
mid() { set -- $(place $1); echo $(($1 + $3 / 2)) $(($2 + $4 / 2)); }
pin() { set -- $(place $1); echo $(($1 + $3 - 15)) $(($2 + 15)); }
menubox() { st | sed -n 's/^start .* menu [^ ]* \(-\?[0-9]*\),\(-\?[0-9]*\) \([0-9]*\)x\([0-9]*\)$/\1 \2 \3 \4/p'; }
[ -z "${DARK:-}" ] || q dark on >/dev/null
# An app installed now.
for d in $run/home/.local/share/applications $run/data/applications; do
    mkdir -p $d; printf '[Desktop Entry]\nType=Application\nName=Harbour Tide Viewer\nExec=true\nIcon=weather-clear\n' >$d/org.example.Harbour.desktop
done
sleep 2.5
set -- $(q skiabar target start); clickat $(($1 + $3 / 2)) $(($2 + $4 / 2)); move 5 5
has "it opens on the places" '^start [0-9]+,[0-9]+ 400x444 pinned$' "$(st)"
has "pins first, then the frequent, then the new" '^(pinned ){3}(frequent )+new ' "$(kinds)"
shot 0-places
# A click on a picked one's pin.
app=$(who 3); move $(mid 3); shot 1-hover; clickat $(pin 3); sleep 0.6
has "its pin: pinned, after the others" "^place 3 pinned $app " "$(st)"; has "and still open" '^start .* pinned$' "$(st)"
first=$(who 0); clickat $(pin 0); sleep 0.6; hasnt "a pin of ours: off" "pinned $first " "$(st)"
app=$(who 3); clickat $(pin 3); sleep 0.6; has "the next goes after the others, not in the gap" "^place 3 pinned $app " "$(st)"
# The menu, out of the pointer.
beside() { set -- $(st | head -1 | grep -oE '[0-9]+' | head -4); echo $(($1 + 392)) $(($2 + 8)); }
grab() { touch $run/shots/shot; until ls $run/shots/*.png >/dev/null 2>&1; do sleep 0.01; done; while [ -e $run/shots/shot ]; do sleep 0.01; done; sleep 0.05; for g in $run/shots/*.png; do mv "$g" $run/$1.png; done; }
set -- $(mid 0); x=$1 y=$2; move $x $y; "$MSC_BIN" msg pointer $x $y press right >/dev/null; "$MSC_BIN" msg pointer $x $y release right >/dev/null
for n in 1 2 3; do grab 2-grow-$n; done; sleep 0.5
set -- $(menubox); has "a right click: its menu, a corner at the pointer" "^$x " "$1 "; shot 3-menu
clickat $(beside); hasnt "a click beside it only shuts it" ' menu ' "$(st)"; has "the launcher stays" '^start .* pinned$' "$(st)"
clickat $(mid 5) right; set -- $(menubox); L=($(st | head -1 | grep -oE '[0-9]+' | head -4))
has "near the edge it keeps inside" yes "$([ $(($1 + $3)) -le $((L[0] + L[2])) ] && [ $(($2 + $4)) -le $((L[1] + L[3])) ] && echo yes)"; shot 4-menu-corner
app=$(who 3); clickat $(mid 3) right; has "a right click on another: that one's" " menu $app " "$(st)"; key 0xff1b; hasnt "Escape shuts it" ' menu ' "$(st)"
app=$(who 2); clickat $(mid 2) right; set -- $(menubox); clickat $(($1 + 60)) $(($2 + $4 - 110)); sleep 0.6
hasnt "Unpin from start" "pinned $app " "$(st)"; hasnt "which shuts the menu" ' menu ' "$(st)"
key 0xff67; has "the Menu key" ' menu ' "$(st)"; key 0xff54; shot 5-menu-key; key 0xff1b
# Search and all apps.
for k in 0x73 0x65 0x74; do key $k; done; has "typing searches" '^start .* search$' "$(st)"; shot 6-search; key 0xff1b
set -- $(st | head -1 | grep -oE '[0-9]+' | head -4); clickat $(($1 + $3 - 50)) $(($2 + $4 - 28)); has "All apps" '^start .* all$' "$(st)"; move $(($1 + 80)) $(($2 + 100)); shot 7-all
key 0xff1b; has "Escape: the places" '^start .* pinned$' "$(st)"; key 0xff1b; sleep 0.5; has "Escape: shut" '^start shut' "$(q skiabar state)"
echo finished
EOS
part() {  # NAME LAYOUT
    local p=$1 layout=$2 c="$seed/$1/config/MyShell/TelemetryService.conf"
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/shots"
    sed '/^\[Dock\]/d;/^pinnedApps=/d;/^\[Launcher\]/,/^$/d' "$root/data/defaults/TelemetryService.conf" >"$c"
    printf '\n[Dock]\npinnedApps=org.gnome.Nautilus.desktop\n\n[Launcher]\nquickPins=google-chrome.desktop, org.gnome.Ptyxis.desktop, mpv.desktop\n\n[AppLaunchCounts]\n' >>"$c"
    printf '%s\n' org.gnome.TextEditor.desktop=19 org.gnome.Papers.desktop=16 org.gnome.Calculator.desktop=12 org.gnome.Settings.desktop=9 >>"$c"
    echo "$(id -u) $layout" >"$seed/$p/config/stillwater/shell_layout.conf"
    MYSHELL_CORE_HEADLESS=1440x900 MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" \
        "$root/scripts/headless-shell.sh" -S -s true -t 75 -n "launcher-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "run=/tmp/msc-launcher-$p root=$root part=$p; ln -s $seed/$p/shots \$run/shots; (. $seed/run.sh); \"\$MSC_BIN\" msg quit" >/dev/null || true
    sed "s/^/[$p] /" "/tmp/msc-launcher-$p/extra.log" >"$seed/$p.out"
}
only=" ${ONLY:-bottom top side} "
[[ $only == *" bottom "* ]] && part bottom "bottombar islands left shrink" &
[[ $only == *" top "* ]] && part top "topbar compact" &
[[ $only == *" side "* ]] && part side "sidebar islands right shrink" &
wait
cat "$seed"/*.out | grep -E 'PASS|FAIL|finished'
for f in "$seed"/*.out; do grep -q finished "$f" || { echo "FAIL $(basename "$f" .out): cut off"; exit 1; }; done
! grep -q FAIL "$seed"/*.out
