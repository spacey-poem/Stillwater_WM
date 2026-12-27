#!/usr/bin/env bash
# The built-in bars' app icons, headless: the menu over the icon that was right-clicked (its place, the same icon again,
# another one, Escape and Force stop's question, home's, a pin's, minimize and restore from it, the icon gone, a reload) on the
# bottom bar, the top bar and the side bar; the islands keep theirs grown out of the dock. The bottom bar's marks and its line
# of what plays are in the pictures.
# PASS/FAIL lines, pictures in /tmp/msc-barapps-<part>/. DARK=1: the dark theme. ONLY="bottom top side islands"
#   scripts/probe/bar_apps.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/run.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
at() { set -- $(q skiabar target "$1"); echo "$(($1 + $3 / 2)) $(($2 + $4 / 2))"; }
clickat() { "$MSC_BIN" msg pointer $1 $2 >/dev/null; sleep 0.12; "$MSC_BIN" msg pointer $1 $2 press ${3:-} >/dev/null; sleep 0.06; "$MSC_BIN" msg pointer $1 $2 release ${3:-} >/dev/null; sleep 0.7; }
click() { clickat $(at "$1") ${2:-}; }
shot() { sleep 0.3; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $3"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: $3"; else echo "PASS $1"; fi; }
menu() { q skiabar state | grep '^iconmenu'; }
esc() { "$MSC_BIN" msg key 0xff1b >/dev/null; sleep 0.6; }
box() { set -- $(sed -n 's/^iconmenu [^ ]* \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\).*/\1 \2 \3 \4/p' <<<"$(menu)"); X=${1:-0} Y=${2:-0} W=${3:-0} H=${4:-0}; }
win() { q launches | grep -i "$1" | grep -oE '^window [0-9]+' | cut -d' ' -f2 | head -1; }
[ -z "${DARK:-}" ] || q dark on >/dev/null
python3 "$root/scripts/probe/mpris_player.py" $run >/dev/null 2>&1 &
P=$root/build/probe/hosted_probe
$P 90 org.gnome.TextEditor@0 >/dev/null 2>&1 & sleep 1.2
$P 90 org.gnome.Calculator@0 >/dev/null 2>&1 & calc=$!; sleep 1.2
$P 90 org.gnome.clocks@0 >/dev/null 2>&1 & sleep 1.4
T=$(win texteditor) C=$(win calculator) K=$(win clocks)
"$MSC_BIN" msg pointer 700 400 >/dev/null; sleep 0.6; shot 0-bar
if [ "$part" = islands ]; then
    click win:$T right; has "the islands have no card" '^iconmenu shut' "$(menu)"; shot 1-menu; esc
    echo finished; exit 0
fi
click win:$T right; has "a right click: its menu" "^iconmenu win:$T " "$(menu)"; shot 1-menu
box; set -- $(at win:$T) $(q skiabar target win:$T); ix=$1 iy=$2 tx=$3 ty=$4 tw=$5 th=$6
case $part in
bottom) place="$((ix >= X && ix <= X + W && Y + H <= ty && ty - Y - H < 24))" ;;
top) place="$((ix >= X && ix <= X + W && Y >= ty + th && Y - ty - th < 24))" ;;
side) place="$(((X >= tx + tw || X + W <= tx) && iy >= Y && iy <= Y + H))" ;;
esac
has "at its icon" '^1$' "$place"
click win:$T right; has "the same icon again shuts it" '^iconmenu shut' "$(menu)"
click win:$T right; click win:$K right; has "another icon has its own" "^iconmenu win:$K " "$(menu)"
clickat 700 420; has "a press elsewhere shuts it" '^iconmenu shut' "$(menu)"
click win:$C right; box; clickat $((X + W - 50)) $((Y + H - 26)); has "Force stop asks" 'asking' "$(menu)"; shot 2-asks
esc; has "Escape takes the question back" "^iconmenu win:$C [^a]*$" "$(menu)"; esc; has "then shuts it" '^iconmenu shut' "$(menu)"
click home right; has "home has one" '^iconmenu home ' "$(menu)"; shot 3-home; esc
click pin:org.gnome.Nautilus right; has "a pin has one" '^iconmenu pin:org.gnome.Nautilus ' "$(menu)"; shot 4-pin; esc
click win:$C right; box; clickat $((X + 40)) $((Y + 60 + 16 + 26)); sleep 1.2; has "Minimize from it" '^[0-9]' "$(q skiabar target min:$C)"; has "it is done" '^iconmenu shut' "$(menu)"; shot 5-minimized
click min:$C right; has "the minimized one's" "^iconmenu min:$C " "$(menu)"; shot 6-min-menu; box; clickat $((X + 40)) $((Y + 60 + 16 + 26)); sleep 1.2; has "Restore from it" '^[0-9]' "$(q skiabar target win:$C)"
click win:$C right; kill $calc; sleep 1.4; has "its window went: so does it" '^iconmenu shut' "$(menu)"
click win:$T right; q reload >/dev/null; sleep 2.6; has "after a reload" '^iconmenu shut' "$(menu)"
click win:$T right; has "and again" "^iconmenu win:$T " "$(menu)"
echo finished
EOS
part() {
    local p=$1 layout=$2
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/shots"
    cp "$root/data/defaults/TelemetryService.conf" "$seed/$p/config/MyShell/"
    sed -i '/^\[Dock\]/d;/^pinnedApps=/d' "$seed/$p/config/MyShell/TelemetryService.conf"
    printf '\n[Dock]\npinnedApps=org.gnome.Nautilus.desktop, org.gnome.TextEditor.desktop\n' >>"$seed/$p/config/MyShell/TelemetryService.conf"
    echo "$(id -u) $layout" >"$seed/$p/config/stillwater/shell_layout.conf"
    MYSHELL_CORE_HEADLESS=1440x900 MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" \
        "$root/scripts/headless-shell.sh" -S -s true -t 75 -n "barapps-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "run=/tmp/msc-barapps-$p root=$root part=$p; ln -s $seed/$p/shots \$run/shots; (. $seed/run.sh); \"\$MSC_BIN\" msg quit" >/dev/null || true
    sed "s/^/[$p] /" "/tmp/msc-barapps-$p/extra.log" >"$seed/$p.out"
}
only=" ${ONLY:-bottom top side islands} "
[[ $only == *" bottom "* ]] && part bottom "bottombar islands left shrink" &
[[ $only == *" top "* ]] && part top "topbar compact" &
wait
[[ $only == *" side "* ]] && part side "sidebar bar left shrink" &
[[ $only == *" islands "* ]] && part islands "sidebar islands right shrink" &
wait
cat "$seed"/*.out | grep -E 'PASS|FAIL|finished'
for f in "$seed"/*.out; do grep -q finished "$f" || { echo "FAIL $(basename "$f" .out): cut off"; exit 1; }; done
! grep -q FAIL "$seed"/*.out
