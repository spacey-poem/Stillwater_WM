#!/usr/bin/env bash
# Rearranging tiles by hand, headless (roles/tile_drag.cpp, lanes.hpp, tile_tree.hpp), on a 1920x1200
# desktop. A drop must leave what its outlines showed. Three parts, each its own session, side by side:
#   desk      half + two quarters into thirds and back, a swap, a row along the bottom, Escape, a
#             divider at its limit, minimized and back into its tile, a reload
#   overview  the same drags zoomed out: on its own workspace, onto one with no room, into the gap
#             between two (a new workspace), onto another workspace
#   old       with OLD=OLD.so only: that interface layer's tiles (the dwindle tree's) after PLUGIN.so
#             is loaded over it
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-lanes-<part>/ (drag-*.png: outlines on their way).
#   [ONLY=desk|overview|old] [OLD=OLD.so] scripts/probe/tile_lanes.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
if [ -z "${ONLY:-}" ]; then
    "$root/scripts/probe/build.sh" >/dev/null 2>&1
    parts="desk overview"; [ -z "${OLD:-}" ] || parts="$parts old"
    outs="$(mktemp -d)"; trap 'rm -rf "$outs"' EXIT
    for p in $parts; do ONLY=$p "$0" "$plugin" >"$outs/$p" 2>&1 & done
    wait
    for p in $parts; do echo "-- $p"; cat "$outs/$p"; done
    exit
