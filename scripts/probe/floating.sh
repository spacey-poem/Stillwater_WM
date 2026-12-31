#!/usr/bin/env bash
# Full UI mode (experimental: plugin roles/floating.cpp, core render/stack.rs), headless: each workspace tiled or floating.
#   strip   every workspace starts tiled, one of them floats; a number and a maximized window's their own; a reload
#   stack   heights: the active one on top, the rest evenly below, a dialog with its window; minimized and back
#   hand    moved by the title bar and Super+drag, resized by the edge (a window with no bar of ours too), back into reach
#   edge    dragged to the screen's edge: the next workspace, a new tiled one, held on the whole strip, Escape
#   number  the same from a numbered workspace, and unfolding over one that floats
#   bar     held on the bar: its workspace the other way and back, a bump, away again, more windows than fit
#   column  edges and bar with the bar at the side
#   zoom    dragged in the overview: onto the workspace, onto a number
#   button  the bar's button before the home icon, on every built-in bar: there and back
#   choice  the button on a number, where there's no choice, the mode off
#   start   workspaces that start floating: new ones, numbers, what is open stays
#   left    the same: a number left tiled, a reload, the edge's new one tiled, the mode off and on
#   switch  off with windows floating, on again
#   look    pictures: six over one another, glass, dark
#   settings  Settings > Desktop > Window arrangement's switch
# A session each, side by side.   [SPLIT=1] [ONLY="strip hand"] scripts/probe/floating.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ] && [ -z "${PART:-}" ]; then
    out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
    parts="${ONLY:-strip stack hand edge number bar column zoom button choice start left switch look settings}"
    for p in ${parts/edge/}; do
        while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do sleep 0.3; done
        PART=$p "$0" "$@" >"$out/$p" 2>&1 || touch "$out/$p.failed" &
    done; wait
    # By itself: it touches the edge for less than the wait there, and a busy machine draws a frame for longer.
    [[ " $parts " != *" edge "* ]] || PART=edge "$0" "$@" >"$out/edge" 2>&1 || touch "$out/edge.failed"
    for p in $parts; do echo "--- $p"; cat "$out/$p"; done
    ! ls "$out"/*.failed >/dev/null 2>&1; exit
fi
export PART MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1920x1080}"
. "$here/scripts/probe/in_session.sh" "floating-$PART" "$([ "$PART" = strip ] && echo 85 || echo 75)" true "$@"
R="$(dirname "$XDG_RUNTIME_DIR")"; [ -f "$R/core.log" ] || R="$XDG_RUNTIME_DIR"
q() { "$core" msg plugin "$@"; }
sock() { python3 "$here/scripts/probe/sock.py" 0.8 "$@" >/dev/null 2>&1; sleep 0.4; }
key() { "$core" msg realkey "$1" "$2" >/dev/null; }
super() { key 125 press; key "$1" press; key "$1" release; key 125 release; sleep 0.9; }
ptr() { "$core" msg pointer "$@" >/dev/null; sleep 0.04; }
# drag X Y DX DY [BUTTON]: pressed there, moved in steps, let go
drag() {
    ptr "$1" "$2"; sleep 0.15; ptr "$1" "$2" press ${5:-}
    for i in 1 2 3 4 5 6; do ptr $(($1 + $3 * i / 6)) $(($2 + $4 * i / 6)); done
    sleep 0.2; ptr $(($1 + $3)) $(($2 + $4)) release ${5:-}; sleep 0.7
}
open() {
    local n=$1; shift
    env PROBE_APP_ID="$n" PROBE_CLOSES=1 "$@" "$here/build/probe/window_probe" 300 >/dev/null 2>&1 &
    sleep 1.3
    eval "$n=$(q windows | python3 -c '
import json,sys
j=json.load(sys.stdin); print(next(w["id"] for s in j["workspaces"] for w in s["windows"] if w["app_id"]==sys.argv[1]))' "$n")"
}
strip() { q windows | python3 -c '
import json,sys
j=json.load(sys.stdin)
print(" ".join("%s[%s]%s" % (s["fixed"] or "", " ".join(sorted(w["app_id"] for w in s["windows"])), "*" if s["id"]==j["active"] else "") for s in j["workspaces"][1:]))'; }
place() { q floating | awk -v a="$1" '$2 == a { print $8, $9 }'; }          # X,Y WxH, frame and all
heights() { q floating | awk 'NR > 1 && NF > 5 { printf "%s%s:%.3f", (NR > 2 ? " " : ""), $2, $6 } END { print "" }'; }
is() { [ "$2" = "$3" ] && echo "PASS $1" || echo "FAIL $1: '$2', not '$3'"; }
strip_is() { local s; for _ in $(seq 25); do s=$(strip); [ "$s" = "$2" ] && break; sleep 0.2; done; is "$1" "$s" "$2"; }
moved() { python3 -c '
import re,sys
a,b=(list(map(int,re.findall(r"-?\d+",t))) for t in sys.argv[1:3]); print(*(y-x for x,y in zip(a,b)))' "$1" "$2"; }
shot() { grim "$R/$1.png"; }
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1
[ "$PART" = switch ] || [ "$PART" = settings ] || sock "SET_INPUT floating_windows 1"
SSD="PROBE_SSD=1"
float() { q floating set "$1" on >/dev/null; sleep 0.6; }   # workspace N of the strip floats
floats() { q floating | head -1; }
mid() { IFS=', x' read -r x y w h <<<"$(place "$1")"; }
tiles() { q tiles; }
# hold X Y X2 Y2: pressed at the first, carried to the second, still held
hold() { ptr "$1" "$2"; sleep 0.1; ptr "$1" "$2" press; for i in 1 2 3 4 5 6; do ptr $(($1 + ($3 - $1) * i / 6)) $(($2 + ($4 - $2) * i / 6)); done; }
# tap: the button, a cell before the home icon (which way: the bar's).
tap() { read -r _ hx hy hw hh < <(q icons | head -1); if [ "$1" = x ]; then bx=$((hx - hw / 2)) by=$((hy + hh / 2)); else bx=$((hx + hw / 2)) by=$((hy - hh / 2)); fi
    ptr $bx $by; sleep 0.2; ptr $bx $by press; ptr $bx $by release; sleep 1; }
case $PART in edge|number|bar|zoom) sock "SET_SHELL_LAYOUT bottombar"; sleep 1;; esac
case $PART in
strip)
    open a; open b; open c; is "on, and all tiled" "$(floats)" "on"; is "no heights" "$(heights)" ""
    float 1; is "one floats" "$(floats)" "on ws1"; has "the active one on top" '^c:1.000 b:0.667 a:0.333' "$(heights)"
    A=$(place a); open d; open e; open f; open g; strip_is "never full" "[a b c d e f g]*"
    super 4; open k; strip_is "a number is its own" "[a b c d e f g] 3[k]*"; is "and tiled" "$(floats)" "on ws1"
    sock "FOCUS_WINDOW $a"; sock "MAXIMIZE_WINDOW $a"; strip_is "maximized: at the end, in view" "[b c d e f g] 3[k] [a]*"
    sock "UNMAXIMIZE_WINDOW $a"; strip_is "back" "[a b c d e f g]* 3[k]"; is "where it was" "$(place a)" "$A"
    q floating set 2 on >/dev/null; sleep 0.5; is "the number floats too" "$(floats)" "on ws1 ws2"
    q reload >/dev/null; sleep 2.5; is "over a reload" "$(floats)" "on ws1 ws2"; is "a's place too" "$(place a)" "$A"
    sock "CLOSE_WINDOW $k"; sock "FOCUS_WINDOW $a"; sleep 1; strip_is "the number gone" "[a b c d e f g]*"
    super 4; open m; is "it comes back as it was left" "$(floats)" "on ws1 ws2" ;;
stack)
    open a; float 1; is "one: at the window's height" "$(heights)" "a:1.000"
    open b; open c; open d; is "four, evenly" "$(heights)" "d:1.000 c:0.750 b:0.500 a:0.250"
    sock "FOCUS_WINDOW $b"; is "the active one comes to the top" "$(heights)" "b:1.000 d:0.750 c:0.500 a:0.250"
    sock "MINIMIZE_WINDOW $d"; is "one minimized: three" "$(heights)" "b:1.000 c:0.667 a:0.333"
    sock "RESTORE_WINDOW $d"; is "and back, on top" "$(heights)" "d:1.000 b:0.750 c:0.500 a:0.250"
    PROBE_APP_ID=p PROBE_CHILD_APP_ID=dlg "$here/build/probe/window_probe" 300 >/dev/null 2>&1 &
    for _ in $(seq 60); do grep -q dlg <<<"$(heights)" && break; sleep 0.2; done; sleep 0.6
    has "a dialog just over its window" '^dlg:1.000 p:0.833 ' "$(heights)"
    sock "FOCUS_WINDOW $a"; has "they go down as one" '^a:1.000 dlg:0.833 p:0.667 ' "$(heights)"
    q reload >/dev/null; sleep 2.5; has "over a reload" '^a:1.000 dlg:0.833 p:0.667 ' "$(heights)"
    ptr 0 0; IFS=', x' read -r x y w h <<<"$(place b)"; ptr $((x + 4)) $((y + h - 4)); ptr $((x + 4)) $((y + h - 4)) press; ptr $((x + 4)) $((y + h - 4)) release; sleep 0.8
    echo "clicked: $(heights)" ;;
hand)
    open a $SSD; float 1; open b $SSD; B=$(place b); IFS=', x' read -r x y w h <<<"$B"
    drag $((x + 200)) $((y + 26)) 150 60; is "moved by its title bar" "$(moved "$B" "$(place b)")" "150 60 0 0"
    B=$(place b); IFS=', x' read -r x y w h <<<"$B"
    key 125 press; drag $((x + 300)) $((y + 300)) -90 -40; key 125 release; is "by Super and the left button" "$(moved "$B" "$(place b)")" "-90 -40 0 0"
    B=$(place b); IFS=', x' read -r x y w h <<<"$B"
    drag $((x + w + 3)) $((y + h / 2)) 80 0; is "its right edge" "$(moved "$B" "$(place b)")" "0 0 80 0"
    B=$(place b); IFS=', x' read -r x y w h <<<"$B"
    drag $((x - 3)) $((y + h + 3)) 60 -70; is "its lower left corner" "$(moved "$B" "$(place b)")" "60 0 -60 -70"
    B=$(place b); IFS=', x' read -r x y w h <<<"$B"
    key 125 press; drag $((x + w - 60)) $((y + h - 60)) -100 -50 right; key 125 release; is "Super and the right button" "$(moved "$B" "$(place b)")" "0 0 -100 -50"
    open c; C=$(place c); IFS=', x' read -r cx cy cw ch <<<"$C"
    drag $((cx + cw + 3)) $((cy + ch / 2)) 70 0; is "a window with no bar of ours, by its edge" "$(moved "$C" "$(place c)")" "0 0 70 0"; sock "CLOSE_WINDOW $c"
    B=$(place b); IFS=', x' read -r x y w h <<<"$B"
    drag $((x + 200)) $((y + 26)) 1400 900; IFS=', x' read -r x y w h <<<"$(place b)"
    [ "$x" -le 1824 ] && [ "$y" -le 1032 ] && echo "PASS held in reach" || echo "FAIL out of reach: $(place b)"
    B=$(place b) A=$(place a); q reload >/dev/null; sleep 2.5; is "over a reload" "$(place a) $(place b)" "$A $B"
    IFS=', x' read -r x y w h <<<"$A"; ptr $((x + 200)) $((y + 26)); ptr $((x + 200)) $((y + 26)) press
    for i in 1 2 3; do ptr $((x + 200 + 40 * i)) $((y + 26 + 20 * i)); done; shot held
    q reload >/dev/null; sleep 2.5; ptr $((x + 340)) $((y + 90)); ptr $((x + 340)) $((y + 90)) release; sleep 0.8; echo "reloaded in the hand: $A -> $(place a)"; strip_is "still there" "[a b]*" ;;
edge)
    open a $SSD; float 1; open b $SSD; A=$(place a); B=$(place b); mid b
    # Held at the right edge a moment: a new workspace, tiled; let go there.
    hold $((x + 200)) $((y + 26)) 1919 500; sleep 0.8; ptr 1500 500; sleep 0.7; shot over; ptr 1500 500 release; sleep 1.2
    strip_is "at the edge: onto a new workspace" "[a] [b]*"; is "that is tiled" "$(floats)" "on ws1"; shot dropped
    # Back to the left: over the one that floats it is a window again.
    tiles | head -4; hold 960 35 0 500; sleep 0.8; ptr 1000 420; sleep 0.9; shot unfolded; ptr 1000 420 release; sleep 1.2
    strip_is "back to the left: among those that float" "[a b]*"; mid b; echo "b $x,$y ${w}x$h"
    [ "$w" -lt 1500 ] && has "unfolded where it was let go" "b" "$(heights)" || echo "FAIL b's size: $(place b)"
    # Touched and away again: the same window, moved.
    B=$(place b); mid b; hold $((x + 200)) $((y + 26)) 1919 500; ptr 800 400; sleep 0.8; shot again; ptr 800 400 release; sleep 1
    strip_is "touched the edge and back" "[a b]*"; read -r dx dy dw dh < <(moved "$B" "$(place b)"); is "as large as it was" "$dw $dh" "0 0"
    # Escape puts it back, and the new workspace goes.
    B=$(place b); mid b; hold $((x + 200)) $((y + 26)) 1919 500; sleep 0.9; key 1 press; key 1 release; sleep 0.3; ptr 1919 500 release; sleep 1.5
    strip_is "Escape: as before" "[a b]*"; is "in its old place" "$(place b)" "$B"
    mid b; hold $((x + 200)) $((y + 26)) 900 500; key 1 press; key 1 release; sleep 0.3; ptr 900 500 release; sleep 0.8; is "Escape while it is moved" "$(place b)" "$B"
    # Held on: the whole strip.
    mid b; hold $((x + 200)) $((y + 26)) 1919 500; sleep 2.4; shot strip; key 1 press; key 1 release; ptr 1919 500 release; sleep 1.5; strip_is "held on, then Escape" "[a b]*" ;;
number)
    super 4; open n $SSD; open m $SSD; strip_is "on a number" "3[m n]*"; float 1; mid m
    hold $((x + 200)) $((y + 26)) 0 500; sleep 0.9; ptr 600 500; sleep 0.4; ptr 600 500 release; sleep 1.3
    strip_is "to the left: a new one, tiled" "[m]* 3[n]"; is "the number floats on" "$(floats)" "on ws2"
    hold 960 35 1919 500; sleep 0.9; ptr 1300 500; sleep 0.5; ptr 1300 500 release; sleep 1.3
    s=$(strip); echo "from a lone tiled one to the right: $s"; strip_is "over to the number" "3[m n]*"; is "it floats there" "$(heights)" "m:1.000 n:0.500" ;;
bar)
    open a $SSD; open b $SSD; is "tiled" "$(floats)" "on"; T=$(tiles | head -3); BX=${BAR_X:-1500} BY=${BAR_Y:-1070}
    hold 500 35 $BX $BY; sleep 0.2; ptr 700 400; ptr 700 400 release; sleep 1; is "a bump does nothing" "$(floats)" "on"
    tiles | head -3; hold 500 35 $BX $BY; sleep 0.9; shot tofloat; ptr $BX $BY release; sleep 1.3; shot floating
    is "held on the bar: it floats" "$(floats)" "on ws1"; is "both do" "$(heights | wc -w)" 2; A=$(place a); mid a
    drag $((x + 200)) $((y + 26)) 60 40; A=$(place a); mid a
    hold $((x + 200)) $((y + 26)) $BX $BY; sleep 0.9; shot totiles; ptr 900 500; sleep 0.7; key 1 press; key 1 release; ptr 900 500 release; sleep 1
    is "away and Escape: floating still" "$(floats)" "on ws1"; is "where it was" "$(place a)" "$A"
    mid a; hold $((x + 200)) $((y + 26)) $BX $BY; sleep 0.9; ptr $BX $BY release; sleep 1.3; is "held again: tiled" "$(floats)" "on"; is "no heights" "$(heights)" ""; shot tiled
    float 1; is "and each back where it floated" "$(place a)" "$A"
    for n in c d e f g h i; do open $n $SSD; done; mid i; shot nine
    hold $((x + 200)) $((y + 26)) $BX $BY; sleep 0.9; ptr $BX $BY release; sleep 1.8; s=$(strip); echo "nine tiled: $s"
    has "the one in the hand stays in view" '\[[^]]*i[^]]*\]\*' "$s"; is "none lost" "$(tr -cd 'a-i' <<<"$s" | fold -w1 | sort | tr -d '\n')" "abcdefghi"; is "all tiled" "$(floats)" "on" ;;
column)
    # The bar beside the strip (islands): its ends are the top and the bottom, the bar is at the right.
    open a $SSD; float 1; open b $SSD; B=$(place b); mid b
    hold $((x + 200)) $((y + 26)) 900 1079; sleep 0.9; ptr 900 700; sleep 0.5; shot over; ptr 900 700 release; sleep 1.2; strip_is "at the bottom: a new one" "[a] [b]*"; is "tiled" "$(floats)" "on ws1"
    hold 900 35 900 0; sleep 0.9; ptr 700 300; sleep 0.7; ptr 700 300 release; sleep 1.2; strip_is "at the top: back" "[a b]*"; is "it floats" "$(heights)" "b:1.000 a:0.500"
    mid b; hold $((x + 200)) $((y + 26)) 1890 700; sleep 0.9; ptr 1890 700 release; sleep 1.2; is "on the bar: tiled" "$(floats)" "on" ;;
zoom)
    open a; float 1; open b; super 4; open n; sock "FOCUS_WINDOW $b"; A=$(place a)
    q overview open >/dev/null; sleep 1.5; shot overview
    q overview >"$R/ov.txt"; head -c 600 "$R/ov.txt"; echo
    q overview close >/dev/null; sleep 1; strip_is "opened and closed: nothing moved" "[a b]* 3[n]"; is "a where it was" "$(place a)" "$A"
    # The workspace in view is drawn at half its size, in the middle (1920x1080).
    IFS=', x' read -r x y w h <<<"$(place b)"; q overview open >/dev/null; sleep 1.5
    px=$((480 + (x + w / 2) / 2)) py=$((270 + (y + h / 2) / 2))
    ptr $px $py; sleep 0.2; ptr $px $py press; for i in 1 2 3 4 5 6; do ptr $((px - 15 * i)) $((py + 8 * i)); sleep 0.08; done; sleep 0.8; shot carried
    ptr $((px - 90)) $((py + 48)) release; sleep 1.5; shot dropped; q overview close >/dev/null; sleep 1.2
    read -r dx dy _ _ < <(moved "$x,$y ${w}x$h" "$(place b)")
    [ "$dx" -le -120 ] && [ "$dy" -ge 60 ] && echo "PASS dropped where it was carried ($dx $dy)" || echo "FAIL dropped: $dx $dy"; strip_is "on the same workspace" "[a b]* 3[n]" ;;
button)
    open a $SSD; open b $SSD
    for bar in "topbar x" "bottombar x" "sidebar y" "islands y"; do
        read -r name way <<<"$bar"
        if [ "$name" = islands ]; then sock "SET_SHELL_LAYOUT sidebar" "SET_SIDEBAR_STYLE islands right"; elif [ "$name" = sidebar ]; then sock "SET_SHELL_LAYOUT sidebar" "SET_SIDEBAR_STYLE bar right"; else sock "SET_SHELL_LAYOUT $name"; fi
        sleep 1.5; shot "$name-tiled"; tap $way; is "$name: floating" "$(floats)" "on ws1"; is "$name: the one in use on top" "$(heights)" "b:1.000 a:0.500"; shot "$name-floating"
        tap $way; is "$name: tiled again" "$(floats)" "on"
    done ;;
choice)
    open b $SSD; super 4; open p; tap y; is "a number" "$(floats)" "on ws2"; sock "MAXIMIZE_WINDOW $p"; sleep 1; F=$(floats); tap y; is "maximized: no choice" "$(floats)" "$F"; shot maximized
    sock "SET_INPUT floating_windows 0"; sleep 1; shot off; tap y; is "the mode off: no button" "$(floats)" "off" ;;
start)
    sock "SET_SHELL_LAYOUT bottombar"; open a $SSD; sock "SET_INPUT floating_start 1"; is "what is open stays" "$(floats)" "on"
    super 4; open p; is "a number starts floating" "$(floats)" "on ws2"; sock "CLOSE_WINDOW $p"; sock "CLOSE_WINDOW $a"; sleep 1.5
    open b $SSD; open c $SSD; is "a new one too" "$(floats)" "on ws1"; is "one over the other" "$(heights)" "c:1.000 b:0.500" ;;
left)
    sock "SET_SHELL_LAYOUT bottombar" "SET_INPUT floating_start 1"; open b $SSD; open c $SSD
    super 5; open m; q floating set 2 off >/dev/null; sleep 0.5; is "a number tiled by hand" "$(floats)" "on ws1"; sock "CLOSE_WINDOW $m"; sleep 1.5
    super 5; open m; is "comes back tiled" "$(floats)" "on ws1"; q reload >/dev/null; sleep 2.5; is "over a reload" "$(floats)" "on ws1"; sock "FOCUS_WINDOW $c"; sleep 0.8
    mid c; hold $((x + 200)) $((y + 26)) 0 500; sleep 0.9; ptr 700 500; sleep 0.5; ptr 700 500 release; sleep 1.3; strip_is "at the edge: a new one" "[c]* [b] 4[m]"; is "tiled there" "$(floats)" "on ws2"
    sock "SET_INPUT floating_windows 0"; sleep 1; is "off" "$(floats)" "off"; sock "SET_INPUT floating_windows 1"; sleep 1; is "on again: all but the one left tiled" "$(floats)" "on ws1 ws2"
    sock "SET_INPUT floating_start 0"; sock "CLOSE_WINDOW $c"; sleep 1; super 6; open k; is "off: a number starts tiled" "$(floats)" "on ws1" ;;
switch)
    sock "SET_INPUT floating_windows 1"
    open a; float 1; open b; open c; open d; open e; open f; open g; super 4; open n; float 2; is "a number floats too" "$(floats)" "on ws1 ws2"; sock "FOCUS_WINDOW $g"
    sock "SET_INPUT floating_windows 0"; sleep 1.5; s=$(strip); echo "dealt out: $s"; shot off
    is "none lost" "$(tr -cd 'a-gn' <<<"$s" | fold -w1 | sort | tr -d '\n')" "abcdefgn"; has "g in view" '\[[^]]*g[^]]*\]\*' "$s"; is "no heights" "$(heights)" ""; is "off" "$(floats)" "off"
    q floating set 1 on >/dev/null; is "nothing floats while it is off" "$(floats)" "off"
    sock "SET_INPUT floating_windows 1"; sleep 1; N=$(q windows | python3 -c 'import json,sys; print(next(i for i,s in enumerate(json.load(sys.stdin)["workspaces"]) if s["fixed"]))')
    is "on again: only the number, as it was left" "$(floats)" "on ws$N" ;;
look)
    q dark on >/dev/null
    open a $SSD PROBE_PATTERN=1; float 1; for n in b c d e f; do open $n $SSD PROBE_PATTERN=1; done; ptr 960 1075; sleep 1; shot six
    sock "FOCUS_WINDOW $b"; sleep 1; shot second; q dark off >/dev/null; sleep 1; shot light
    q overview open >/dev/null; sleep 2; shot overview; q overview close >/dev/null; sleep 1
    is "six there" "$(heights | wc -w)" 6; ! grep -qiE "shader.*(error|fail)|GL error|panick" "$R/core.log" && echo "PASS no complaint in the log" || { echo "FAIL the core's log:"; grep -iE "shader.*(error|fail)|GL error|panick" "$R/core.log" | head -5; } ;;
settings)
    settings="$here/build/tools/settings/stillwater-settings"
    "$settings" --page desktop#arrangement >"$R/settings.log" 2>&1 & sleep 5; shot page
    python3 "$here/scripts/probe/a11y.py" Settings >"$R/tree" 2>/dev/null; grep -i "full UI" "$R/tree" | head -3
    has "off as shipped" '^off' "$(q floating)"
    ptr 1389 141; ptr 1389 141 press; ptr 1389 141 release; sleep 1.2; has "the switch turns it on" '^on' "$(q floating)"; shot on
    ptr 1389 206; ptr 1389 206 press; ptr 1389 206 release; sleep 1.2; shot start
    has "and the one below it" 'floating_start=1' "$(cat "$XDG_CONFIG_HOME"/*/input.conf "$STILLWATER_STATE_DIR"/input.conf 2>/dev/null; grep -rhs floating_start "$R" --include=input.conf)"
    has "kept" 'floating_windows=1' "$(cat "$XDG_CONFIG_HOME"/*/input.conf "$STILLWATER_STATE_DIR"/input.conf 2>/dev/null; grep -rhs floating_windows "$R" --include=input.conf)"
    q reload >/dev/null; sleep 2.5; has "over a reload" '^on' "$(q floating)" ;;
esac
echo finished
