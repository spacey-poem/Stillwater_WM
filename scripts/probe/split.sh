#!/bin/bash
# The interface layer in a process of its own (plugin/split, docs/split-plan.md), headless on 1920x1200: what it is for.
# Parts, each its own session, side by side (about a minute):
#   drag     a tile dragged with the interface stopped: it follows the pointer, and lands once it goes on
#   swipe    the workspace strip and the overview go with the fingers likewise, and settle by themselves if nobody says where
#   crash    kill -9 with windows open, while one is dragged, with a shortcut and a new window right after; again
#            and again; its connections and tiles are there after
#   hang     it stops: typing goes on, a new window opens, it is killed and the next one tiles
#   reload   a new build of it, a broken one (back to the last), `msg plugin reload`
#   bar, plugbar   the bottom bar, the built-in one and a plugin's (Mac-like): there all through a new build, and alive after it
#   barpart  the bar as a part of its own: made again alone, mended when it draws into nothing, the palette open all through
#   lock     killed behind a locked screen
#   values, bytes, flood, big   a process that says wild things instead (plugin/split/hostile.cpp): the core and the windows stay
#            (another seed each time; `ONLY="bytes bytes2 bytes3"`: several at once)
# Where windows are is read off the picture. All is left in /tmp/msc-split-<part>/.
#   [ONLY="crash hang"] scripts/probe/split.sh [<interface .so>]      (build: plugin/split/CMakeLists.txt)
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    dir="${SPLIT_DIR:-$here/build/split}"
    parts="${ONLY:-crash hang drag float swipe flight reload bar plugbar barpart lock values bytes flood big}"
    outs="$(mktemp -d)"; trap 'rm -rf "$outs"' EXIT
    one() {
        local p=$1 plugin="$so" seed=()
        case $p in
        reload) cp "$so" "$outs/interface.so"; plugin="$outs/interface.so"; export SPLIT_GOOD="$so" ;;
        bar | plugbar | barpart)
            cp "$so" "$outs/$p.so"; plugin="$outs/$p.so"; export SPLIT_GOOD="$so"
            mkdir -p "$outs/$p/stillwater"; echo "$(id -u) bottombar islands left shrink" >"$outs/$p/stillwater/shell_layout.conf"; seed=(-C "$outs/$p") ;;
        hang) export STILLWATER_INTERFACE_HANG_MS=2500 ;;
        drag | float | swipe) export STILLWATER_INTERFACE_HANG_MS=20000 ;;
        values* | bytes* | flood | big) export STILLWATER_HOSTILE=${p%%[0-9]*} STILLWATER_INTERFACE_AGAIN_MS=200 HOSTILE_EXE="$dir/hostile" ;;
        esac
        # (each session makes a random wallpaper, and the dragged card is glass: two places are compared, on the built-in plain one)
        if [ "$p" = drag ]; then
            mkdir -p "$outs/quiet"; printf '#!/bin/sh\n' >"$outs/quiet/stillwater-wallpaper-viewer"; chmod +x "$outs/quiet/stillwater-wallpaper-viewer"
            export PATH="$outs/quiet:$PATH"
        fi
        PART=$p SPLIT=1 SPLIT_DIR="$dir" MYSHELL_CORE_HEADLESS=1920x1200 "$here/scripts/headless-shell.sh" -n "split-$p" -t 110 -s true -p "$plugin" "${seed[@]}" \
            -- "$(realpath "$0")" >/dev/null 2>&1
        local out="/tmp/msc-split-$p/extra.log" log="/tmp/msc-split-$p/core.log"
        grep -E '^(PASS|FAIL|INFO)' "$out"
        grep -qx finished "$out" || echo "FAIL the run was cut off: $out"
        ! grep -aE "panicked at .*crates/|stack overflow|SIGSEGV" "$log" | sed 's/^/FAIL the core: /' | grep . || true
    }
    for p in $parts; do (one "$p") >"$outs/$p.txt" 2>&1 & done; wait
    for p in $parts; do sed "s/^/[$p] /" "$outs/$p.txt"; done
    ! grep -qE '^FAIL' "$outs"/*.txt; exit
fi

M="$MSC_BIN"; T="$XDG_RUNTIME_DIR"; KEYS="$here/build/probe/key_probe"
pass() { echo "PASS $*"; }
check() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: got '$2', want '$3'"; fi; }
line() { "$M" msg plugin status | grep '^interface:'; }
field() { line | sed -n "s/.*$1 \([^ ]*\).*/\1/p"; }
up() { for _ in $(seq 100); do [ "$(field interface:)" = up ] && return; sleep 0.05; done; echo "FAIL it didn't come up: $(line)"; }
C=(x d02020 20d020 2020d0 d0d020 d020d0 20d0d0); PIDS=()
open() { PROBE_MOVE=1 PROBE_APP_ID=w$1 PROBE_COLOR=ff${C[$1]} "$KEYS" 90 >"$T/w$1.log" 2>&1 & PIDS+=($!); sleep "${2:-0.8}"; }
alive() { local n=0; for p in "${PIDS[@]}"; do kill -0 "$p" 2>/dev/null && n=$((n + 1)); done; echo $n; }
# "w1 x,y wxh; w2 ...": the box round each opened window's colour (to 8 px: rounded corners, the glass's light),
# but for the screen's right 400 px: the bar's glass comes and goes there with the process.
layout() {
    grim "$T/now.png" && python3 -I - "$T/now.png" "${C[@]:1:${#PIDS[@]}}" <<'P'
import sys
from PIL import Image, ImageChops
im = Image.open(sys.argv[1]).convert("RGB")
im = im.crop((0, 0, im.width - 400, im.height))
for i, c in enumerate(sys.argv[2:], 1):
    want = tuple(int(c[k:k + 2], 16) for k in (0, 2, 4))
    d = ImageChops.difference(im, Image.new("RGB", im.size, want)).split()
    m = ImageChops.lighter(ImageChops.lighter(d[0], d[1]), d[2]).point(lambda v: 255 if v < 40 else 0)
    b = m.getbbox()
    if b and sum(m.crop(b).histogram()[128:]) > 2000:
        x, y, r, t = (round(v / 8) * 8 for v in b)
        print(f"w{i} {x},{y} {r - x}x{t - y}", end="; ")
P
}
tiles() { "$M" msg plugin tiles | sed -n 's/^workspace [0-9]*: //p' | tr '\n' ' '; }
tiled() { tiles | grep -o '[0-9]' | sort -u | tr -d '\n'; }  # which windows are tiles
at() { "$M" msg pointer "$1" "$2" ${3:-} >/dev/null; sleep "${4:-0.03}"; }
key() { "$M" msg realkey "$@" >/dev/null; }
typed() { : >"$T/typed"; local n; n=$(cat "$T"/w*.log | grep -c '^key 30 down'); key 30; sleep "${1:-0.2}"; echo $(($(cat "$T"/w*.log | grep -c '^key 30 down') - n)); }
# The left tile carried onto the right side: another layout. Super+Shift+3: the window with the keyboard goes away.
rearrange() { local was; was=$(tiles); at 400 400; at 400 400 press 0.1; for i in 1 2 3 4 5 6; do at $((400 + i * 160)) $((400 - i * 16)); done; at 1360 304 "" 0.5; at 1360 304 release 1
    [ "$(tiles)" != "$was" ] && pass "rearranged by hand: $was-> $(tiles)" || echo "FAIL the drag did nothing: $was"; }
