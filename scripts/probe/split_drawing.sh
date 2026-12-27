#!/bin/bash
# What the interface draws in a process of its own against the same drawn in the core (docs/split-plan.md stage 3):
# two sessions side by side, the same scenes, their pictures compared; and how long the process takes for a frame.
# (about a minute; the pictures: /tmp/msc-drawing-{plain,split}/<scene>.png, where they differ in /tmp/msc-drawing-split/diff-<scene>.png)
#   scripts/probe/split_drawing.sh [<interface .so>]
here="$(cd "$(dirname "$0")/../.." && pwd)"
SCENES="bar launcher palette control clock notify widgets shotmenu bar2"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    one() { MYSHELL_CORE_HEADLESS=1920x1200 "$here/scripts/headless-shell.sh" -n "drawing-$1" -t 60 -s true -p "$so" -- "$(realpath "$0")" >/dev/null 2>&1; }
    # (each session makes a random wallpaper for itself: here both keep the built-in one)
    quiet="$(mktemp -d)"; printf '#!/bin/sh\n' >"$quiet/stillwater-wallpaper-viewer"; chmod +x "$quiet/stillwater-wallpaper-viewer"
    export PATH="$quiet:$PATH"
    (unset SPLIT; one plain) & (SPLIT=1 one split) & wait
    bad=0
    for m in plain split; do grep -qx finished /tmp/msc-drawing-$m/extra.log || { echo "FAIL the $m run was cut off"; bad=1; }; done
    python3 -I - $SCENES <<'P' || bad=1
import sys
from PIL import Image, ImageChops
bad = False
seen = {}
for s in sys.argv[1:]:
    try: a, b = (Image.open(f"/tmp/msc-drawing-{m}/{s}.png").convert("RGB") for m in ("plain", "split"))
    except OSError as e: print("FAIL", s, e); bad = True; continue
    d = ImageChops.difference(a, b)
    r, g, bl = d.split()
    m = ImageChops.lighter(ImageChops.lighter(r, g), bl)
    h = m.histogram(); some, much = sum(h[1:]), sum(h[13:])
    m.point(lambda v: min(255, v * 8)).save(f"/tmp/msc-drawing-split/diff-{s}.png")
    box = m.point(lambda v: 255 if v > 12 else 0).getbbox()
    if s in ("launcher", "palette") and "bar" in seen and a.tobytes() == seen["bar"]: print(f"FAIL {s}: it didn't open"); bad = True
    seen[s] = a.tobytes()
    ok = much < 400
    bad |= not ok
    print("PASS" if ok else "FAIL", f"{s}: {some} px differ, {much} by more than 12", box or "")
sys.exit(bad)
P
    line=$(grep '^interface:' /tmp/msc-drawing-split/extra.log | tail -1); echo "INFO ${line#*packets * }"
    exit $bad
fi
M="$MSC_BIN"; T="$XDG_RUNTIME_DIR"
key() { "$M" msg realkey "$@" >/dev/null; sleep 0.03; }
combo() { local k=$1 m; shift; for m; do key $m press; done; key $k; for m; do key $m release; done; }
click() {
    set -- $("$M" msg plugin skiabar target "$1" | grep -oE -- '-?[0-9.]+' | head -4)
    local x y; x=$(awk "BEGIN {print int($1 + $3 / 2)}") y=$(awk "BEGIN {print int($2 + $4 / 2)}")
    for how in "" press release; do "$M" msg pointer $x $y $how >/dev/null; sleep 0.1; done; "$M" msg pointer 900 700 >/dev/null
}
shot() { sleep "${2:-1.2}"; grim "$T/$1.png"; }
PROBE_COLOR=ff305080 "$here/build/probe/key_probe" 60 >/dev/null 2>&1 &
sleep 1
"$M" msg pointer 900 700 >/dev/null
shot bar
combo 15 125; shot launcher; key 1; key 1; sleep 0.4
"$M" msg key 0xffeb 0 >/dev/null; "$M" msg key 0xffeb 0 release >/dev/null; shot palette; key 1; key 1; sleep 0.4
click square; shot control; key 1; sleep 0.5
click clock; shot clock; key 1; sleep 0.5
"$M" msg plugin notify toggle >/dev/null; shot notify; key 1; sleep 0.5
"$M" msg plugin skiabar widgets >/dev/null; shot widgets; key 1; sleep 0.5
combo 99 42; shot shotmenu; key 1; sleep 0.5
shot bar2 0.8
"$M" msg plugin status
echo finished
"$M" msg quit >/dev/null
