#!/usr/bin/env bash
# The overview's monitor previews, headless (plugin roles/output_previews.cpp): two extra monitors,
# their previews beside the strip (right of a column, above a row) clear of the symbolic and of the
# workspace in view; the pointer over one lights it, its symbol and the window under it; a window
# carried from the strip onto a preview lands on that monitor, and off a preview onto the strip; a
# click on a window there focuses it and closes the overview; a picture follows its window's
# commits; a plugin reload with the overview open; a monitor unplugged.
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-outprev/ (column-*.png, row-*.png).
#   scripts/probe/output_previews.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
"$root/scripts/probe/build.sh" >/dev/null
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/drive.sh" <<EOS2
#!/bin/bash
T=$tmp; M="\$MSC_BIN"; P=$root/build/probe/window_probe; F=$root/build/probe/frame_probe; SOCK="python3 $root/scripts/probe/sock.py"
EOS2
cat >>"$tmp/drive.sh" <<'EOS2'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
outs() { "$M" msg plugin outputs; }
at() { "$M" msg pointer "$1" "$2" ${3:-} >/dev/null; sleep "${4:-0.12}"; }
# box ID: its preview "x y w h"; wins ID: the windows on that monitor
box() { outs | sed -n "s/^preview $1 \([0-9-]* [0-9-]* [0-9]* [0-9]*\) .*/\1/p"; }
wins() { outs | sed -n "s/^extra $1 .* windows\(.*\)/\1/p" | xargs; }
# on ID WIN: the middle of a window on that preview
on() { outs | sed -n "s/^preview $1 .* $2@\([0-9-]*\),\([0-9-]*\),\([0-9]*\),\([0-9]*\).*/\1 \2 \3 \4/p" | awk '{print int($1+$3/2), int($2+$4/2)}'; }
mid() { echo "$1 $2 $3 $4" | awk '{print int($1+$3/2), int($2+$4/2)}'; }
focused() { "$M" msg plugin windows | python3 -c 'import json,sys; print(*[w["id"] for s in json.load(sys.stdin)["workspaces"] for w in s["windows"] if w["focused"]])'; }
newest() { "$M" msg windows | python3 -c 'import re,sys; print(max(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read()))))'; }
state() { "$M" msg plugin overview | cut -d" " -f2; }
# carry X Y X2 Y2: pressed, moved there, held (the drop is the caller's)
carry() { at $1 $2; at $1 $2 press; for i in 1 2 3 4 5 6 7 8; do at $(($1 + ($3 - $1) * i / 8)) $(($2 + ($4 - $2) * i / 8)) "" 0.04; done; sleep 0.5; }
drop() { at $1 $2 release; sleep 1.4; }
sleep 1
"$M" msg output create 1600x900 1 second >/dev/null; "$M" msg output create 1080x1440 1 third >/dev/null; sleep 0.6
A=$(outs | sed -n 's/^extra \([0-9]*\) second .*/\1/p'); B=$(outs | sed -n 's/^extra \([0-9]*\) third .*/\1/p')
"$P" 300 >/dev/null 2>&1 & sleep 1.5; W1=$(newest)
"$M" msg plugin outputs move focused "$A" >/dev/null; sleep 0.8
"$P" 300 >/dev/null 2>&1 & sleep 1.5; W2=$(newest)
echo "outputs $A $B windows $W1 $W2"; outs >"$T/outputs.txt"
for mode in column row; do
    if [ $mode = column ]; then $SOCK 0.5 "SET_SHELL_LAYOUT sidebar" "SET_SIDEBAR_STYLE bar right" >/dev/null
    else $SOCK 0.5 "SET_SHELL_LAYOUT topbar" >/dev/null; fi
    sleep 1.5; at 400 400
    check "$mode: none at 1:1" "$(outs | grep -c ^preview)" 0
    "$M" msg plugin overview open >/dev/null; sleep 1.2; at 410 410
    outs | tee "$T/$mode.txt"; "$M" msg plugin overview | tee -a "$T/$mode.txt"; grim "$T/$mode-open.png"
    check "$mode: both monitors" "$(outs | grep -c ^preview)" 2
    a=($(box $A)); b=($(box $B))
    if [ $mode = column ]; then [ ${b[1]} -ge $((a[1] + a[3])) ] && pass "$mode: in a line" || fail "$mode: ${a[*]} / ${b[*]}"
    else [ ${b[0]} -ge $((a[0] + a[2])) ] && pass "$mode: in a line" || fail "$mode: ${a[*]} / ${b[*]}"; fi
    # Pointed at: the monitor, then its window.
    at $(mid ${b[*]}); check "$mode: an empty monitor lit" "$(outs | grep ^pointed)" "pointed $B 0 hover 0"
    at $(on $A $W1); sleep 0.4; check "$mode: a window pointed at" "$(outs | grep ^pointed)" "pointed $A $W1 hover 0"; grim "$T/$mode-pointed.png"
    # W2 from the strip onto the second monitor's preview and back off it.
    ws=$("$M" msg plugin windows | python3 -c 'import json,sys
for i,s in enumerate(json.load(sys.stdin)["workspaces"]):
  for w in s["windows"]:
    if str(w["id"])==sys.argv[1]: print(i)' $W2)
    "$M" msg plugin overview >/dev/null
    src=$(python3 - "$("$M" msg plugin overview)" <<'PY'
import re,sys
p=re.search(r"pivot ([\d.-]+),([\d.-]+)",sys.argv[1]); x,y=map(float,p.groups())
print(int(x+(0.5*float(__import__("os").environ["MW"])-x)*.5), int(y+(0.5*float(__import__("os").environ["MH"])-y)*.5))
PY
)
    to="$((a[0] + a[2] * 4 / 5)) $((a[1] + a[3] / 2))"
    carry $src $to
    check "$mode: carried over it: lit, its tiles shown" "$(outs | sed -n "s/^preview $A .* \(lit 1 outlines [0-9]*\) .*/\1/p")" "lit 1 outlines 2"
    outs | grep -q "hover $A" && pass "$mode: its symbol lit" || fail "$mode: symbol"
    grim "$T/$mode-over.png"; at $to release 0.12; grim "$T/$mode-landing.png"; sleep 1.4
    check "$mode: dropped there" "$(wins $A | tr ' ' '\n' | sort -n | xargs)" "$(printf '%s\n' $W1 $W2 | sort -n | xargs)"
    check "$mode: the overview stays" "$(state)" open
    grim "$T/$mode-dropped.png"
    # From one preview to the other.
    carry $(on $A $W2) $(mid ${b[*]}); grim "$T/$mode-between.png"; drop $(mid ${b[*]})
    check "$mode: preview to preview" "$(wins $A) / $(wins $B)" "$W1 / $W2"
    # Let go where nothing is: back on its monitor.
    carry $(on $B $W2) 12 $((MH / 2)); "$M" msg key 0xff1b >/dev/null; sleep 0.3; at 12 $((MH / 2)) release; sleep 1.2
    check "$mode: cancelled, back there" "$(wins $B)" "$W2"
    [ "$(state)" = open ] || { "$M" msg plugin overview open >/dev/null; sleep 1.2; }
    # Off the preview onto the strip.
    carry $(on $B $W2) $src; drop $src
    check "$mode: back on the strip" "$(wins $B)" ""
    grim "$T/$mode-back.png"
    # A click: that window, focused, the overview shut.
    at $(on $A $W1); at $(on $A $W1) press; at $(on $A $W1) release; sleep 1.2
    check "$mode: a click goes to it" "$(state) $(focused)" "shut $W1"
    check "$mode: the previews go" "$(outs | grep -c ^preview)" 0
done
# Live: a window that keeps drawing.
"$F" 60 >/dev/null 2>&1 & sleep 1.5
"$M" msg plugin outputs move focused "$B" >/dev/null; sleep 0.8
"$M" msg plugin overview open >/dev/null; sleep 1.2; b=($(box $B))
g="${b[0]},${b[1]} ${b[2]}x${b[3]}"; for i in 1 2 3 4 5 6 7 8; do grim -g "$g" "$T/live-$i.png"; sleep 0.13; done
[ "$(md5sum "$T"/live-*.png | cut -d" " -f1 | sort -u | wc -l)" -gt 1 ] && pass "live pictures" || fail "live pictures"
# Only a subsurface of it draws (a player's video): followed at more than the old refresh's four a second.
pkill -f "$F 60" || true; sleep 0.6
PROBE_SUBSURFACE=1 "$F" 60 >/dev/null 2>&1 & sleep 1.5
[ "$(state)" = open ] && { "$M" msg plugin overview close >/dev/null; sleep 1; }
"$M" msg plugin outputs move $(newest) "$B" >/dev/null; sleep 0.8
"$M" msg plugin overview open >/dev/null; sleep 1.2; b=($(box $B)); g="${b[0]},${b[1]} ${b[2]}x${b[3]}"
t0=$(date +%s%N); for i in $(seq 1 12); do grim -g "$g" "$T/video-$i.png"; done; t1=$(date +%s%N)
n=$(md5sum "$T"/video-*.png | cut -d" " -f1 | sort -u | wc -l); ms=$(((t1 - t0) / 1000000))
echo "video: $n pictures in 12 shots over $ms ms"; [ $n -gt $((ms / 250 + 2)) ] && pass "a subsurface's video" || fail "a subsurface's video"
"$M" msg plugin reload >/dev/null; sleep 2; at 420 420
check "after a reload, still open" "$(state) $(outs | grep -c ^preview)" "open 2"; grim "$T/reloaded.png"
"$M" msg output remove third >/dev/null; sleep 1
check "unplugged: its preview goes" "$(outs | grep -c ^preview)" 1; grim "$T/unplugged.png"
touch "$T/finished"
EOS2
chmod +x "$tmp/drive.sh"
log="$(mktemp)"
export MW="${MW:-1280}" MH="${MH:-800}"
"$root/scripts/headless-shell.sh" -n outprev -t "${SECONDS_RUN:-95}" -s true -p "$plugin" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >"$log" 2>&1 || true
cp "$tmp"/*.txt "$tmp"/*.png /tmp/msc-outprev/ 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-outprev/core.log)"
grep -E "panicked|protocol error" /tmp/msc-outprev/core.log && echo "FAIL core.log" || true
rm -f "$log"