shortcut() { key 125 press; key 42 press; key 4; key 42 release; key 125 release; }
# A connection to myshell-wm.sock held open: a request is a line in $T/ask, the answers go to $T/said.
hold() {
    mkfifo "$T/ask"
    python3 -I - "$T" <<'P' &
import os, socket, sys, threading
t = sys.argv[1]
s = socket.socket(socket.AF_UNIX); s.connect(t + "/myshell-wm.sock"); s.sendall(b"HELLO test 1\n")
def read():
    f = open(t + "/said", "wb", 0)
    while True:
        b = s.recv(1 << 20)
        if not b: f.write(b"CLOSED\n"); return
        f.write(b)
threading.Thread(target=read, daemon=True).start()
while os.path.exists(t + "/ask"):
    with open(t + "/ask") as f:
        for l in f: s.sendall(l.encode())
P
}
{
case $PART in
crash)
    up; hold; sleep 0.5
    open 1; open 2; open 3 1.5; before=$(layout); tiled=$(tiles)
    # Its last picture (the bar's buttons at the right) stays until the next one has drawn.
    bar() { grim -g "1520,0 400x1200" -t ppm "$T/$1.ppm"; }
    bar b0; kill -9 "$(field pid)"; n=0
    while [ $n -lt 25 ]; do bar "b$((n += 1))"; done
    python3 -I - "$T" $n <<'P'
