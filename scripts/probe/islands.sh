#!/usr/bin/env bash
# The sidebar as islands and as the side bar, headless: the bell under the clock, the status icons one to a row over the Control button, the
# shortcuts in an island of their own over the launcher, the app icons' size and the column with it, what goes into the more
# button and then into one island on a short screen, a minimize landing on its small icon, the popouts beside their islands.
# Sessions side by side: "tall" (1440x900), "short" (1280x620), "crowd" (many shortcuts, a numbered workspace, opaque cards), "big" (40 px icons, the left edge, 1.5x);
# "side" (the side bar: two buttons to a row, its icon size, popouts beside their buttons) and "sideshort" (1280x540, the left edge).
# "big" and "side" also move Settings' slider (SLIDER_X, SLIDER_Y, and "side" SIDE_X, SIDE_Y: where it is, if the page changes).
# PASS/FAIL lines, pictures in /tmp/msc-islands-<part>/. DARK=1: the dark theme. ONLY="tall short crowd big side sideshort"
#   scripts/probe/islands.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/run.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
t() { q skiabar target "$1"; }
at() { set -- $(t "$1"); echo "$(($1 + $3 / 2)) $(($2 + $4 / 2))"; }
clickat() { "$MSC_BIN" msg pointer $1 $2 >/dev/null; sleep 0.12; "$MSC_BIN" msg pointer $1 $2 press ${3:-} >/dev/null; sleep 0.06; "$MSC_BIN" msg pointer $1 $2 release ${3:-} >/dev/null; sleep 0.7; }
click() { clickat $(at "$1") ${2:-}; }
away() { "$MSC_BIN" msg pointer 640 300 >/dev/null; sleep 0.4; }
shot() { sleep 0.3; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $3"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: $3"; else echo "PASS $1"; fi; }
is() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: $2, not $3"; fi; }
esc() { "$MSC_BIN" msg key 0xff1b >/dev/null; sleep 0.6; }
wm() { python3 -c 'import os, socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall((" ".join(sys.argv[1:]) + "\n").encode()); s.settimeout(0.3)
try:
    while True: print(s.recv(4096).decode())
except OSError: pass' "$@"; }
win() { q launches | grep -i "$1" | grep -oE '^window [0-9]+' | cut -d' ' -f2 | head -1; }
x() { set -- $(t "$1"); echo $1; }; y() { set -- $(t "$1"); echo $2; }; w() { set -- $(t "$1"); echo $3; }; h() { set -- $(t "$1"); echo $4; }
order() { local last=-1 k; for k in "$@"; do set -- $(t $k); [ "${2:-x}" -gt $last ] 2>/dev/null || { echo "$k at ${2:-nowhere} after $last"; return; }; last=$2; done; echo in order; }
[ -z "${DARK:-}" ] || q dark on >/dev/null
python3 "$root/scripts/probe/mpris_player.py" $run >/dev/null 2>&1 &
P=$root/build/probe/hosted_probe
$P 90 org.gnome.TextEditor@0 >/dev/null 2>&1 & sleep 1.2
$P 90 org.gnome.Calculator@0 >/dev/null 2>&1 & sleep 1.2
away; T=$(win texteditor) C=$(win calculator)
case $part in
tall)
    shot 0-bar
    is "top to bottom" "$(order clock bell status:audio status:wifi status:bluetooth status:battery square media home win:$T win:$C sc:clipboard more start)" "in order"
    is "a status icon to a row" "$(x status:audio) $(w status:audio)" "$(x status:wifi) $(w status:wifi)"
    is "an app's cell: 32 px and a little" "$(w win:$C)" 38
    is "the column as it was" "$(w start)" 46
    click bell; has "the bell opens the notifications" 'bell open' "$(q skiabar state)"; shot 1-bell; esc
    click square; has "Control" '^control overview ' "$(q skiabar state)"; shot 2-control; esc
    click more; s="$(q skiabar state)"; has "the shortcuts" '^shortcuts [0-9]' "$s"; shot 3-shortcuts
    set -- $(sed -n 's/^shortcuts \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\)/\1 \2 \3 \4/p' <<<"$s")
    has "beside their island" '^1$' "$(($1 + $3 <= $(x more) && $(x more) - $1 - $3 < 24 && $2 <= $(y more) && $2 + $4 >= $(y more)))"; esc
    click sc:clipboard; shot 4-clipboard; esc
    click media; shot 5-media; esc
    click win:$T right; has "the dock's own menu, no card" '^iconmenu shut' "$(q skiabar state)"; shot 6-menu; esc; away
    wm MINIMIZE_WINDOW $C >/dev/null; sleep 1.6; has "minimized, in the tray" '^1$' "$(($(y min:$C) - $(y win:$T) > 48))"; away; shot 7-minimized
    click min:$C; sleep 0.9; is "and back" "$(($(y win:$C) - $(y win:$T)))" 38
    wm SET_ISLAND_ICON 44 >/dev/null; sleep 1; is "44 px: the cell" "$(w win:$C)" 50; is "the column with it" "$(w start)" 58; away; shot 8-44px
    wm SET_ISLAND_ICON 20 >/dev/null; sleep 1; is "20 px: the cell" "$(w win:$C)" 26; is "the column no narrower" "$(w start)" 46; away; shot 9-20px
    wm SET_ISLAND_ICON 500 >/dev/null; has "at most 44" 'ISLAND_ICON 44' "$(wm GET_ISLAND_ICON)"
    wm SET_ISLAND_ICON 36 >/dev/null; q reload >/dev/null; sleep 2.6; has "kept over a reload" 'ISLAND_ICON 36' "$(wm GET_ISLAND_ICON)"; is "and drawn" "$(w win:$C)" 42
    wm SET_SIDEBAR_STYLE bar right >/dev/null; sleep 1.5; away; shot 10-bar-style; wm SET_SIDEBAR_STYLE islands right >/dev/null; sleep 1.5; is "the bar style and back" "$(w win:$C)" 42
    ;;
