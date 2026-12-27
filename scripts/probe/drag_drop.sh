#!/usr/bin/env bash
# Drag and drop of text through the interface layer, headless:
#   bar        a client's drag held over a window's icon goes to its workspace (glue/drag_hover_glue.cpp),
#              and the drop lands in that window; passing over it doesn't; the home icon; the clipboard's
#              button opens the history; a plugin's button opens its popout; a refused drag leaves nothing
#   clipboard  a drop on the history is kept; a row dragged out lands in a window
#   popout     a WASM popout (sdk/examples/wasm-hello): text into its field and its drop-text region,
#              its drag-text region out into a window
#   app        a WASM app window (packages/scratchpad): text into its text area, a selection out of it
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-dragdrop/.
#   [LAYOUT=topbar] scripts/probe/drag_drop.sh [PLUGIN.so]   with LAYOUT only the bar's part, on that bar
# Needs target/release/stillwater-core, libstillwater_wasm.so, build/tools/app-host/stillwater-app and
# the packages (scripts/probe/plugin_pkg.sh, packages/scratchpad/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
hello="$root/build/plugin-pkg/dev.stillwater.hello"
pad="$root/build/plugin-pkg/dev.stillwater.scratchpad"
app="$root/build/tools/app-host/stillwater-app"
for f in "$plugin" "$app"; do
    [ ! -f "$f" ] || grep -q STILLWATER_PREINSTALLED_PLUGINS "$f" ||
        { echo "$f ignores STILLWATER_PREINSTALLED_PLUGINS: cmake -S . -B build -DMYSHELL_DEV_OVERRIDES=ON, then build" >&2; exit 1; }
done
[ -f "$hello/shell.wasm" ] || { echo "no $hello (scripts/probe/plugin_pkg.sh)" >&2; exit 1; }
[ -f "$pad/app.wasm" ] || { echo "no $pad (packages/scratchpad/build.sh)" >&2; exit 1; }
"$root/scripts/probe/build.sh" >/dev/null
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/seed/MyShell" "$tmp/preinstalled"
cp -r "$pad" "$tmp/preinstalled/"
printf '[TopBar]\nquickPins="[\\"settings\\",\\"clipboard\\",\\"scratchpad\\"]"\n' >"$tmp/seed/MyShell/TelemetryService.conf"
if [ -n "${LAYOUT:-}" ]; then
    mkdir -p "$tmp/seed/stillwater"; echo "$(id -u) $LAYOUT compact" >"$tmp/seed/stillwater/shell_layout.conf"