import sys
from PIL import Image, ImageChops
t, n = sys.argv[1], int(sys.argv[2])
a = Image.open(f"{t}/b0.ppm").convert("L")
off = []
for i in range(1, n + 1):
    h = ImageChops.difference(a, Image.open(f"{t}/b{i}.ppm").convert("L")).histogram()
    off.append(100 * sum(h[24:]) / (a.width * a.height))
print("INFO the bar while it is replaced, % of its pixels changed:", " ".join(f"{v:.1f}" for v in off))
# (a frame with both, the old and the new: faint shadows twice)
print("PASS killed: the bar stays" if max(off) < 2 else f"FAIL the bar changed by up to {max(off):.1f} %")
P
    check "killed: the tiles stand" "$(layout)" "$before"
    up; sleep 0.6
    check "another process is up" "$(field start) $(field deaths)" "2 1"
    check "the layout is what it was" "$(layout)" "$before"; check "it knows the tiles" "$(tiles)" "$tiled"
    echo GET_WORKSPACE_RESERVED >"$T/ask"; sleep 0.4
    check "a client's connection outlived it" "$(grep -c WORKSPACE_RESERVED "$T/said") $(grep -c CLOSED "$T/said")" "1 0"
    check "typing goes on" "$(typed)" 1
    # Rearranged by hand, then killed: not back to an order of its own.
    rearrange; tiled=$(tiles); before=$(layout)
    kill -9 "$(field pid)"; up; sleep 0.6; check "rearranged: that is kept too" "$(tiles) $(layout)" "$tiled $before"
    # A drag it steered: over, the window is a tile again.
    sleep 15.5
    at 300 300; at 300 300 press 0.1; at 700 500; at 900 600 "" 0.2
    kill -9 "$(field pid)"; at 1000 700; at 1000 700 release 0.1; up; sleep 1
    check "killed in a drag: tiles again" "$(tiled) $(layout | grep -o 'w[1-9]' | tr '\n' ' ')" "123 w1 w2 w3 "
    at 960 300 press; at 960 300 release; check "the pointer is free" "$(typed)" 1
    # A shortcut and a window right after
    before=$(tiles); kill -9 "$(field pid)"; shortcut; up; sleep 0.8
    [ "$(tiles)" != "$before" ] && pass "a shortcut pressed while it was away is done by the next one" || echo "FAIL the shortcut was lost: $before"
    sleep 15.5; kill -9 "$(field pid)"; open 4 0; up; sleep 1.2
    check "a window opened meanwhile is tiled" "$(tiled)" 1234
    # Over and over
    for _ in 1 2 3 4 5; do p=$(field pid); [ "$p" = 0 ] || kill -9 "$p"; sleep 0.15; done
    check "it dies again and again: left alone a while" "$(field interface:)" down
    check "typing goes on without it" "$(typed)" 1
    open 5 0.8; layout | grep -q 'w5 ' && pass "so do windows" || echo "FAIL no window without it"
    for _ in $(seq 70); do [ "$(field interface:)" = up ] && break; sleep 0.1; done
    up; sleep 1; check "back in the end, all tiled" "$(tiled) $(alive)" "12345 5"
    ;;
