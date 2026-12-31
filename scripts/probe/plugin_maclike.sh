#!/usr/bin/env bash
# Mac-like (packages/maclike), headless: a bar in two parts, a strip on the wallpaper and a glass dock. PASS/FAIL lines,
# pictures in /tmp/msc-maclike-<part>/ (-dark/). The parts run side by side.
#   scripts/probe/plugin_maclike.sh [PLUGIN.so]        DARK=1: the dark theme; ONLY="look act cover host float summon carry settings media dock hide flight redraw": which parts
#   look  the two parts at rest, the lens, popouts out of each, the overview
#   host  desktop.read taken back: the host draws the slots, in the same places
#   act   the room they keep, clicks on both, no frames at rest
#   cover maximized and full-screen windows, a minimize, a reload of the interface, another bar and back
#   float  the dock floating: the windows' room, the edge, its glass over a window, popouts, a reload, the choice kept
#   summon what brings it out: Alt+Tab, a swipe, text dragged (an icon goes to its workspace)
#   carry  and: a window carried (the same), a minimize, the overview
#   settings Settings > Desktop's switch for it (SWITCH="x y": where it is)
#   dock  numbered workspaces, the one hairline, its magnification from none to twice the size, clicks on a grown icon, its glass
#   flight what flies past it, in its glass: minimize and restore both ways, a window carried and dropped; how often it is blurred
#   redraw a window that draws anew as it is restored: the glass has that too (needs Chrome)
#   media what plays, in the strip's middle: its cover, its buttons, its card, at rest, a reload, media.read taken back
# Build it first: packages/maclike/build.sh; scripts/probe/build.sh for the dnd_probe
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg="$root/build/plugin-pkg/dev.example.maclike"
[ -f "$pkg/shell.wasm" ] || { echo "no $pkg (packages/maclike/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/config/MyShell"; cp "$root/data/defaults/TelemetryService.conf" "$seed/config/MyShell/"
cat >"$seed/common.sh" <<'EOF'
id=dev.example.maclike style=ext-dev-example-maclike-dock
q() { "$MSC_BIN" msg plugin "$@"; }
t() { q pkg run $id/state; }
key() { "$MSC_BIN" msg key "$@" >/dev/null; }
move() { "$MSC_BIN" msg pointer "$@" >/dev/null; }
click() { move $1 $2; sleep 0.12; move $1 $2 press; sleep 0.06; move $1 $2 release; }
box() { q skiabar target "$1"; }
at() { box "$1" | { read -r x y w h && echo $((x + w / 2)) $((y + h / 2)); }; }
shot() { sleep 0.2; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $(head -c 700 <<<"$3")"; fi; }
ask() { python3 -I -c 'import os, socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall((" ".join(sys.argv[1:]) + "\n").encode()); s.settimeout(0.3)
try:
    while True:
        d = s.recv(65536)
        if not d: break
        sys.stdout.write(d.decode(errors="replace"))
except TimeoutError: pass' "$@"; }
# A window's place: x y w h
place() { ask GET_WINDOWS | python3 -I -c 'import re, sys
t = sys.stdin.read()
for m in re.finditer(r"\{[^{}]*\}", t):
    if re.search(r"\"id\":\s*\"?%s\b" % sys.argv[1], m[0]):
        print(*[re.search(r"\"%s\":\s*(-?\d+)" % k, m[0])[1] for k in ("x", "y", "width", "height")]); break' $1; }
home="$HOME/.local/share/stillwater/plugins"; mkdir -p "$home"; cp -r $pkg "$home/"
[ -z "${SLOW:-}" ] || rm -f "$home/$id/SIGNATURE"  # (changed, it isn't the signed one)
[ -z "${SLOW:-}" ] || sed -i -E 's/("(minimize|restore)": *)[0-9]+/\1900/g' "$home/$id/manifest.json"  # (flight)
for i in $(seq 60); do q pkg list 2>/dev/null | grep -q $id && break; sleep 0.3; done
[ -z "${DARK:-}" ] || q dark on >/dev/null
q pkg enable $id; q barstyle $style
for i in $(seq 40); do t | grep -q 'draws=true' && break; sleep 0.25; done; sleep 0.8
seq 1 60 | sed 's/.*/&  The ferry leaves the harbour at a quarter past, wind and tide allowing./' >$run/text.txt
zenity --text-info --title="Harbour times" --filename=$run/text.txt --width=700 --height=480 >/dev/null 2>&1 &
for i in $(seq 60); do win=$(q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2 | head -1); [ -z "$win" ] || break; sleep 0.25; done; sleep 1
EOF
cat >"$seed/look.sh" <<'EOF'
move 640 300; sleep 0.6; shot rest
move $(at win:$win); sleep 0.5; shot lens
move 640 300; sleep 0.3
click $(at clock); sleep 0.9; shot clock; key 0xff1b; sleep 0.5
b=$(at status:audio); [ -n "$b" ] || b=$(at status:wifi)
click $b; sleep 0.9; shot status; key 0xff1b; sleep 0.5
click $(at start); sleep 0.9; shot start; key 0xff1b; sleep 0.5
click $(at home); sleep 1.2; move 640 300; sleep 0.4; shot desktop
click $(at win:$win); sleep 1; key 0x1008ff4a; sleep 1.2; shot overview
EOF
cat >"$seed/host.sh" <<'EOF'
python3 -I - "$XDG_CONFIG_HOME/stillwater/plugins.json" $id <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); e = j["enabled"][sys.argv[2]]
e["permissions"] = [p for p in e["permissions"] if p != "desktop.read"]; json.dump(j, open(sys.argv[1], "w"))
PY
sleep 2.5; has "with desktop.read taken back the host draws the slots" 'draws=false' "$(t)"; move 640 300; sleep 0.4; shot taken-back; t
click $(at clock); sleep 0.9; shot clock; key 0xff1b
EOF
cat >"$seed/act.sh" <<'EOF'
s=$(t); has "it draws both parts" 'draws=true' "$s"; has "the strip has the clock and status" '^strip .*Clock=.*Status=' "$s"; has "the dock has start and the apps" '^dock Start=.*App=' "$s"; echo "$s"
read -r x y w h < <(box clock); has "the clock is along the top ($y)" '^yes' "$([ $y -lt 30 ] && echo yes)"
read -r x y w h < <(box win:$win); H=$(q outputs | grep -oE '[0-9]+x[0-9]+' | head -1 | cut -dx -f2); has "the app is along the bottom ($y of $H)" '^yes' "$([ $y -gt $((H - 80)) ] && echo yes)"
echo "outputs: $(q outputs | head -2)"; echo "tiles: $(q tiles | head -3)"; p=$(place $win); echo "window at $p"
read -r x y w h <<<"$p"; has "the window is between them" '^yes' "$([ $y -ge 30 ] && [ $((y + h)) -le $((H - 78)) ] && echo yes)"
move 640 300; sleep 1; t >/dev/null; for i in 1 2 3; do sleep 1; s=$(t); grep -q '^paints=0 ' <<<"$s" && break; done; has "at rest it asks for no frame" '^paints=0 ' "$s"
read -r cx cy <<<"$(at win:$win)"; for i in $(seq -60 6 60); do move $((cx + i)) $cy; sleep 0.02; done; has "the lens follows the pointer" '^paints=[1-9]' "$(t | head -1)"
click $(at home); sleep 1; has "Home shows the desktop" 'front=Desktop' "$(t)"
click $(at win:$win); sleep 1; has "a click on the dock brings the app back" 'front=Zenity' "$(t)"
EOF
cat >"$seed/cover.sh" <<'EOF'
H=800
ask MAXIMIZE_WINDOW $win >/dev/null; sleep 1.2; p=$(place $win); has "maximized, it leaves the strip its place ($p)" '^0 30 ' "$p"; move 640 300; sleep 0.6; shot maximized
move 640 $((H - 1)); sleep 0.7; shot maximized-dock; move 640 300; sleep 1
click $(at clock); sleep 0.9; shot maximized-clock; key 0xff1b; sleep 0.5
ask TOGGLE_MAXIMIZE_WINDOW $win >/dev/null; sleep 1; key 0x1008ffb8; sleep 1.2; has "full screen covers it all ($(place $win))" '^0 0 ' "$(place $win)"; sleep 1; shot fullscreen
key 0x1008ffb8; sleep 1
ask MINIMIZE_WINDOW $win >/dev/null; sleep 0.2; shot minimizing; sleep 1; has "minimized it is put away in the dock" '[0-9]+ [0-9]+' "$(box min:$win)"; click $(at min:$win); sleep 1.2
q reload >/dev/null; sleep 3; s=$(t); has "a reload brings both parts back" '^strip .*Clock=' "$s"; shot reloaded
q barstyle bottombar >/dev/null; sleep 1.2; shot other-bar; echo "style: $(q barstyle | head -3)"; echo "window at $(place $win)"
q barstyle $style >/dev/null; sleep 1.5; has "and back" '^dock Start=' "$(t)"
EOF
cat >"$seed/float.sh" <<'EOF'
H=800; dock() { q barstyle | grep -oE 'floats (away|out)' || echo fixed; }
has "it keeps its room until told otherwise" '^fixed$' "$(dock)"
move 640 300; q barstyle float on; sleep 1.6; has "told to float, it goes" 'floats away' "$(dock)"; p=$(place $win); echo "window at $p"
read -r x y w h <<<"$p"; has "the window has the dock's room, and leaves the strip's" '^yes' "$([ $y -ge 30 ] && [ $((y + h)) -gt $((H - 30)) ] && echo yes)"; shot away
has "and is drawn that high (the picture, not the layout)" '^yes' "$(python3 -I -c 'import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB"); print("yes" if min(im.getpixel((300, 785))) > 200 else im.getpixel((300, 785)))' $run/away.png)"
has "its hidden icons are nowhere to be held over" '^yes' "$(read -r a b <<<"$(at win:$win)"; move $a $((b - 6)); sleep 0.3; [ "$(dock)" = "floats away" ] && echo yes)"
move 640 $((H - 1)); sleep 0.8; has "the pointer at the edge brings it" 'floats out' "$(dock)"; move $(at win:$win); sleep 0.6; has "and it stays under it" 'floats out' "$(dock)"; shot out
move 60 $((H - 40)); sleep 1; has "beside the pill is the window: it goes" 'floats away' "$(dock)"
click $(at clock); sleep 0.9; has "a popout of the strip leaves it away" 'floats away' "$(dock)"; shot clock; key 0xff1b; sleep 0.6
move 640 $((H - 1)); sleep 0.7; click $(at start); sleep 0.6; move 640 200; sleep 0.9; has "the start panel holds it out" 'floats out' "$(dock)"; shot start; key 0xff1b; sleep 1.4; has "and lets it go" 'floats away' "$(dock)"
ask MAXIMIZE_WINDOW $win >/dev/null; sleep 1.2; move 640 $((H - 1)); sleep 0.8; has "over a maximized window too" 'floats out' "$(dock)"; shot maximized; move 640 300; sleep 1.2
key 0x1008ffb8; sleep 1.2; move 640 $((H - 1)); sleep 0.8; has "not over a full-screen one" 'floats away' "$(dock)"; key 0x1008ffb8; sleep 1; move 640 300
q reload >/dev/null; sleep 3; has "the choice is kept over a reload" 'floats away' "$(dock)"
q barstyle float off >/dev/null; sleep 1; has "back to its room" '^fixed$' "$(dock)"; echo "window at $(place $win)"; shot fixed
EOF
cat >"$seed/dragging.sh" <<'EOF'
dock() { q barstyle | grep -oE 'floats (away|out)' || echo fixed; }
active() { q windows | python3 -I -c 'import json,sys; print(json.load(sys.stdin)["active"])'; }
# Held on over the dock with no other workspace come to: the dock goes, and is back for the edge.
tired() { local x; read -r x _ <<<"$(at start)"; move $x 760; sleep 0.7; has "$1 held over the dock: it waits" 'floats out' "$(dock)"; sleep 3.6; has "four seconds, no other workspace: it goes" 'floats away' "$(dock)"; shot tired
    move $x 740; sleep 0.8; has "where it was is the window under it" 'floats away' "$(dock)"; move $x 799; sleep 0.8; has "the edge brings it back" 'floats out' "$(dock)"; move $x 760; sleep 0.8; has "for as long again" 'floats out' "$(dock)"; }
newest() { "$MSC_BIN" msg windows | python3 -I -c 'import re,sys; print(max(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read()) or [0])))'; }
rk() { "$MSC_BIN" msg realkey "$@" >/dev/null; }
W1=$(active); key 0x32 24; sleep 1; PROBE_APP_ID=carrier PROBE_DRAG_TEXT="carried words" $probe 90 >$run/drag.txt 2>&1 & for i in $(seq 40); do [ "$(newest)" = "$win" ] || break; sleep 0.25; done; sleep 0.8; W2=$(active); B=$(newest); echo "Zenity on $W1, carrier $B on $W2"
move 640 300; q barstyle float on; sleep 1.6; has "away to begin with" 'floats away' "$(dock)"
EOF
cp "$seed/dragging.sh" "$seed/summon.sh"; mv "$seed/dragging.sh" "$seed/carry.sh"
cat >>"$seed/summon.sh" <<'EOF'
rk 56 press; rk 15 press; rk 15 release; sleep 0.8; has "Alt+Tab brings it" 'floats out' "$(dock)"; shot alttab; rk 56 release; sleep 0.4; has "it stays a moment after" 'floats out' "$(dock)"; sleep 1.6; has "then goes" 'floats away' "$(dock)"
"$MSC_BIN" msg swipe 300 0 3 60 >/dev/null & sleep 0.6; has "a swipe brings it" 'floats out' "$(dock)"; shot swipe; sleep 2.6; has "and it goes after" 'floats away' "$(dock)"
key 0x32 24; sleep 1.2; move 640 400; sleep 0.2; move 640 400 press; move 660 380; sleep 0.8; has "text dragged from an app brings it" 'floats out' "$(dock)"; shot drag
move $(at win:$win); sleep 1.2; has "held over an icon: that window's workspace" "^$W1\$" "$(active)"; shot drag-icon
move 640 300; sleep 1.2; has "it is there while the drag looks for a place" 'floats out' "$(dock)"; tired "the text"; move 640 300 release; sleep 1.8; has "and goes with it" 'floats away' "$(dock)"
for k in sc:clipboard quick:1; do c=$(at $k); [ -n "$c" ] && break; done; echo "clipboard at $c"
click $(at home) ; key 0x32 24; sleep 1.2; move 640 400; sleep 0.2; move 640 400 press; move 660 380; sleep 0.4; move $c; sleep 1.5; shot drag-clipboard; b=$(box card:widgets); has "held over the strip's clipboard button: its card, under the strip ($b)" '^yes' "$(read -r x y w h <<<"$b"; [ "${h:-0}" -gt 100 ] && [ $y -ge 30 ] && echo yes)"; move 500 500; sleep 0.3; move 500 500 release
EOF
cat >>"$seed/carry.sh" <<'EOF'
of() { q tiles | grep -E "\\|($1|[0-9,|]*[,|]$1)[,|]" | grep -oE 'workspace [0-9]+' | cut -d' ' -f2; }
move 640 799; sleep 0.8; click $(at win:$win); sleep 1.6; echo "front $(active), Zenity on $(of $win), carrier on $(of $B)"; move 640 76; sleep 0.3; move 640 76 press; sleep 0.1; move 660 110; sleep 0.15; move 690 200; sleep 0.8; has "a window carried by its title brings it" 'floats out' "$(dock)"; shot carry
move $(at win:$B); sleep 1.3; has "over an icon it goes to that workspace" "^$(of $B)\$" "$(active)"; shot carry-there; tired "the window"; move 300 400; sleep 0.5; move 300 400 release; sleep 2.6; has "and it goes after" 'floats away' "$(dock)"
has "it was the window that moved, not text" "^$(of $B)\$" "$(of $win)"; ! grep -q source $run/drag.txt || echo "FAIL a text drag began"; q tiles
ask MINIMIZE_WINDOW $win >/dev/null & sleep 0.45; has "a minimize shows where it lands" 'floats out' "$(dock)"; shot minimize; sleep 2; has "then goes" 'floats away' "$(dock)"
key 0x1008ff4a; sleep 1; has "the overview has it" 'floats out' "$(dock)"; shot overview; key 0x1008ff4a; sleep 2.4; has "and gives it back" 'floats away' "$(dock)"
EOF
cat >"$seed/settings.sh" <<'EOF'
dock() { q barstyle | grep -oE 'floats (away|out)' || echo fixed; }
pkill -P $$ zenity; sleep 0.8  # (Settings with the screen to itself)
click $(at home); sleep 0.6; $settings --page "desktop#pluginbars" >/dev/null 2>&1 & sleep 4; move 800 420; shot settings
swell() { t | grep -oE 'swell=[0-9.]+'; }; saved() { cat "$XDG_CONFIG_HOME/stillwater/plugins/$id.json" 2>/dev/null; }
click ${SLIDER:-438 787}; sleep 1.2; has "Magnification at its start: the icons stand still" 'swell=0.0[01]' "$(swell)"; click 1114 ${SLIDER_Y:-787}; sleep 1.2; has "and at its end: twice the size" 'swell=(1.00|0.9[0-9])' "$(swell)"; echo "$(saved)"; shot settings-magnified
kept() { cat "$XDG_CONFIG_HOME/stillwater/plugins/dev.example.maclike.json" 2>/dev/null; }
click ${GLASS:-1090 843}; sleep 1; has "Glass menus off" '"glass-menus": ?false' "$(kept)"; shot settings-glass-off; click ${GLASS:-1090 843}; sleep 1; has "and on" '"glass-menus": ?true' "$(kept)"
click ${SWITCH:-1090 907}; sleep 1.8; has "Settings' switch makes it float" 'floats' "$(dock)"; shot settings-on; has "it is written down" ' float$' "$(cat "$XDG_CONFIG_HOME/stillwater/shell_layout.conf")"
click ${SWITCH:-1090 907}; sleep 1.2; has "and back" '^fixed$' "$(dock)"
line() { cat "$XDG_CONFIG_HOME/stillwater/shell_layout.conf"; }
click ${SWITCH2:-1090 971}; sleep 1; has "the second switch: windows shrink to their icon" ' shrink$' "$(line)"; shot settings-shrink
click ${SWITCH2:-1090 971}; sleep 1; has "and as the bar draws them again" '^[^s]*$' "$(line | grep -o ' shrink' || echo off)"
EOF
cat >"$seed/dock.sh" <<'EOF'
glass() { q barstyle | grep -oE 'glass [a-z]+'; }
swell() { mkdir -p "$XDG_CONFIG_HOME/stillwater/plugins"; echo "{\"magnification\": $1}" >"$XDG_CONFIG_HOME/stillwater/plugins/$id.json"; for i in $(seq 20); do t | grep -q "swell=$2" && break; sleep 0.2; done; sleep 0.3; }
# The highest row, from the dock's top, where the picture $1 is not picture $2, near x $3.
grown() { python3 -I -c 'import sys
from PIL import Image, ImageChops
a, b = [Image.open(f).convert("RGB").crop((int(sys.argv[3]) - 20, 640, int(sys.argv[3]) + 20, 800)) for f in sys.argv[1:3]]
d = ImageChops.difference(a, b).convert("L").point(lambda v: 255 if v > 24 else 0).getbbox(); print(640 + d[1] if d else 800)' $run/$1.png $run/$2.png $3; }
has "one hairline: nothing is put away" '^line [0-9]+ swell' "$(t | grep '^line')"; has "Home is past it, with what is open" '^yes' "$(l=$(t | grep -oE '^line [0-9]+' | cut -d' ' -f2); read -r hx _ <<<"$(at home)"; read -r sx _ <<<"$(at start)"; [ $sx -lt $l ] && [ $l -lt $hx ] && echo yes)"; has "one app alone has no ground" '^grounds $' "$(t | grep '^grounds')"; has "no numbers yet" '^numbers $' "$(t | grep '^numbers')"; has "its glass is what is under it, with the window beside it" 'live' "$(glass)"
active() { q windows | python3 -I -c 'import json,sys; j=json.load(sys.stdin); print(j["workspaces"][j["active"]].get("fixed", 0) if j["active"] else "home")'; }
key 0x33 24; sleep 1.4; has "an empty numbered workspace: its number" '^numbers 3\*=' "$(t | grep '^numbers')"; shot empty
zenity --info --text="On three" >/dev/null 2>&1 & sleep 2.2; w3=$(q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2 | grep -vx $win | head -1)
click $(at win:$win); sleep 1.4; move 640 300; sleep 0.5; has "its number stays before its app" '^numbers 3=' "$(t | grep '^numbers')"; has "both on one ground" '^yes' "$(t | python3 -I -c 'import re,sys
s=sys.stdin.read(); a,b=map(int,re.search(r"^grounds 3=(\d+)\.\.(\d+)$",s,re.M).groups()); n=int(re.search(r"^numbers 3=(\d+)",s,re.M)[1]); print("yes" if a<n<int(sys.argv[1])<b else s)' $(at win:$w3))"; shot numbers
zenity --info --text="Beside it" >/dev/null 2>&1 & sleep 2.2; wb=$(q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2 | grep -vxE "$win|$w3" | head -1); move 640 300; sleep 0.6
has "two on one workspace: a ground under both, lit while it is up" '^yes' "$(t | python3 -I -c 'import re,sys
s=sys.stdin.read(); a,b=map(int,re.search(r"^grounds 0\*=(\d+)\.\.(\d+)",s,re.M).groups()); print("yes" if all(a<int(x)<b for x in sys.argv[1:]) else s)' $(at win:$win | cut -d' ' -f1) $(at win:$wb | cut -d' ' -f1))"; shot grounds
ask MINIMIZE_WINDOW $wb >/dev/null; sleep 1.6; has "put away: past a second hairline, off the ground" '^yes' "$(t | python3 -I -c 'import re,sys
s=sys.stdin.read(); l=re.search(r"^line (\d+) (\d+) ",s,re.M); print("yes" if l and int(l[2])<int(sys.argv[1]) and "grounds 3=" in s else s)' $(at min:$wb | cut -d' ' -f1))"; shot put-away
move $(at min:$wb); sleep 0.5; shot put-away-lens; move 640 300; ask CLOSE_WINDOW $wb >/dev/null; sleep 1.2
read -r x y <<<"$(at win:$win)"
swell 0 0.00; shot still; move $x $y; sleep 0.6; shot still-over; has "none: the icons stand still ($(grown still-over still $x))" '^yes' "$([ $(grown still-over still $x) -gt 725 ] && echo yes)"; move 640 300; sleep 0.4
swell 100 1.00; move $x $y; sleep 0.6; shot twice; g=$(grown twice still $x); echo "twice: top at $g"; has "all of it: twice the size, not cut" '^yes' "$([ $g -le 694 ] && [ $g -ge 680 ] && echo yes)"
move 640 300; sleep 0.4; read -r x3 y3 <<<"$(at win:$w3)"; move $x3 $y3; sleep 0.5; click $x3 700; sleep 1.4; has "a click on what grew out of the dock is the icon's: its workspace" '^3$' "$(active)"; shot numbers-three
move 640 300; sleep 0.5; click $(at win:$win); sleep 1.4; move 640 300; sleep 0.6; read -r x y <<<"$(at win:$win)"; move $x 700; sleep 0.5; shot over-only; has "from above, the room over the dock is the desktop's" '^yes' "$([ $(grown over-only still $((x - 22))) -gt 725 ] && echo yes)"
move 640 300; q barstyle float on >/dev/null; sleep 2; has "hidden: no glass" 'none' "$(glass)"; move 640 799; sleep 0.8; has "out: what is under it" 'live' "$(glass)"
q reload >/dev/null; sleep 3; move 640 300; sleep 1.6; has "hidden after a reload: none" 'none' "$(glass)"
EOF
cat >"$seed/hide.sh" <<'EOF'
snap() { touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.01; done; sleep 0.12; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
# Frames where the dock's glass shows the desktop with the white window under it: white beside the pill, in it the wallpaper's blue.
blind() { python3 -I -c 'import sys
from PIL import Image
x0, bad, seen = int(sys.argv[1]), [], 0
for f in sys.argv[2:]:
    im = Image.open(f).convert("RGB"); y = 789
    if min(im.getpixel((x0 - 16, y))) < 200 or min(im.getpixel((x0 - 16, 735))) < 200: continue
    seen += 1
    r, _, b = im.getpixel((x0 + 24, y))
    if b - r > 40: bad.append(f.split("/")[-1])
print("seen", seen, "blind", *bad or ["none"])' "$@"; }
# In a frame of its way in: the icons lie in the glass, which goes with them (the home tile, and the glass over it).
move 640 300; q barstyle float on >/dev/null; sleep 1.8; read -r x y <<<"$(at win:$win)"; X0=$(($(box start | cut -d' ' -f1) - 16))
move $((x - 50)) 799; for n in 1 2 3 4 5; do snap in-$n; done; move $x $y; sleep 0.5; snap icon
for way in bar shrink; do
    q barstyle shrink $([ $way = shrink ] && echo on || echo off) >/dev/null; move 640 799; sleep 0.8
    ask MINIMIZE_WINDOW $win >/dev/null & for n in 1 2 3 4 5; do snap $way-down-$n; done; sleep 2.2; move 640 799; sleep 0.8; click $(at min:$win); for n in 1 2 3 4 5 6 7 8; do snap $way-up-$n; done; sleep 0.8
    b=$(blind $X0 $run/$way-*.png); has "$way: its glass shows the window whenever it is under it ($b)" 'seen [1-9].* blind none' "$b"
done
EOF
cat >"$seed/flight.sh" <<'EOF'
# As slow as a bar may have its flights (900 ms), pictures as fast as they come: the dock's glass has what flies past it
# all the way, and it is blurred once, not every frame.
snap() { touch $run/shots/shot; for i in $(seq 100); do [ -e $run/shots/shot ] || break; sleep 0.005; done; for i in $(seq 60); do python3 -I -c 'import sys; b=open(sys.argv[1],"rb").read(); sys.exit(b[-8:-4]!=b"IEND")' $run/shots/*.png 2>/dev/null && break; sleep 0.01; done; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
trace() { "$MSC_BIN" msg blur-trace $1 >/dev/null; }
# Whole blurs while it flew: a few (it starts, it is there), not one a frame. $1 the trace, $2 what.
few() { sleep ${3:-0.4}; "$MSC_BIN" msg blur-trace result >$run/$1.json; local n; n=$(python3 -I -c 'import json, sys
j = json.load(open(sys.argv[1])); print(j["frames"], sum(n for g in j["groups"] if g["func"] == "blur" for o, n in g["outcomes"]))' $run/$1.json); echo "$1: frames and blurs $n"
    has "$2" '^yes' "$(read -r f n <<<"$n"; [ $f -ge 25 ] && [ $n -le 9 ] && echo yes || echo "$f frames, $n blurs")"; }
blind() { python3 -I -c 'import sys
from PIL import Image
x0, bad, seen = int(sys.argv[1]), [], 0
for f in sys.argv[2:]:
    im = Image.open(f).convert("RGB"); y = 789
    if min(im.getpixel((x0 - 16, y))) < 200 or min(im.getpixel((x0 - 16, 735))) < 200: continue
    seen += 1
    r, _, b = im.getpixel((x0 + 24, y))
    if b - r > 40: bad.append(f.split("/")[-1])
print("seen", seen, "blind", *bad or ["none"])' "$@"; }

move 640 300; q barstyle float on >/dev/null; sleep 1.8; move 640 799; sleep 0.8; X0=$(($(box start | cut -d' ' -f1) - 16))
for way in genie shrink; do
    q barstyle shrink $([ $way = shrink ] && echo on || echo off) >/dev/null; move 640 799; sleep 0.8
    ask MINIMIZE_WINDOW $win >/dev/null & for n in $(seq 10 20); do snap $way-down-$n; done; sleep 0.8; move 640 799; sleep 0.8
    click $(at min:$win); for n in $(seq 10 38); do snap $way-up-$n; done; move 640 799; sleep 0.8
    b=$(blind $X0 $run/$way-*.png); has "$way: the glass has the window wherever it is beside it ($b)" 'seen [1-9].* blind none' "$b"
    trace 1.5; ask MINIMIZE_WINDOW $win >/dev/null; few $way-down "$way, minimized: blurred once, not every frame" 1.6; move 640 799; sleep 0.6
    trace 1.5; click $(at min:$win); few $way-up "$way, restored: the same" 1.6; move 640 799; sleep 0.6
done
read -r x y w h <<<"$(place $win)"; X=$((x + w / 2)); Y=$((y + 16)); read -r dx dy <<<"$(at start)"
move $X $Y; sleep 0.2; move $X $Y press; sleep 0.1; move $((X + 20)) $((Y + 30)); for n in 10 11 12 13; do snap drag-$n; done
trace 1.2; for i in $(seq 0 30); do move $((300 + i * 22)) 730; sleep 0.03; done; few drag "carried past the dock: none" 0.5
for n in 0 1 2; do move $((dx - 60 + n * 60)) 700; snap card-$n; done
move 640 400; sleep 0.4; trace 1.5; move 640 400 release; for n in $(seq 20 32); do snap drag-$n; done; few drop "dropped: the same" 1
b=$(blind $X0 $run/drag-*.png); has "dragged and dropped: the glass has the window as it grows ($b)" 'seen [1-9].* blind none' "$b"
EOF
cat >"$seed/redraw.sh" <<'EOF'
# A window that draws anew as it comes back (a browser laying itself out again): the glass follows it. Its bar jumps every 250 ms.
command -v google-chrome >/dev/null || { echo "SKIP no chrome"; echo finished; "$MSC_BIN" msg quit >/dev/null; exit; }
snap() { touch $run/shots/shot; for i in $(seq 200); do [ -e $run/shots/shot ] || break; sleep 0.002; done; for i in $(seq 60); do python3 -I -c 'import sys; b=open(sys.argv[1],"rb").read(); sys.exit(b[-8:-4]!=b"IEND")' $run/shots/*.png 2>/dev/null && break; done; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
pkill -P $$ zenity; sleep 0.6; q barstyle float on >/dev/null
cat >$run/page.html <<'H'
<body style="margin:0;background:#1e1e1e;height:100vh;overflow:hidden"><div id=b style="position:fixed;left:0;right:0;bottom:0;height:22px;background:#1077bc"></div><script>let u=0;setInterval(()=>{u=!u;b.style.bottom=u?"40px":"0"},250)</script></body>
H
google-chrome --user-data-dir=$run/profile --no-first-run --no-default-browser-check --ozone-platform=wayland --app=file://$run/page.html >/dev/null 2>&1 &
sleep 6; win=$(q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2 | tail -1)
for way in genie shrink; do
    q barstyle shrink $([ $way = shrink ] && echo on || echo off) >/dev/null
    for r in 1 2 3; do move 640 799; sleep 0.6; ask MINIMIZE_WINDOW $win >/dev/null; sleep 1; move 640 799; sleep 0.7; click $(at min:$win); for n in $(seq 10 19); do snap $way-$r-$n; done; done
    a=$(python3 -I -c 'import sys
from PIL import Image
same, other = 0, []
for f in sys.argv[1:]:
    im = Image.open(f).convert("RGB")
    def blue(x, y): r, g, b = im.getpixel((x, y)); return b - r > 45 and b - g > 10
    if im.getpixel((300, 650)) != (30, 30, 30) or im.getpixel((960, 650)) != (30, 30, 30): continue
    if blue(300, 737) != blue(655, 790): same += 1  # up outside, or down in the glass
    else: other.append(f.split("/")[-1])
print("yes" if same > 9 and len(other) <= 3 else "no", same, "agree, not", *other or ["one"])' $run/$way-*.png); has "$way: what it draws on the way is in the glass too ($a)" '^yes' "$a"
done
EOF
cat >"$seed/media.sh" <<'EOF'
song() { t | grep '^song '; }
until_song() { for i in $(seq 24); do song | grep -qE -- "$1" && break; sleep 0.25; done; }
mid() { song | python3 -I -c 'import re,sys; a,b=map(int,re.search(r"(-?\d+)\.\.(-?\d+)",sys.stdin.read()).groups()); print((a+b)//2)'; }
has "nothing plays: nothing there" '^song none' "$(song)"
python3 $player $run >$run/player.out 2>&1 & P=$!; until_song 'Night Ferry'; move 640 300; sleep 0.6; s=$(song); echo "$s"
has "what plays, with its cover and buttons" 'buttons=2 open=false .*playing=true cover=true Night Ferry - Mira Vale' "$s"; has "in the screen's middle" '^(639|640|641)$' "$(mid)"; shot media
move $(at next); sleep 0.5; shot media-hover; click $(at next); until_song 'Slack Water'; has "next reaches the player" 'Next' "$(cat $run/player.log)"; has "and the name follows" 'Slack Water' "$(song)"; has "still in the middle" '^(639|640|641)$' "$(mid)"
click $(at play); until_song 'playing=false'; has "pause reaches it" 'Paused' "$(cat $run/player.log)"; move 640 300; sleep 0.5; has "and shows" 'playing=false' "$(song)"; shot media-paused
click $(at play); until_song 'playing=true'; has "and plays on" 'Playing' "$(cat $run/player.log)"
move 640 300; sleep 1; t >/dev/null; for i in 1 2 3; do sleep 1; s=$(t); grep -q '^paints=0 ' <<<"$s" && break; done; has "while it plays it asks for no frame" '^paints=0 ' "$s"
click $(at media); sleep 0.9; has "a click opens its card, and it is lit" 'open=true' "$(song)"; c=$(q skiabar media); has "the card is under it ($c)" '^yes' "$(python3 -I -c 'import re,sys
m = re.search(r"open at (-?\d+),(-?\d+) (\d+)x(\d+)", sys.argv[1]); print("yes" if m and abs(int(m[1]) + int(m[3]) / 2 - 640) < 12 and int(m[2]) < 60 else "no")' "$c")"; shot media-card
click $(at media); sleep 0.8; has "a second click closes it, and it is not lit" 'open=false' "$(song)"; shot media-closed
q reload >/dev/null; sleep 3; until_song 'Slack Water'; has "there after a reload" 'cover=true Slack Water' "$(song)"
python3 -I - "$XDG_CONFIG_HOME/stillwater/plugins.json" $id <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); e = j["enabled"][sys.argv[2]]
e["permissions"] = [p for p in e["permissions"] if p != "media.read"]; json.dump(j, open(sys.argv[1], "w"))
PY
sleep 1.5; until_song none; has "media.read taken back: gone" '^song none' "$(song)"; has "no place for it either" '^$' "$(box media | grep -oE '^[0-9]+ [0-9]+')"; q pkg enable $id >/dev/null; until_song 'Slack'; has "given again: back" 'Slack Water' "$(song)"
kill $P; until_song none; has "the player gone, so is it" '^song none' "$(song)"; shot media-gone
EOF
one() {
    local run=/tmp/msc-maclike-$1${DARK:+-dark}; rm -rf "$run"; mkdir -p "$run/shots"; cp -r "$seed/config" "$seed/config-$1"
    { echo "run=$run pkg=$pkg probe=$root/build/probe/dnd_probe settings=$root/build/tools/settings/stillwater-settings player=$root/scripts/probe/mpris_player.py DARK=${DARK:-} SLOW=$([ $1 != flight ] || echo 1)"; cat "$seed/common.sh" "$seed/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/run-$1.sh"
    [ $1 != settings ] || local -x MYSHELL_CORE_HEADLESS=1280x1080  # (its whole card in sight)
    MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 88 -s true -p "$plugin" -n "maclike-run-$1${DARK:+-dark}" -C "$seed/config-$1" -- "timeout 90 bash $seed/run-$1.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-look act cover host float summon carry settings media dock hide flight redraw}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-look act cover host float summon carry settings media dock hide flight redraw}; do
    f=/tmp/msc-maclike-$r${DARK:+-dark}/answers.txt; echo "== $r"; cat "$f"
    grep -qx finished "$f" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }
    ! grep -q '^FAIL' "$f" || rc=1
done
exit $rc