short)
    shot 0-bar
    is "two to a row" "$(y status:audio)" "$(y status:wifi)"
    is "one island: the launcher straight under the apps" "$(order clock bell status:audio square media home win:$T win:$C start)" "in order"
    has "the more button is up there" '^1$' "$(($(y more) < $(y media)))"
    is "a pinned shortcut opens from it" "$(t sc:clipboard)" "$(t more)"
    click more; has "the shortcuts" '^shortcuts [0-9]' "$(q skiabar state)"; shot 1-shortcuts; esc
    wm MINIMIZE_WINDOW $C >/dev/null; sleep 1.4; away; shot 2-minimized; has "it still lands in the tray" '^1$' "$(($(y min:$C) - $(y win:$T) > 48))"
    ;;
crowd)
    q fixed move 3 >/dev/null; sleep 1.2; away; shot 0-bar  # the calculator in numbered workspace 3's well
    is "all the shortcuts there is room for, in order" "$(order start)$(order sc:clipboard sc:screenshot more start)" "in orderin order"
    has "an island between the media and the launcher" '^1$' "$(($(y sc:clipboard) > $(y win:$C)))"
    for i in 1 2 3; do $P 90 org.gnome.clocks@0 >/dev/null 2>&1 & sleep 1.2; done; away; shot 1-more-apps
    has "more apps: the shortcuts give way" '^1$' "$(($(y sc:overview) == $(y more)))"; shot 2-folded
    ;;
side)
    q fixed move 3 >/dev/null; sleep 1.2; away; shot 0-bar
    is "top to bottom" "$(order clock bell status:audio status:bluetooth square media home win:$T win:$C sc:clipboard more start)" "in order"
    is "two to a row" "$(y status:audio) $(y sc:clipboard)" "$(y status:wifi) $(y sc:settings)"
    is "an app's cell: 42 px and a little" "$(w win:$C)" 46; is "the bar as it was" "$(w start)" 46
    click bell; has "the bell opens the notifications" 'bell open' "$(q skiabar state)"; shot 1-bell; esc
    click square; has "Control" '^control overview ' "$(q skiabar state)"; shot 2-control; esc
    click more; s="$(q skiabar state)"; has "the shortcuts" '^shortcuts [0-9]' "$s"; shot 3-shortcuts
    set -- $(sed -n 's/^shortcuts \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\)/\1 \2 \3 \4/p' <<<"$s")
    has "beside their button" '^1$' "$(($1 + $3 <= $(x more) && $2 <= $(y more) && $2 + $4 >= $(y more)))"; esc
    click sc:clipboard; shot 4-clipboard; esc; click media; shot 5-media; esc
    click win:$T right; has "an icon's menu is its own card" "^iconmenu win:$T " "$(q skiabar state)"; shot 6-menu; esc; away
    wm MINIMIZE_WINDOW $T >/dev/null; sleep 1.6; has "minimized, in the tray" '^1$' "$(($(y min:$T) > $(y win:$C) + 46))"; away; shot 7-minimized
    click min:$T; sleep 0.9; is "and back" "$(order win:$T win:$C)" "in order"
    wm SET_SIDE_ICON 64 >/dev/null; sleep 1; is "64 px: the cell" "$(w win:$C)" 68; away; shot 8-64px
    wm SET_SIDE_ICON 28 >/dev/null; sleep 1; is "28 px: the cell" "$(w win:$C)" 32; has "too narrow for two: one to a row" '^1$' "$(($(y status:wifi) > $(y status:audio)))"; away; shot 9-28px
    wm SET_SIDE_ICON 48 >/dev/null; q reload >/dev/null; sleep 2.6; has "kept over a reload" 'SIDE_ICON 48' "$(wm GET_SIDE_ICON)"; is "and drawn" "$(w win:$C)" 52
    has "the islands keep theirs" 'ISLAND_ICON 32' "$(wm GET_ISLAND_ICON)"
    settings=$root/build/tools/settings/stillwater-settings
    if [ -x $settings ]; then
        MYSHELL_KIT_PARTIAL=0 $settings --page desktop --section dock >$run/settings.log 2>&1 & sleep 4.5
        clickat ${SIDE_X:-1240} ${SIDE_Y:-793}; sleep 0.6; has "Settings' slider sets it" 'SIDE_ICON 5[2-8]' "$(wm GET_SIDE_ICON)"; shot 10-slider
    fi
    ;;