drag)
    # What is dragged stays under the pointer with the interface stopped (ms_host.node_follow).
    up; open 1; open 2 1.2
    # The 120 px round one point in one picture and another in the other.
    seen() { python3 -I - "$T" "$@" <<'P'
import sys
from PIL import Image, ImageChops
t, a, ax, ay, b, bx, by = sys.argv[1], sys.argv[2], *map(int, sys.argv[3:5]), sys.argv[5], *map(int, sys.argv[6:8])
cut = lambda n, x, y: Image.open(f"{t}/{n}.png").convert("L").crop((x - 60, y - 60, x + 60, y + 60))
v = 100 * sum(ImageChops.difference(cut(a, ax, ay), cut(b, bx, by)).histogram()[24:]) / 14400
print("same" if v < 3 else f"{v:.1f} % differs")
P
    }
    at 300 300; at 300 300 press 0.1; for i in 1 2 3 4 5 6 7; do at $((300 + i * 20)) $((300 + i * 20)); done; sleep 1.2
    grim "$T/d0.png"; p=$(field pid); kill -STOP "$p"
    at 500 520; at 620 700 "" 0.2; grim "$T/d1.png"
    check "stopped: the card is under the pointer" "$(seen d0 440 440 d1 620 700)" same
    check "and no longer where it was" "$(seen d0 440 440 d1 440 440 | grep -c differs)" 1
    kill -CONT "$p"; sleep 0.4; grim "$T/d2.png"
    check "going on: still there" "$(seen d1 620 700 d2 620 700)" same
    kill -STOP "$p"; at 620 700 release 0.1; at 800 300 "" 0.1; grim "$T/d3.png"
    check "let go: it doesn't follow" "$(seen d2 620 700 d3 620 700)" same
    kill -CONT "$p"; sleep 1.2; check "dropped: both are tiles" "$(tiled) $(alive)" "12 2"; check "the same process all along" "$(field pid)" "$p"
    ;;
float)
    # A floating window in the hand goes on with the interface stopped (node_follow on a window).
    up; open 1; PROBE_MOVE=1 PROBE_APP_ID=myshell-pip PROBE_COLOR=ff${C[2]} "$KEYS" 90 >"$T/w2.log" 2>&1 & PIDS+=($!); sleep 2.5
    # The middle of the second window's colour, to 4 px.
    mid() { grim "$T/f.png" && python3 -I - "$T/f.png" <<'P'
import sys
from PIL import Image, ImageChops
im = Image.open(sys.argv[1]).convert("RGB")
d = ImageChops.difference(im, Image.new("RGB", im.size, (0x20, 0xd0, 0x20))).split()
x, y, r, b = ImageChops.lighter(ImageChops.lighter(d[0], d[1]), d[2]).point(lambda v: 255 if v < 40 else 0).getbbox() or (0, 0, 0, 0)
print(round((x + r) / 8) * 4, round((y + b) / 8) * 4)
P
    }
    near() { [ $(($1 - $3)) -ge -8 ] && [ $(($1 - $3)) -le 8 ] && [ $(($2 - $4)) -ge -8 ] && [ $(($2 - $4)) -le 8 ] && echo yes || echo "at $1,$2, not $3,$4"; }
    read -r x y <<<"$(mid)"; echo "INFO it floats round $x,$y"
    at "$x" "$y"; at "$x" "$y" press 0.15; for i in 1 2 3 4 5; do at $((x - i * 20)) $((y - i * 20)); done; sleep 0.4
    check "carried by the interface" "$(near $(mid) $((x - 100)) $((y - 100)))" yes
    p=$(field pid); kill -STOP "$p"
    at $((x - 200)) $((y - 250)); at $((x - 400)) $((y - 300)) "" 0.2
    check "stopped: it goes on under the pointer" "$(near $(mid) $((x - 400)) $((y - 300)))" yes
    kill -CONT "$p"; sleep 0.4; check "going on: still there" "$(near $(mid) $((x - 400)) $((y - 300)))" yes
    kill -STOP "$p"; at $((x - 440)) $((y - 320)); at $((x - 440)) $((y - 320)) release 0.1; at 300 900 "" 0.2
    check "let go: it stays" "$(near $(mid) $((x - 440)) $((y - 320)))" yes
    kill -CONT "$p"; sleep 1; check "and where the interface has it" "$(near $(mid) $((x - 440)) $((y - 320)))" yes
    check "the same process all along" "$(field pid) $(alive)" "$p 2"
    ;;