fi
cat >"$tmp/drive.sh" <<EOS
#!/bin/bash
export LAYOUT="${LAYOUT:-}"; T=$tmp; M="\$MSC_BIN"; P=$root/build/probe/dnd_probe; HELLO="$hello"
EOS
cat >>"$tmp/drive.sh" <<'EOS'
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: got '$2', want '$3'"; fi; }
has() { if grep -qF -- "$3" "$2"; then pass "$1"; else fail "$1: no '$3' in $(basename "$2")"; fi; }
at() { "$M" msg pointer "$1" "$2" $3 >/dev/null; sleep "${4:-0.15}"; }
rect() { "$M" msg plugin skiabar target "$1"; }
popy() { local y; at $(mid $K); at $(mid $K) press; at $(mid $K) release 0.8; y=$("$M" msg plugin pkg popout | grep -oE 'at -?[0-9.]+,-?[0-9]+' | cut -d, -f2); at $(mid $K) press; at $(mid $K) release 0.8; echo "$y"; }
mid() { rect "$1" | awk '{print int($1+$3/2), int($2+$4/2)}'; }
active() { "$M" msg plugin windows | python3 -c 'import json,sys; print(json.load(sys.stdin)["active"])'; }
newest() { "$M" msg windows | python3 -c 'import re,sys; print(max(map(int,re.findall(r"\"id\":\s*(\d+)",sys.stdin.read()) or [0])))'; }
super() { "$M" msg key "$1" 24 >/dev/null; sleep 1; }
shot() { grim "$T/$1.png" 2>/dev/null; }
hello() { "$M" msg plugin pkg run dev.stillwater.hello/status; }
K1=0x31 K2=0x32
CLIP="$((MW - 18)) 143"   # the sidebar's clipboard pin (its shortcuts have no target rect)
CX=$((MW / 2)) CY=$((MH * 3 / 4))
mkdir -p "$HOME/.local/share/stillwater/plugins"; cp -r "$HELLO" "$HOME/.local/share/stillwater/plugins/"
sleep 8
"$M" msg plugin pkg enable dev.stillwater.hello; sleep 1
super $K1; PROBE_APP_ID=source PROBE_DRAG_TEXT="carried words" "$P" 300 >"$T/a.txt" 2>&1 & sleep 3; A=$(newest); WA=$(active)
super $K2; PROBE_APP_ID=sink "$P" 300 >"$T/b.txt" 2>&1 & sleep 3; B=$(newest); WB=$(active)
echo "windows $A on $WA, $B on $WB; icons $(rect win:$A) / $(rect win:$B)"
super $K1
echo "--- the bar"
at $CX $CY; at $CX $CY press; at $((CX + 30)) $((CY - 20))
at $(mid win:$B) "" 0.2; at $CX $CY "" 0.8; check "passing over an icon changes nothing" "$(active)" "$WA"
at $(mid win:$B) "" 0.8; check "held over a window's icon: its workspace" "$(active)" "$WB"
at $CX $CY "" 0.3; shot over; at $CX $CY release 0.6; has "dropped in that window" "$T/b.txt" "drop carried words"
super $K1; at $CX $CY; at $CX $CY press; at $((CX + 30)) $CY
at $(mid home) "" 0.8; check "held over home" "$(active)" 0; at $CX $CY release 0.5
super $K1; at $(mid win:$B) "" 0.8; check "no drag: the pointer alone does nothing" "$(active)" "$WA"
at $CX $CY; at $CX $CY press; at $((CX + 30)) $CY; at $(mid win:$B) "" 0.1; at $(mid win:$B) release 0.9
check "let go on the icon: nothing later" "$(active)" "$WA"
# drag X Y [X Y HOLD]...: press at the first, through the rest, let go at the last
drag() { at $1 $2; at $1 $2 press; at $(($1 - 12)) $(($2 + 9)); at $(($1 - 25)) $(($2 + 14)); shift 2
    while [ $# -ge 3 ]; do at $1 $2 "" $3; X=$1 Y=$2; shift 3; done; at $((X - 3)) $((Y + 2)) "" 0.3; [ -n "${SHOT:-}" ] && shot "$SHOT"; at $((X - 3)) $((Y + 2)) release 0.8; }
drops() { grep -cF "drop $1" "$T/a.txt"; }
if [ -n "${LAYOUT:-}" ]; then
    n=$(grep -c "source cancelled" "$T/a.txt")
    at $CX $CY; at $CX $CY press; at $((CX + 30)) $CY; at $(mid quick:1) "" 1.4; shot clipboard; at 400 4 "" 0.2; at 400 4 release
    at $CX $CY; at $CX $CY press; at $((CX + 30)) $CY; at $(mid status:ext:dev.stillwater.hello/hello) "" 1.4; shot popout; at 400 4 "" 0.2; at 400 4 release
    check "refused drags end" "$(grep -c "source cancelled" "$T/a.txt")" $((n + 2))
    "$M" msg plugin reload >/dev/null; sleep 4
    at $CX $CY; at $CX $CY press; at $((CX + 30)) $CY; at $(mid win:$B) "" 0.8; check "after a reload" "$(active)" "$WB"; at $CX $CY release
    touch "$T/finished"; exit
fi
echo "--- the clipboard"
FX=$((MW / 4)) FY=$((MH * 3 / 4))         # in window A, clear of the popouts
PX=$((MW - 59))                            # the popouts' right edge, beside the sidebar
SHOT=clip-drop drag $FX $FY $CLIP 1.4 $((PX - 190)) 330 0.4; shot clipboard
n=$(drops "carried words")
SHOT=clip-drag drag $((PX - 240)) 175 $FX $FY 0.4; check "a row of the history into a window" "$(drops "carried words")" $((n + 1))
shot clip-after
SHOT=clip-own drag $((PX - 240)) 175 $((PX - 190)) 400 0.4
at $((PX - 24)) 30; at $((PX - 24)) 30 press; at $((PX - 24)) 30 release 0.8   # closed
echo "--- the popout"
K=status:ext:dev.stillwater.hello/hello
PY=$(popy)                                 # its top: it opens beside its icon, wherever that is
SHOT=zone drag $FX $FY $(mid $K) 1.4 $((PX - 160)) $((PY + 65)) 0.4
has "dropped on its drop-text region" <(hello) 'note="carried words"'
shot popout
SHOT=greeting drag $((PX - 250)) $((PY + 30)) $FX $FY 0.4; check "its drag-text region into a window" "$(drops "Hello!")" 1
SHOT=field drag $((PX - 250)) $((PY + 30)) $((PX - 160)) $((PY + 140)) 0.4; hello
has "dropped in its field" <(hello) 'Hello!'
has "  beside what was there" <(hello) 'carried words'
at $FX $FY; at $FX $FY press; at $FX $FY release 0.8
echo "--- the app"
"$M" msg plugin skiabar shortcut ext:dev.stillwater.scratchpad/scratchpad >/dev/null; sleep 6
read -r x y w h < <("$M" msg plugin pip | awk '/sw.dev.stillwater.scratchpad/ { print $5, $6, $7, $8 }'); echo "scratchpad at $x $y $w $h"; shot app
AX=$((x + w / 2)) AY=$((y + h / 2))
SHOT=app-drop drag $FX $FY $AX $AY 0.4; sleep 1; shot app-after
n=$(drops "carried words")
# What came in is selected: a press on it drags it out, so what lands in the window is what the text area had.
TX=$((x + 12)) TY=$((y + 62))              # its first line; "carried words" is some 85 px long
SHOT=app-drag drag $((TX + 40)) $TY $FX $FY 0.6; check "dropped in its text area, and its selection into a window" "$(drops "carried words")" $((n + 1))
tk() { "$M" msg testkey "$1" >/dev/null; sleep 0.15; }
at $((TX + 300)) $TY; at $((TX + 300)) $TY press; at $((TX + 300)) $TY release 0.6   # the caret at the end
tk 57; tk 30; tk 48; tk 46                 # " abc"
for a in press release press release; do "$M" msg pointer $((TX + 100)) $TY $a >/dev/null; sleep 0.05; done; sleep 0.8; shot app-word
SHOT=app-move drag $((TX + 100)) $TY $((TX + 4)) $TY 0.5; sleep 1; shot app-moved
out() { "$M" msg testkey 29 press >/dev/null; tk 30; "$M" msg testkey 29 release >/dev/null; sleep 0.3; drag $((TX + 40)) $TY $FX $FY 0.6; drops "abccarried words"; }   # all of it, into the window
check "a selection moved within its area" "$(out)" 1
# Saved: the app gone and started again has it. (What is on the disk is encrypted: STILLWATER_STORAGE_DIR holds the key here.)
"$M" msg plugin pkg disable dev.stillwater.scratchpad >/dev/null; sleep 1.5; "$M" msg plugin pip | grep -q sw.dev.stillwater.scratchpad && echo "FAIL the app is still there"
"$M" msg plugin pkg enable dev.stillwater.scratchpad >/dev/null; sleep 1; "$M" msg plugin skiabar shortcut ext:dev.stillwater.scratchpad/scratchpad >/dev/null; sleep 5
at $((TX + 300)) $TY; at $((TX + 300)) $TY press; at $((TX + 300)) $TY release 0.6; shot app-again
check "and it is there when the app starts again" "$(out)" 2
touch "$T/finished"
EOS
chmod +x "$tmp/drive.sh"
export MW="${MW:-1280}" MH="${MH:-800}"
STILLWATER_STORAGE_DIR="$tmp/app-storage" STILLWATER_PREINSTALLED_PLUGINS="$tmp/preinstalled" STILLWATER_APP_BIN="$app" \
    "$root/scripts/headless-shell.sh" -n dragdrop -t "${SECONDS_RUN:-140}" -s true -C "$tmp/seed" -p "$plugin" -- "$tmp/drive.sh >$tmp/out.txt 2>&1" >"$tmp/log" 2>&1 || true
cp "$tmp"/*.txt "$tmp"/*.png /tmp/msc-dragdrop/ 2>/dev/null || true
cat "$tmp/out.txt"
[ -e "$tmp/finished" ] || echo "FAIL the script didn't finish (see /tmp/msc-dragdrop/core.log)"
grep -E "panicked|protocol error" /tmp/msc-dragdrop/core.log && echo "FAIL core.log" || true