fi
name="lanes-$ONLY"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
use="$plugin"
[ "$ONLY" != old ] || { use="$tmp/libstillwater-interface.so"; cp "$OLD" "$use"; }
cat >"$tmp/seen.py" <<'EOS2'
import sys
from PIL import Image, ImageChops
im = Image.open(sys.argv[1]).convert("RGB"); c = tuple(int(sys.argv[2][i:i + 2], 16) for i in (0, 2, 4))
d = ImageChops.difference(im, Image.new("RGB", im.size, c)).convert("L").point(lambda v: 255 if v < 3 else 0)
b = d.getbbox()
print(*(((b[0] + b[2]) // 2, (b[1] + b[3]) // 2, b[2] - b[0], b[3] - b[1]) if b else (0, 0, 0, 0)))
EOS2
cat >"$tmp/drive.sh" <<EOS2
#!/bin/bash
T=$tmp; M="\$MSC_BIN"; KEYS=$root/build/probe/key_probe; NEW=$plugin; PART=$ONLY
EOS2
cat >>"$tmp/drive.sh" <<'EOS2'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
raw() { "$M" msg plugin tiles | grep ^workspace; }
# The workspaces' tiles, the windows by the order they opened (1, 2, ...).
tiles() { raw | sed 's/^workspace [0-9]*: //' | python3 -I -c 'import re,sys
ids=sys.argv[1].split(); print(*re.sub(r"\d+", lambda m: str(ids.index(m[0])+1) if m[0] in ids else m[0], sys.stdin.read()).split())' "$IDS"; }
ids() { "$M" msg windows | python3 -c 'import re,sys; print(*sorted(set(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read())))))'; }
C=(x 5b7fa3 a35b6b 5ba364 755ba3)
open() { PROBE_MOVE=1 PROBE_APP_ID=lane.$1 PROBE_COLOR=ff${C[$1]} PROBE_MIN=${2:-} "$KEYS" 90 >/dev/null 2>&1 & sleep 0.9; IDS=$(ids); }
at() { "$M" msg pointer "$1" "$2" ${3:-} >/dev/null; sleep "${4:-0.03}"; }
# seen N: where window N is on the screen now, by its colour: "cx cy w h"
seen() { at 2 2; grim "$T/seen.png"; python3 -I "$T/seen.py" "$T/seen.png" ${C[$1]}; }
# carry X Y X2 Y2 [NAME]: pressed (the client asks for a move), moved there, held; NAME: pictures on the way
carry() {
    at $1 $2; at $1 $2 press 0.1
    for i in 1 2 3 4 5 6; do at $(($1 + ($3 - $1) * i / 6)) $(($2 + ($4 - $2) * i / 6)); done
    [ -z "${5:-}" ] || { grim "$T/drag-$5-a.png"; grim "$T/drag-$5-b.png"; }
    sleep 0.5; [ -z "${5:-}" ] || grim "$T/drag-$5-c.png"
}
drop() { at $1 $2 release; sleep 0.9; }
move() { carry "$@"; drop $3 $4; }
sock() { python3 -I -c 'import os,socket,sys,time
s=socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"]+"/myshell-wm.sock"); s.sendall(("HELLO t 1\n"+sys.argv[1]+"\n").encode()); time.sleep(float(sys.argv[2]))' "$1" "${2:-1}"; }
end() { touch "$T/finished"; "$M" msg quit >/dev/null; exit; }
IDS=""
# The tiles' area: 5,5 1856x1190 (the bar on the right).
R=1852; B=1186
[ $PART != old ] || sock "SET_SPAWN_LIMIT 6" 0.3
open 1; open 2; open 3
if [ $PART = old ]; then
    "$M" msg plugin tiles | tee "$T/old.txt"
    cp "$NEW" "$T/new.so"; mv "$T/new.so" "$T/libstillwater-interface.so"; sleep 3
    "$M" msg plugin tiles | tee "$T/new.txt"; end
fi
check "a half and two quarters" "$(tiles)" "|1|2,3|"
if [ $PART = desk ]; then
    move 1500 900 $R 400 thirds
    check "to the right edge: thirds" "$(tiles)" "|1|2|3|"
    move 1600 300 930 900 column
    check "the third under the second" "$(tiles)" "|1|2,3|"
    move 400 400 1400 300 swap
    check "a swap" "$(tiles)" "|2|1,3|"
    carry 400 400 1400 300; "$M" msg realkey 1 >/dev/null; sleep 0.6; at 1400 300 release; sleep 0.3
    check "Escape: as it was" "$(tiles)" "|2|1,3|"
    move 1400 900 $R 400; check "thirds again" "$(tiles)" "|2|1|3|"
    move 1600 300 930 $B bottom
    check "a row along the bottom" "$(tiles)" "=2,1=3="
    # The divider between the rows, dragged past what the smallest tile allows.
    at 930 600; read -r x y <<<"$("$M" msg plugin splits | awk '$1=="line"{print int($3+$5/2), int($4+$6/2); exit}')"
    at $x $y; sleep 0.2; at $x $y press; at $x $((y + 200)); at $x 1180; sleep 0.2; at $x 1180 release; sleep 0.6
    read -r _ _ _ h <<<"$(seen 3)"
    # 422, of which the colour match misses the blended edge.
    [ "$h" -ge 417 ] && [ "$h" -le 422 ] && pass "the divider stops at the smallest tile ($h px)" || fail "the divider: $h px"
    before=$(raw); one=$(echo $IDS | cut -d' ' -f1)
    sock "MINIMIZE_WINDOW $one"; check "minimized: two left" "$(tiles)" "=2=3="
    sock "RESTORE_WINDOW $one"; check "restored into its tile" "$(raw)" "$before"
    "$M" msg plugin reload >/dev/null; sleep 2; check "the same after a reload" "$(raw)" "$before"
    end
fi
# A window that needs 1500x900: nothing here leaves it that.
open 4 1500x900
check "one that needs 1500x900 gets a workspace of its own" "$(tiles)" "|1|2,3| |4|"
"$M" msg plugin overview open >/dev/null; sleep 1; "$M" msg plugin overview; grim "$T/overview.png"
for i in 1 2 3 4; do seen $i; done
read -r x y w h <<<"$(seen 3)"
move $x $y $((x + w / 2 - 3)) $((y - 20)) ov-thirds
check "overview: to the right edge: thirds" "$(tiles)" "|1|2|3| |4|"; grim "$T/ov-1.png"
read -r x y w h <<<"$(seen 2)"; read -r bx by bw bh <<<"$(seen 4)"
move $x $y $((bx + bw / 4)) $by ov-full
check "overview: onto one with no room: nothing moves" "$(tiles)" "|1|2|3| |4|"
read -r x y w h <<<"$(seen 3)"; read -r bx by bw bh <<<"$(seen 4)"
move $x $y $bx $((by - bh / 2 - 12)) ov-gap
check "overview: into the gap: a workspace of its own" "$(tiles)" "|1|2| |3| |4|"; grim "$T/ov-2.png"
for i in 1 2 3 4; do seen $i; done
read -r x y w h <<<"$(seen 2)"; read -r bx by bw bh <<<"$(seen 3)"
move $x $y $((bx + bw / 2 - 3)) $by ov-other
check "overview: onto another workspace" "$(tiles)" "|1| |3|2| |4|"; grim "$T/ov-3.png"
end
EOS2
chmod +x "$tmp/drive.sh"
MYSHELL_CORE_HEADLESS=1920x1200 "$root/scripts/headless-shell.sh" -n "$name" -t "${SECONDS_RUN:-60}" -s true -p "$use" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >"$tmp/run.log" 2>&1 & run=$!
for _ in $(seq 65); do [ -e "$tmp/finished" ] && break; kill -0 $run 2>/dev/null || break; sleep 1; done
wait $run 2>/dev/null || true
cp "$tmp"/*.txt "$tmp"/*.png "/tmp/msc-$name/" 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-$name/core.log)"
# (xwayland-satellite panics in its src/server/mod.rs when the session quits under it: not ours.)
grep -E "panicked|protocol error" "/tmp/msc-$name/core.log" | grep -v "at src/server/mod.rs" && echo "FAIL core.log" || true