swipe)
    # ms_host.camera_follow. A swipe is 16 ms a step; the interface is stopped once it steers it.
    up; open 1; open 2; key 125 press; key 42 press; key 4; key 42 release; key 125 release; sleep 1.2; p=$(field pid)
    # How much of the screen differs between two pictures, %.
    off() { python3 -I - "$T/$1.png" "$T/$2.png" <<'P'
import sys
from PIL import Image, ImageChops
a, b = (Image.open(f).convert("L").resize((480, 300)) for f in sys.argv[1:3])
print(int(100 * sum(ImageChops.difference(a, b).histogram()[24:]) / (480 * 300)))
P
    }
    more() { [ "$2" -ge "$3" ] && pass "$1 ($2 %)" || echo "FAIL $1: $2 %, at least $3 wanted"; }
    less() { [ "$2" -le "$3" ] && pass "$1 ($2 %)" || echo "FAIL $1: $2 %, $3 at most wanted"; }
    try() {  # name dx dy
        grim "$T/$1-0.png"; "$M" msg swipe "$2" "$3" 3 90 >/dev/null; sleep 0.45; kill -STOP "$p"; sleep 0.15; grim "$T/$1-1.png"
        sleep 0.5; grim "$T/$1-2.png"; more "$1: it goes on with the fingers, the interface stopped" "$(off "$1-1" "$1-2")" 5
        sleep 1.8; grim "$T/$1-3.png"; sleep 0.2; grim "$T/$1-4.png"; less "$1: let go, it has settled" "$(off "$1-3" "$1-4")" 0
        kill -CONT "$p"; sleep 1.5; grim "$T/$1-5.png"
    }
    try strip 0 300; try strip-back 0 -300; try overview -180 0; try overview-back 180 0  # (the bar is on the right: left is away from it)
    check "the same process all along" "$(field pid)" "$p"; check "typing goes on" "$(typed | grep -c '[12]')" 1
    "$M" msg plugin overview | head -1 | sed 's/^/INFO /'
    ;;
flight)
    # Killed while a window flies into the bar, and while one comes back: the window isn't lost.
    up; open 1; open 2 1.5
    down() { "$M" msg plugin windows | python3 -c 'import json, sys; print(len(json.load(sys.stdin)["minimized"]))'; }
    id=$("$M" msg windows | python3 -c 'import json, sys; print([w["id"] for w in json.load(sys.stdin) if w["app_id"] == "w2"][0])')
    go() { python3 "$here/scripts/probe/sock.py" 0.05 "$1_WINDOW $id" >/dev/null & sleep 0.18; kill -9 "$(field pid)"; up; sleep 1.5; }
    go MINIMIZE; check "killed while it minimizes: it is minimized" "$(down) $(alive) $(tiled) $(layout | grep -c 'w2 ')" "1 2 1 0"
    go RESTORE; check "killed while it comes back: it is back" "$(down) $(alive) $(tiled) $(layout | grep -c 'w2 ')" "0 2 12 1"
    check "typing goes on" "$(typed)" 1
    ;;
