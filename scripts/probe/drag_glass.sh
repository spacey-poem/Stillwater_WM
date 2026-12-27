#!/bin/bash
# What a dragged window looks like frame by frame (the core records every frame: MYSHELL_CORE_HEADLESS_RECORD), headless
# on 1280x800 over a wallpaper of bars: no flash as it is picked up or dropped, and its glass goes from one blur to the
# other evenly, also when it is dropped or picked up again before the other has come. Sessions side by side (~25 s):
#   opaque, glass       a plain window, one with glass, the interface in the core
#   sopaque, sglass     the same with the interface in a process of its own (needs build/split)
# Frames and tables are left in /tmp/msc-dg-<part>/rec/<case>/.
#   [ONLY="glass sglass"] scripts/probe/drag_glass.sh [<interface .so>]
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    outs="$(mktemp -d)"; trap 'rm -rf "$outs"' EXIT
    mkdir -p "$outs/bin" "$outs/conf/MyShell"
    printf '#!/bin/sh\n' >"$outs/bin/stillwater-wallpaper-viewer"; chmod +x "$outs/bin/stillwater-wallpaper-viewer"
    python3 -I - "$outs/wall.png" <<'P'
import sys
from PIL import Image, ImageDraw
im = Image.new("RGB", (1280, 800), (40, 70, 110)); d = ImageDraw.Draw(im)
for x in range(0, 1280, 160): d.rectangle((x, 0, x + 79, 799), fill=(200, 170, 120))
im.save(sys.argv[1])
P
    printf '[WindowRules]\njson="[{\\"appId\\":\\"dgglass\\",\\"blur\\":true,\\"opacity\\":80}]"\n' >"$outs/conf/MyShell/TelemetryService.conf"
    one() {
        rm -rf "/tmp/msc-dg-$1"; mkdir -p "/tmp/dg-$1"
        local split=; case $1 in s*) split=1 ;; esac
        PATH="$outs/bin:$PATH" PART=$1 WALL="$outs/wall.png" ${split:+env SPLIT=1} env MYSHELL_CORE_HEADLESS=1280x800 MYSHELL_CORE_HEADLESS_RECORD="/tmp/dg-$1" \
            "$here/scripts/headless-shell.sh" -n "dg-$1" -t 40 -s true -C "$outs/conf" -p "$so" -- "$(realpath "$0")" >/dev/null 2>&1
        rm -rf "/tmp/msc-dg-$1/rec"; mv "/tmp/dg-$1" "/tmp/msc-dg-$1/rec"
        grep -qx finished "/tmp/msc-dg-$1/extra.log" || echo "FAIL the run was cut off: /tmp/msc-dg-$1/extra.log"
        python3 -I "$here/scripts/probe/drag_glass.py" "/tmp/msc-dg-$1/rec"
    }
    parts="${ONLY:-opaque glass sopaque sglass}"
    for p in $parts; do (one "$p") >"$outs/$p.txt" 2>&1 & done; wait
    for p in $parts; do sed "s/^/[$p] /" "$outs/$p.txt"; done
    ! grep -q '^FAIL' "$outs"/*.txt; exit
fi
M="$MSC_BIN"; T="$XDG_RUNTIME_DIR"; R="$MYSHELL_CORE_HEADLESS_RECORD"
at() { "$M" msg pointer "$1" "$2" ${3:-} >/dev/null; sleep "${4:-0.03}"; }
rec() { mkdir -p "$R/$1"; touch "$R/on"; sleep 0.05; }
cut() { rm -f "$R/on"; sleep 0.1; mv "$R"/*.rgb "$R/$1/"; }
python3 -I - "$T" "$WALL" <<'P'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1] + "/myshell-wm.sock")
s.sendall(b"HELLO test 1\nSET_WALLPAPER " + sys.argv[2].encode() + b"\n"); time.sleep(0.5)
P
case $PART in *glass) app=dgglass; col=c0303840 ;; *) app=dgplain; col=ff303840 ;; esac
for i in 1 2; do PROBE_MOVE=1 PROBE_APP_ID=$app PROBE_COLOR=$col "$here/build/probe/key_probe" 60 >/dev/null 2>&1 & sleep 0.8; done
sleep 1
drag() { at 330 330; at 330 330 press 0.05; for i in 1 2 3 4; do at $((330 + i * 6)) $((330 + i * 6)) "" 0.012; done; }
drop() { at 354 354 release 0.02; }
grim "$T/start.png"
# held until all is over, then dropped; dropped at once; picked up again as it lands
rec held; drag; sleep 1.1; touch "$R/held/drop"; date +%s%N >"$R/held/t"; drop; sleep 1.5; cut held
rec quick; drag; sleep 0.07; drop; sleep 1.5; cut quick
rec again; drag; sleep 0.4; drop; sleep 0.12; drag; sleep 1; drop; sleep 1.5; cut again
echo finished
"$M" msg quit >/dev/null