sideshort)
    shot 0-bar
    has "a pair reads left to right on the left edge too" '^1$' "$(($(x status:audio) < $(x status:wifi)))"
    is "all the buttons in one block" "$(order clock bell status:audio square media home win:$T win:$C start)" "in order"
    has "the more button is up there" '^1$' "$(($(y more) < $(y media)))"; click more; shot 1-shortcuts; esc
    ;;
big)
    shot 0-bar
    is "40 px: the cell" "$(w win:$C)" 46; is "the column" "$(w start)" 54; has "on the left" '^4$' "$(x start)"
    click more; shot 1-shortcuts; esc; click status:audio; shot 2-sound; esc; click win:$T right; shot 3-menu; esc
    settings=$root/build/tools/settings/stillwater-settings
    if [ -x $settings ]; then
        # (Whole redraws: Settings' partial ones leave undrawn areas here, scripts/probe/settings_noise.sh.)
        MYSHELL_KIT_PARTIAL=0 $settings --page desktop --section dock >$run/settings.log 2>&1 & sleep 4.5; shot 4-settings
        has "Settings starts from the size in use" 'ISLAND_ICON 40' "$(wm GET_ISLAND_ICON)"
        clickat ${SLIDER_X:-560} ${SLIDER_Y:-680}; sleep 0.6; has "its slider sets it" 'ISLAND_ICON 2[0-9]' "$(wm GET_ISLAND_ICON)"; shot 5-slider
    fi
    ;;
esac
echo finished
EOS
part() {
    local p=$1 size=$2 edge=$3 look=${4:-islands}
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/shots"
    c="$seed/$p/config/MyShell/TelemetryService.conf"
    cp "$root/data/defaults/TelemetryService.conf" "$c"
    sed -i '/^\[Dock\]/d;/^pinnedApps=/d;/^quickPins=.*\\"/d;/^statusIcon_/d' "$c"
    grep -q '^\[TopBar\]' "$c" || printf '\n[TopBar]\n' >>"$c"
    sed -i 's/^\[TopBar\]/[TopBar]\nquickPins="[\\"clipboard\\",\\"settings\\"]"\nstatusIcon_audio=always\nstatusIcon_wifi=always\nstatusIcon_bluetooth=always\nstatusIcon_battery=always/' "$c"
    printf '\n[Dock]\npinnedApps=org.gnome.Nautilus.desktop\n' >>"$c"
    echo "$(id -u) sidebar $look $edge shrink" >"$seed/$p/config/stillwater/shell_layout.conf"
    if [ $p = crowd ]; then
        sed -i 's/^quickPins=.*/quickPins="[\\"clipboard\\",\\"screenshot\\",\\"settings\\",\\"overview\\"]"/;s/^dock=true/dock=false/' "$c"
    fi
    [ $p != big ] || echo 40 >"$seed/$p/config/stillwater/island_icon.conf"
    MYSHELL_CORE_HEADLESS=$size MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" \
        "$root/scripts/headless-shell.sh" -S -s true -t 60 -n "islands-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "run=/tmp/msc-islands-$p root=$root part=$p; ln -s $seed/$p/shots \$run/shots; (. $seed/run.sh); \"\$MSC_BIN\" msg quit" >/dev/null || true
    sed "s/^/[$p] /" "/tmp/msc-islands-$p/extra.log" >"$seed/$p.out"
}
only=" ${ONLY:-tall short crowd big side sideshort} "
[[ $only == *" tall "* ]] && part tall 1440x900 right &
{ [[ $only != *" short "* ]] || part short 1280x620 right; [[ $only != *" crowd "* ]] || part crowd 1440x820 right; } &
wait -n || true  # (three at a time)
[[ $only == *" side "* ]] && part side 1440x900 right bar &
wait -n || true
[[ $only == *" sideshort "* ]] && part sideshort 1280x540 left bar &
wait -n || true
[[ $only == *" big "* ]] && part big 2160x1500@1.5 left &
wait
cat "$seed"/*.out | grep -E 'PASS|FAIL|finished'
for f in "$seed"/*.out; do grep -q finished "$f" || { echo "FAIL $(basename "$f" .out): cut off"; exit 1; }; done
! grep -q FAIL "$seed"/*.out