hang)
    up; open 1; open 2; p=$(field pid); before=$(layout)
    kill -STOP "$p"; at 960 300; check "stopped: typing goes on" "$(typed 0.1)" 1
    t0=$(date +%s%N); open 3 0.5; layout | grep -q 'w3 ' && pass "a new window shows" || echo "FAIL no new window"
    check "it is still that one" "$(field pid)" "$p"
    for _ in $(seq 60); do [ "$(field pid)" != "$p" ] && break; sleep 0.05; done
    echo "INFO killed $((($(date +%s%N) - t0) / 1000000)) ms after the window came (told to after 2500)"
    up; sleep 1; check "the next one tiles all three" "$(tiled) $(field deaths) $(alive)" "123 1 3"
    ;;
reload)
    up; open 1; open 2; open 3; rearrange; tiled=$(tiles); before=$(layout)
    so="$STILLWATER_INTERFACE"
    "$M" msg plugin reload >/dev/null; sleep 1.5; up; check "reload: a new process, no death" "$(field start) $(field deaths)" "2 0"
    check "all as it was" "$(tiles) $(layout)" "$tiled $before"
    cp "$SPLIT_GOOD" "$so.new"; mv "$so.new" "$so"; sleep 1.5; up; sleep 0.6
    check "a new build: taken by itself" "$(field start) $(field deaths)" "3 0"; check "all as it was" "$(tiles) $(layout)" "$tiled $before"
    head -c 100000 /dev/urandom >"$so.new"; p=$(field pid); mv "$so.new" "$so"; sleep 1.5
    check "a broken one: the running one goes on" "$(field interface:) $(field pid) $(field deaths) $(tiles) $(layout)" "up $p 0 $tiled $before"
    grep -qa "doesn't load: the running one stays" "$T/core.log" && pass "and it is said" || echo "FAIL nothing in the log"
    cp "$SPLIT_GOOD" "$so.new"; mv "$so.new" "$so"; sleep 1.5; up; sleep 0.6
    check "a good one after it" "$(field start) $(field deaths) $(tiles) $(layout)" "4 0 $tiled $before"
    ;;
