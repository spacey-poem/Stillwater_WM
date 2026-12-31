#!/usr/bin/env bash
# Titlebars the shell draws (xdg-decoration's server side), headless: our own apps' look over a window that is otherwise its own;
# hover, minimize, maximize (the bar stays), a double click, close; the theme's titlebar opacity and the buttons' side, live.
#   scripts/probe/titlebars.sh [PLUGIN.so]      DARK=1, SPLIT=1; pictures in /tmp/msc-titlebars/
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" "titlebars${DARK:+d}${SPLIT:+s}" 58 true "$@"
R="$(dirname "$XDG_RUNTIME_DIR")"; [ -f "$R/core.log" ] || R="$XDG_RUNTIME_DIR"
q() { "$core" msg plugin "$@"; }
is() { [ "$2" = "$3" ] && echo "PASS $1" || echo "FAIL $1: '$2', not '$3'"; }
shot() { grim "$R/$1.png"; }
# x y width height maximized minimized of the window titled Tides
win() { q windows | python3 -c '
import json,sys
d=json.load(sys.stdin)
ws=[w for s in d["workspaces"] for w in s["windows"]]+d.get("minimized",[])
for w in ws:
    if w.get("title")=="Tides": print(w.get("x"),w.get("y"),w.get("width"),w.get("height"),w.get("maximized")); break
else: print("gone")'; }
at() { "$core" msg pointer "$1" "$2" >/dev/null; sleep "${3:-0.1}"; }
click() { at "$1" "$2"; "$core" msg pointer "$1" "$2" press >/dev/null; sleep 0.05; "$core" msg pointer "$1" "$2" release >/dev/null; }
btn() { read -r x y w h m < <(win); click $((x + w - $1)) $((y - 26)); sleep 1.2; }   # from the right to its middle: 98 minimize, 62 maximize, 26 close
px() { python3 -I -c '
import sys
from PIL import Image
print("%d %d %d" % Image.open(sys.argv[1]).convert("RGB").getpixel((int(sys.argv[2]),int(sys.argv[3]))))' "$R/$1.png" "$2" "$3"; }
near() { python3 -I -c '
import sys
a,b=([int(v) for v in t.replace("/"," ").split()] for t in sys.argv[2:4])
ok=len(a)==len(b) and all(abs(x-y)<=6 for x,y in zip(a,b))
print(("PASS " if ok else "FAIL ")+sys.argv[1]+("" if ok else ": %s, not %s" % (a,b)))' "$1" "$2" "$3"; }
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1
[ -z "${DARK:-}" ] || q dark on >/dev/null
PROBE_APP_ID=other PROBE_PATTERN=1 "$here/build/probe/window_probe" 300 >/dev/null 2>&1 &
sleep 0.8
PROBE_SSD=1 PROBE_CLOSES=1 PROBE_TITLE=Tides PROBE_APP_ID=org.gnome.Ptyxis "$here/build/probe/window_probe" 300 >"$R/client.log" 2>&1 &
sleep 2; at 640 5; shot tiled
read -r x y w h m < <(win); echo "window $x $y $w $h"
near "the window is its own at its edges" "$(px tiled $((x + 1)) $((y + h / 2))) / $(px tiled $((x + w - 2)) $((y + h / 2))) / $(px tiled $((x + w / 2)) $((y + h - 2)))" "48 64 96 / 48 64 96 / 48 64 96"
near "square under the bar" "$(px tiled $((x + 1)) $((y + 1))) / $(px tiled $((x + w - 2)) $((y + 1)))" "48 64 96 / 48 64 96"
[ "$(px tiled $x $((y + h - 1)))" != "48 64 96" ] && echo "PASS round at the bottom" || echo "FAIL square at the bottom"
at $((x + w - 26)) $((y - 26)) 0.6; shot hover; at 640 5 0.5
[ "$(px hover $((x + w - 36)) $((y - 26)))" != "$(px tiled $((x + w - 36)) $((y - 26)))" ] && echo "PASS a button lights up" || echo "FAIL no hover"
read -r W H < <(python3 -I -c 'import sys; from PIL import Image; print(*Image.open(sys.argv[1]).size)' "$R/tiled.png")
tile="$x $y $w $h"
btn 62; at 640 300; sleep 0.3; shot maximized
read -r x y w h m < <(win); is "maximized, its bar stays" "$x $y $w $h $m" "0 52 $W $((H - 52)) True"
is "the app drew at that size" "$(grep '^size' "$R/client.log" | tail -1)" "size $W $((H - 52))"
btn 62; read -r x y w h m < <(win); is "restored by its button" "$x $y $w $h $m" "$tile False"
click $((x + 200)) $((y - 26)); click $((x + 200)) $((y - 26)); sleep 1.2
read -r x y w h m < <(win); is "a double click maximizes" "$m" True
click 300 26; click 300 26; sleep 1.2; read -r x y w h m < <(win); is "and restores" "$x $y $w $h $m" "$tile False"
at $((x + w - 98)) $((y - 26)); "$core" msg pointer $((x + w - 98)) $((y - 26)) press >/dev/null; "$core" msg pointer $((x + w - 98)) $((y - 26)) release >/dev/null
for i in 1 2 3; do shot "min$i"; done; sleep 1
id=$("$core" msg windows | python3 -c 'import re,sys; print(max(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read()) or [0])))')
python3 "$here/scripts/probe/sock.py" 0.1 "RESTORE_WINDOW $id" >/dev/null 2>&1; for i in 1 2 3; do shot "back$i"; done; sleep 1.2; at 640 5; shot back
is "minimized and back as it was" "$(px back $((x + w / 2)) $((y - 40))) $(win)" "$(px tiled $((x + w / 2)) $((y - 40))) $tile False"
# Dragged by its bar and put back: the bar goes along into the card and out of it.
ptr() { "$core" msg pointer "$@" >/dev/null; }
bx=$((x + 200)) by=$((y - 26)); ptr $bx $by; ptr $bx $by press; for i in 6 14 24 30; do ptr $((bx + i)) $((by + i)); sleep 0.02; done
for i in 1 2 3; do shot "drag$i"; done; sleep 0.6; ptr $((bx + 30)) $((by + 30)) release; for i in 1 2 3; do shot "land$i"; done; sleep 1.5; at 640 5; shot landed
is "dragged and dropped where it was" "$(px landed $((x + w / 2)) $((y - 40))) $(win)" "$(px tiled $((x + w / 2)) $((y - 40))) $tile False"
# The theme's titlebar opacity, live: opaque it is one colour, clear it is the glass alone.
conf="$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"; mkdir -p "${conf%/*}"; touch "$conf"
bar() { python3 - "$conf" "$1" <<'P'
import re, sys
t = re.sub(r'(?m)^surfaceOpacity=.*\n', '', open(sys.argv[1]).read())
line = 'surfaceOpacity="{\\"bar\\":%s}"\n' % sys.argv[2]
t = t.replace('[Theme]\n', '[Theme]\n' + line) if '[Theme]\n' in t else t + '\n[Theme]\n' + line
open(sys.argv[1], 'w').write(t)
P
sleep 3; shot "opacity$1"; }
spread() { python3 -I -c '
import sys
from PIL import Image
x,y,w=map(int,sys.argv[2:5])
c=Image.open(sys.argv[1]).convert("L").crop((x+60,y-40,x+w//3,y-10)).getextrema()
print(c[1]-c[0])' "$R/$1.png" $x $y $w; }
bar 100; bar 0; a=$(spread opacity100) b=$(spread opacity0)
[ "$a" -le 4 ] && [ "$b" -gt 8 ] && echo "PASS the theme's opacity: $a opaque, $b clear" || echo "FAIL the theme's opacity: spread $a opaque, $b clear"
# The buttons at the other end, live: nothing left where they were, all of them where they went.
grep -q '^\[WindowButtons\]' "$conf" || printf '\n[WindowButtons]\nlayout="close,minimize,maximize:"\n' >>"$conf"
sleep 2.5; shot left
read -r x y w h m < <(win); click $((x + w - 62)) $((y - 26)); sleep 1; is "no button at the right any more" "$(win)" "$tile False"
click $((x + 98)) $((y - 26)); sleep 1.2; read -r x y w h m < <(win); is "maximized by the one at the left" "$m" True
btn $((w - 98)); is "and restored" "$(win)" "$tile False"
q overview open >/dev/null; sleep 1; shot overview; q overview close >/dev/null; sleep 1
read -r x y w h m < <(win); click $((x + 26)) $((y - 26)); for i in 1 2 3; do shot "close$i"; done; sleep 1
is "closed by its button" "$(win)" gone
echo finished; "$core" msg quit >/dev/null
