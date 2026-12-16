#!/usr/bin/env bash
# A numbered workspace on an extra monitor, headless (plugin roles/output_workspaces.cpp): Super+3
# takes the keyboard and the pointer there (empty or not), Super+1 and Super+` bring them back;
# new windows open there while it has the focus; Super+Shift+3 there and back out, Super+Shift+2
# off it; minimized and back; its last window closed; an app rule; a reserved number; from the
# overview; a swipe's workspace change; a plugin reload; unplugged and plugged back; a number
# with windows on the strip given to a monitor; the number taken away; Settings (if built);
# Ctrl+Alt+Super(+Shift)+arrows over three monitors, up to a monitor's limit.
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-monws/.
#   scripts/probe/monitor_workspaces.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
"$root/scripts/probe/build.sh" >/dev/null
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/seed/stillwater"
echo '[{"app_id":"ruled","label":"Ruled","title":"","workspace":3,"first_only":false,"enabled":true}]' >"$tmp/seed/stillwater/workspace_assignments.json"
cat >"$tmp/drive.sh" <<EOS2
#!/bin/bash
T=$tmp; M="\$MSC_BIN"; P=$root/build/probe/window_probe; SOCK="python3 $root/scripts/probe/sock.py"; SETTINGS=$root/build/tools/settings/stillwater-settings
EOS2
cat >>"$tmp/drive.sh" <<'EOS2'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
outs() { "$M" msg plugin outputs; }
ptr() { outs | sed -n 's/^pointer //p'; }
wins() { outs | sed -n 's/^extra [0-9]* second .* windows\(.*\)/\1/p' | xargs -n1 2>/dev/null | sort -n | xargs; }
focused() { "$M" msg windows | python3 -c '
import json,sys
def walk(v):
    if isinstance(v,dict):
        if v.get("focused") and "id" in v: print(v["id"])
        for x in v.values(): walk(x)
    elif isinstance(v,list):
        for x in v: walk(x)
walk(json.load(sys.stdin))' | sort -u | xargs; }
newest() { "$M" msg windows | python3 -c 'import re,sys; print(max(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read()) or [0])))'; }
# fixed number shown on the strip with how many windows; "active": the number in view
strip() { "$M" msg plugin windows | python3 -c '
import json,sys
j=json.load(sys.stdin)
print(*["%s:%s"%(w.get("fixed",0),",".join(sorted(str(x["id"]) for x in w["windows"]))) for w in j["workspaces"]], "active", j["workspaces"][j["active"]].get("fixed",0) if j["active"] else "home")'; }
super() { "$M" msg key "$1" 24 >/dev/null; sleep "${2:-1}"; }       # Super (logo + main)
supershift() { "$M" msg key "$1" 25 >/dev/null; sleep 1; }
click() { for a in "" press release; do "$M" msg pointer $1 $2 $a >/dev/null; sleep 0.3; done; }
# open [APPID]: a new window; its id in W
open() { PROBE_APP_ID="${1:-plain}" "$P" 300 >/dev/null 2>&1 & PID=$!; sleep 1.6; W=$(newest); }
K1=0x31 K2=0x32 K3=0x33 K4=0x34 K5=0x35 HOME=0x60
sleep 1
"$M" msg output create 1600x900 1 second >/dev/null; sleep 0.6; "$M" msg pointer 300 300 >/dev/null
$SOCK 0.4 "SET_WORKSPACE_MONITOR second 3" | tee "$T/set.txt"; $SOCK 0.4 "SET_MONITOR_MAX_WINDOWS second 2" >/dev/null
grep -q 'WORKSPACE_MONITORS {"second":3}' "$T/set.txt" && pass "told" || fail "told"
c=$(outs | sed -n 's/^extra [0-9]* second \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\) .*/\1 \2 \3 \4/p' | awk '{print $1+$3/2, $2+$4/2}')
MID="$((MW / 2)) $((MH / 2))"
super $K1; open; A=$W; check "one on workspace 1" "$(strip | grep -c "1:$A")" 1

super $K3; check "Super+3: the pointer to its centre" "$(ptr)" "$c"; check "  empty: no window has the keyboard" "$(focused)" ""
strip | grep -q " 3:" && fail "3 isn't on the strip: $(strip)" || pass "3 isn't on the strip"
open; B=$W; check "a new window opens there" "$(wins)" "$B"; check "  and has the keyboard" "$(focused)" "$B"; grim "$T/there.png"
super $K1; check "Super+1: back" "$(focused) / $(ptr)" "$A / $MID"
"$M" msg pointer 300 300 >/dev/null; super $K2; super $K1; check "on the main screen the pointer stays" "$(focused) / $(ptr)" "$A / 300 300"
super $K3; check "Super+3: its window" "$(focused) / $(ptr)" "$B / $c"
super $HOME; check "Super+\`: home, nothing focused" "$(focused) / $(ptr) / $(strip | sed 's/.*active //')" " / $MID / home"
super $K5; check "an empty one: nothing focused" "$(focused) / $(strip | sed 's/.*active //')" " / 5"
open; D=$W; check "  its new window on the strip" "$(wins) / $(strip | grep -c "5:$D")" "$B / 1"
# The limit, then a third.
super $K3; open; E=$W; check "a second there" "$(wins)" "$(printf '%s\n' $B $E | sort -n | xargs)"
open; G=$W; check "full: the third on the strip" "$(wins | wc -w) $(focused)" "2 $G"; kill $PID; sleep 1
# Moving.
super $K3; supershift $K2; H=$(focused); check "Super+Shift+2: off it, the focus stays" "$(wins | wc -w) $(strip | grep -cE "2:[0-9]+")" "1 1"; check "  its other window focused" "$H" "$(wins)"
super $K1; supershift $K3; check "Super+Shift+3: there" "$(wins | wc -w) $(wins | grep -cw $A)" "2 1"
[ "$(focused)" != "$A" ] && pass "  the focus doesn't go with it" || fail "  focus $A"
super $K3; "$M" msg plugin outputs >/dev/null; F=$(focused); supershift $K3
check "Super+Shift+3 again: back out, with the view" "$(wins | wc -w) $(focused) $(ptr)" "1 $F $MID"
# Minimized and back.
super $K3; R=$(focused); $SOCK 0.3 "MINIMIZE_WINDOW $R" >/dev/null; sleep 1.2; check "minimized: off it" "$(wins)" ""; grim -o second "$T/bare.png"
$SOCK 0.3 "RESTORE_WINDOW $R" "ACTIVATE_WINDOW $R" >/dev/null; sleep 1.5; check "restored: back there" "$(wins) $(focused)" "$R $R"
grim -o second "$T/restored.png"; cmp -s "$T/restored.png" "$T/bare.png" && fail "  and drawn" || pass "  and drawn"
# An app rule from elsewhere.
super $K5; open ruled; Q=$W; check "its app opens there" "$(wins | grep -cw $Q)" 1; check "  the strip stays" "$(strip | sed 's/.*active //')" 5
kill $PID; sleep 1; check "closed: the focus stays there" "$(focused)" "$(wins)"
# Reserved: only its apps.
$SOCK 0.3 "SET_WORKSPACE_RESERVED [3]" >/dev/null; super $K3; open; check "reserved: another app opens on the strip" "$(wins | grep -cw $W)" 0; kill $PID; sleep 0.6; $SOCK 0.3 "SET_WORKSPACE_RESERVED []" >/dev/null
# The strip's workspace by another way.
super $K3; $SOCK 0.3 "ACTIVATE_WORKSPACE 0" >/dev/null; sleep 0.6; check "the strip switched otherwise: the keyboard off it" "$(focused)" ""
# From the overview, with its outline drawn.
super $K1; "$M" msg plugin overview open >/dev/null; sleep 1.3; grim "$T/overview.png"; super $K3 1.3
check "from the overview" "$("$M" msg plugin overview | cut -d" " -f2) $(focused) $(ptr)" "shut $(wins) $c"
"$M" msg plugin reload >/dev/null; sleep 2; check "after a reload" "$(outs | grep -c "second .* number 3") $(wins)" "1 $R"
super $K5; super $K3; check "  Super+3" "$(focused) / $(ptr)" "$R / $c"
# Unplugged: the number on the strip with its window; plugged back: there again.
"$M" msg output remove second >/dev/null; sleep 1.5; check "unplugged: 3 on the strip" "$(strip | grep -c "3:$R")" 1
super $K3; check "  Super+3 goes to it" "$(focused) / $(strip | sed 's/.*active //')" "$R / 3"
"$M" msg output create 1600x900 1 second >/dev/null; sleep 2; check "plugged back: there" "$(wins) $(strip | grep -c " 3:")" "$R 0"
# A number with windows on the strip given to it: 3's own window stays, 5's go over as they fit.
$SOCK 0.4 "SET_WORKSPACE_MONITOR second 5" >/dev/null; sleep 1.5; check "another number: its windows go over" "$(wins) $(strip | grep -c " 5:")" "$(printf '%s\n' $R $D | sort -n | xargs) 0"
super $K5; check "  Super+5" "$(ptr)" "$c"
if [ -x "$SETTINGS" ]; then
    super $K1; LD_LIBRARY_PATH=/usr/local/lib/stillwater/skia:${LD_LIBRARY_PATH:-} "$SETTINGS" --page 'display#arrangement' >"$T/settings.log" 2>&1 & sleep 7
    click 835 270; sleep 1; grim "$T/settings.png"
    click 732 565; sleep 1; grim "$T/settings-set.png"; check "set in Settings" "$($SOCK 0.4 GET_WORKSPACE_MONITORS | grep -c "{\"second\":6}")" 1; $SOCK 0.4 "SET_WORKSPACE_MONITOR second 5" >/dev/null; sleep 0.6
    super $K5
fi
$SOCK 0.4 "SET_WORKSPACE_MONITOR second 0" >/dev/null; sleep 0.6; "$M" msg pointer 1700 400 >/dev/null; super $K1; super $K5; check "no number: 5 is the strip's" "$(ptr) $(strip | sed 's/.*active //')" "$MID 5"
# By direction: second on the right of the main one, third right of second, no numbers.
"$M" msg output create 1000x700 1 third >/dev/null; sleep 1.5
go() { "$M" msg key $1 ${2:-30} >/dev/null; sleep 0.9; }   # Ctrl+Alt+Super, 31 with Shift
on() { outs | sed -n "s/^extra [0-9]* $1 .* windows\(.*\)/\1/p" | wc -w; }
LEFT=0xff51 UP=0xff52 RIGHT=0xff53
c3=$(outs | sed -n 's/^extra [0-9]* third \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\) .*/\1 \2 \3 \4/p' | awk '{print $1+$3/2, $2+$4/2}')
super $K4; "$M" msg pointer 300 300 >/dev/null; open; X=$W
go $RIGHT; check "right: the second monitor" "$(ptr)" "$c"; go $RIGHT; check "  and the third, empty" "$(focused) / $(ptr)" " / $c3"
go $RIGHT; check "  none past it: nothing" "$(ptr)" "$c3"; go $LEFT; go $LEFT; check "left twice: back on the main one" "$(focused) / $(ptr)" "$X / $MID"
go $UP; check "none above: nothing" "$(focused) / $(ptr) / $(strip | sed 's/.*active //')" "$X / $MID / 4"
n=$(on second); while [ $n -gt 0 ]; do go $RIGHT; go $LEFT 31; go $LEFT; super $K4; m=$(on second); [ $m -lt $n ] || break; n=$m; done; check "its windows moved off one by one" "$n" 0
super $K4; "$M" msg plugin outputs >/dev/null; V=$(focused); go $RIGHT 31; check "Shift: the window goes, the focus with it" "$(on second) $(focused) / $(ptr)" "1 $V / $c"
go $RIGHT 31; check "  on to the third" "$(on second) $(on third) $(focused) / $(ptr)" "0 1 $V / $c3"
go $LEFT 31; go $LEFT 31; check "  and home to the main one" "$(on second) $(on third) $(focused) / $(ptr)" "0 0 $V / $MID"
$SOCK 0.4 "SET_MONITOR_MAX_WINDOWS second 1" >/dev/null; open; go $RIGHT 31; go $LEFT; super $K4; F=$(focused); go $RIGHT 31
check "full: it stays, focused" "$(on second) $(focused)" "1 $F"; grim "$T/direction.png"
check "saved" "$(cat "$XDG_CONFIG_HOME/stillwater/workspace_monitors.json")" "{}"
touch "$T/finished"
EOS2
chmod +x "$tmp/drive.sh"
export MW="${MW:-1280}" MH="${MH:-800}"
"$root/scripts/headless-shell.sh" -n monws -t "${SECONDS_RUN:-185}" -s true -C "$tmp/seed" -p "$plugin" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >"$tmp/log" 2>&1 || true
cp "$tmp"/*.txt "$tmp"/*.png "$tmp"/*.log /tmp/msc-monws/ 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-monws/core.log)"
grep -E "panicked|protocol error" /tmp/msc-monws/core.log && echo "FAIL core.log" || true