bar | plugbar | barpart)
    if [ $PART = plugbar ]; then
        id=dev.example.maclike; mkdir -p "$HOME/.local/share/stillwater/plugins"; cp -r "$here/build/plugin-pkg/$id" "$HOME/.local/share/stillwater/plugins/"
        for _ in $(seq 60); do "$M" msg plugin pkg list | grep -q $id && break; sleep 0.25; done
        "$M" msg plugin pkg enable $id >/dev/null; "$M" msg plugin barstyle ext-dev-example-maclike-dock >/dev/null; sleep 3
    fi
    up; at 960 500; sleep 1
    # The screen's last 60 px, and how far the furthest of some pictures of them is from the first (mean difference, 0-255).
    bar() { grim -g "0,1140 1920x60" -t ppm "$T/$1.ppm"; }
    far() { python3 -I - "$T" "$@" <<'P'
import sys
from PIL import Image, ImageChops, ImageStat
t = sys.argv[1]
a = Image.open(f"{t}/{sys.argv[2]}.ppm").convert("L")
print(round(max(ImageStat.Stat(ImageChops.difference(a, Image.open(f"{t}/{n}.ppm").convert("L"))).mean[0] for n in sys.argv[3:]), 3))
P
    }
    less() { python3 -I -c 'import sys; sys.exit(not float(sys.argv[1]) < float(sys.argv[2]) * float(sys.argv[3]))' "$1" "$2" "${3:-1}"; }
    lit() { local x y w h; read -r x y w h <<<"$("$M" msg plugin skiabar target start)"; at $((x + w / 2)) $((y + h / 2)) "" 0.7; bar "$1"; at 960 500 "" 0.7; }
    if [ $PART = barpart ]; then
        q() { "$M" msg plugin "$@"; }
        there() { bar "$1"; less "$(far b0 "$1")" "$gone" 0.2; }
        pid=$(field pid); bar b0
        q skiabar off >/dev/null; sleep 0.8; bar none; q skiabar on >/dev/null; sleep 2; gone=$(far b0 none)
        less 1 "$gone" && there on && pass "off and on ($gone)" || echo "FAIL off and on: $gone"
        old=$(q skiabar); q skiabar restart >/dev/null; sleep 1; new=$(q skiabar)
        there again && [ "${old%%)*}" != "${new%%)*}" ] && pass "made again alone: $new" || echo "FAIL made again: $old -> $new"
        # Into a canvas that is gone: nothing there, then mended by itself.
        q skiabar break >/dev/null; sleep 0.8; bar broken
        less "$gone" "$(far b0 broken)" 2 && pass "broken: no bar" || echo "FAIL it wasn't broken: $(far b0 broken) of $gone"
        t0=$(date +%s%N); for _ in $(seq 60); do case $(q skiabar) in *") drawn"*) break ;; esac; sleep 0.25; done
        ms=$((($(date +%s%N) - t0) / 1000000)); sleep 0.8
        there mended && pass "mended by itself after $ms ms: $(q skiabar)" || echo "FAIL not mended: $(q skiabar)"
        grep -qa "has drawn nothing: made again" "$T/core.log" && pass "and it is said" || echo "FAIL nothing in the log"
        n=$(q skiabar); sleep 7; check "then it is left alone" "$(q skiabar)" "$n"
        # What isn't the bar stays as the bar changes.
        # (Opened as a person does, by Super: `palette open` only fills it. Compared where the bar isn't.)
        mid() { python3 -I - "$T/$1.png" "$T/$2.png" <<'P'
import sys
from PIL import Image, ImageChops
a, b = (Image.open(f).convert("RGB") for f in sys.argv[1:])
w, h = a.size; box = (0, 0, w * 9 // 10, h * 9 // 10)
d = ImageChops.difference(a.crop(box), b.crop(box)).convert("L").point(lambda v: 255 * (v > 24))
print(round(100 * d.histogram()[255] / (d.size[0] * d.size[1]), 2))
P
        }
        grim "$T/shut.png"; "$M" msg key 0xffeb 0 >/dev/null; "$M" msg key 0xffeb 0 release >/dev/null; sleep 1.2; grim "$T/palette.png"
        q skiabar restart >/dev/null; sleep 1.2; grim "$T/palette-after.png"
        o=$(mid shut palette); k=$(mid palette palette-after)
        less 1 "$o" && pass "the palette is open ($o % of the screen)" || echo "FAIL the palette didn't open: $o %"
        less "$k" 0.1 && pass "and stays through it ($k % differs)" || echo "FAIL it didn't stay: $k % differs"
        "$M" msg key 0xff1b >/dev/null; "$M" msg key 0xff1b >/dev/null; sleep 0.8; grim "$T/shut2.png"; k=$(mid shut shut2)
        less "$k" 0.1 && pass "Escape still closes it" || echo "FAIL Escape doesn't close it: $k % differs"
        check "the same process all through" "$(field pid) $(field deaths)" "$pid 0"
        for s in topbar bottombar; do q barstyle $s >/dev/null; sleep 1.5; case $(q skiabar) in *") drawn"*) pass "another style draws: $s" ;; *) echo "FAIL $s: $(q skiabar)" ;; esac; done
        there back && pass "and the first one again" || echo "FAIL the first style again: $(far b0 back) of $gone"
        echo finished; "$M" msg quit >/dev/null; exit
    fi
    bar b0; lit h0; hover=$(far b0 h0)
    "$M" msg plugin skiabar off >/dev/null; sleep 0.8; bar none; "$M" msg plugin skiabar on >/dev/null; sleep 2; bar b1; gone=$(far b0 none)
    echo "INFO off: $gone from the first picture; on again: $(far b0 b1); the start button under the pointer: $hover"
    less 1 "$gone" && less "$(far b0 b1)" "$gone" 0.2 && pass "turned off and on again" || echo "FAIL turned off and on again"
    said=$("$M" msg plugin skiabar); sleep 0.5; bar b2
    case $said in "skia bar on"*) less "$(far b0 b2)" "$gone" 0.2 && pass "asked how it is, it stays" || echo "FAIL a question took it off" ;; *) echo "FAIL asked how it is: $said"; "$M" msg plugin skiabar on >/dev/null; sleep 2 ;; esac
    for round in 1 2; do
        cp "$SPLIT_GOOD" "$STILLWATER_INTERFACE.new"; mv "$STILLWATER_INTERFACE.new" "$STILLWATER_INTERFACE"
        shots=(); for i in $(seq 40); do bar "r$round-$i"; shots+=("r$round-$i"); done
        up; sleep 2; bar "a$round"; lit "h$round"
        check "a new build: taken" "$(field start) $(field deaths)" "$((round + 1)) 0"
        d=$(far b0 "${shots[@]}")
        # (A plugin's: the built-in stands in until the plugin is loaded, a second or so.)
        if [ $PART = plugbar ]; then echo "INFO the furthest during it: $d of $gone"; else less "$d" "$gone" 0.4 && pass "the bar was there all through it ($d)" || echo "FAIL the bar went during it: $d of $gone"; fi
        d=$(far b0 "a$round"); less "$d" "$gone" 0.2 && pass "and is there after it ($d)" || echo "FAIL the bar isn't there after it: $d of $gone"
        d=$(far "a$round" "h$round"); less "$hover" "$d" 2 && pass "and lights up under the pointer" || echo "FAIL it doesn't answer the pointer: $d, was $hover"
    done
    ;;
lock)
    up; open 1; open 2; tiled=$(tiles)
    "$here/build/probe/input_grab_probe" lock 8 >"$T/lock.log" 2>&1 & sleep 1.8
    check "locked: no window gets a key" "$(typed) $(layout)" "0 "
    kill -9 "$(field pid)"; check "killed: still locked" "$(typed 0.05) $(layout)" "0 "
    up; check "the next one is up: still locked" "$(typed) $(layout)" "0 "
    shortcut; sleep 6
    check "unlocked by the locker; no shortcut worked meanwhile" "$(tiles)" "$tiled"; check "typing" "$(typed)" 1
    ;;
values* | bytes* | flood | big)
    free() { awk '/^MemAvailable/ {print int($2 / 1024)}' /proc/meminfo; }; had=$(free); least=$had
    sleep 1; open 1; open 2; before=$(alive)
    for _ in $(seq 100); do sleep 0.25; now=$(free); [ "$now" -lt "$least" ] && least=$now; done
    # (The core's own share is 2 GiB at most: render/blur.rs.)
    [ $((had - least)) -lt 3500 ] && pass "the machine keeps its memory ($((had - least)) MB less at the most)" || echo "FAIL it took $((had - least)) MB"
    check "the core answers" "$("$M" msg outputs | grep -c headless | sed 's/[1-9][0-9]*/1/')" 1
    # (An interface may send any client away, so not every one stays.)
    for _ in 1 2 3 4 5 6; do open 3 0.6; kill -0 "${PIDS[-1]}" 2>/dev/null && came=yes && break; done
    check "a client can still come" "${came:-}" yes
    echo "INFO $(line); $before then $(alive) apps (it may close windows)"
    ;;
esac
echo finished
[ ! -p "$T/ask" ] || { mv "$T/ask" "$T/asked"; echo >"$T/asked"; }  # (its reader ends)
} 2>&1
"$M" msg quit >/dev/null
