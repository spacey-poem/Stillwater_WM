#!/bin/bash
# A window in full screen covers its monitor (crates/compositor/src/render/cover.rs, docs/frames-plan.md stage 2), headless,
# four sessions side by side:
#   cut, plain  the same scenes with the cut and with everything drawn (STILLWATER_NO_COVER=1), their pictures compared:
#               the game, a notification, the volume card, the power menu and a dialog over it, the overview, the desktop after it
#   rest        what the counts say (msg stats), nothing over a game at rest, the interface and the windows under it quiet,
#               a 4:3 game on black with the pointer where it is seen, a see-through one over black
#   out         two monitors: the one the game asks for, tiled and floating, and back out of full screen
# About a minute. PASS/FAIL lines; pictures and logs in /tmp/msc-fs-{cut,plain,rest,out}/.
#   [ONLY="pictures rest out"] [SPLIT=1] scripts/probe/full_screen.sh [<interface .so>]
here="$(cd "$(dirname "$0")/../.." && pwd)"
SCENES="game notify osd power card game2 overview desktop"
if [ -z "${MSC_BIN:-}" ]; then
    so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    [ -x "$here/build/probe/cover_probe" ] || "$here/scripts/probe/build.sh" >/dev/null
    only="${ONLY:-pictures rest out}"
    one() { PART=$1 MYSHELL_CORE_HEADLESS=1280x800 "$here/scripts/headless-shell.sh" -n "fs-$1" -t 70 -s true -p "$so" -- "$(realpath "$0")" >/dev/null 2>&1; }
    quiet="$(mktemp -d)"; printf '#!/bin/sh\n' >"$quiet/stillwater-wallpaper-viewer"; chmod +x "$quiet/stillwater-wallpaper-viewer"
    export PATH="$quiet:$PATH"
    runs=()
    case "$only" in *pictures*) one cut & STILLWATER_NO_COVER=1 one plain & runs+=(cut plain) ;; esac
    case "$only" in *rest*) one rest & runs+=(rest) ;; esac
    case "$only" in *out*) one out & runs+=(out) ;; esac
    wait
    bad=0
    for r in "${runs[@]}"; do
        grep -E '^(PASS|FAIL|INFO)' /tmp/msc-fs-$r/extra.log
        grep -q '^FAIL' /tmp/msc-fs-$r/extra.log && bad=1
        grep -qx finished /tmp/msc-fs-$r/extra.log || { echo "FAIL the $r run was cut off"; bad=1; }
        grep -E "panicked at crates|protocol error" /tmp/msc-fs-$r/core.log && { echo "FAIL $r: core.log"; bad=1; }
    done
    case "$only" in *pictures*) python3 -I - $SCENES <<'P' || bad=1 ;; esac
import sys
from PIL import Image, ImageChops
bad = False
game = Image.open("/tmp/msc-fs-cut/game.png").convert("RGB").tobytes()
for s in sys.argv[1:]:
    try: a, b = (Image.open(f"/tmp/msc-fs-{m}/{s}.png").convert("RGB") for m in ("cut", "plain"))
    except OSError as e: print("FAIL", s, e); bad = True; continue
    r, g, bl = ImageChops.difference(a, b).split()
    m = ImageChops.lighter(ImageChops.lighter(r, g), bl)
    much = sum(m.histogram()[13:])
    m.point(lambda v: min(255, v * 8)).save(f"/tmp/msc-fs-cut/diff-{s}.png")
    ok = much < 300
    if (a.tobytes() == game) != (s in ("game", "game2")): print(f"FAIL {s}: not the scene it is meant to be"); bad = True
    bad |= not ok
    print("PASS" if ok else "FAIL", f"{s}: {much} px differ from the whole desktop drawn", m.point(lambda v: 255 if v > 12 else 0).getbbox() or "")
sys.exit(bad)
P
    exit $bad
fi
M="$MSC_BIN"; T="$XDG_RUNTIME_DIR"; C="$here/build/probe/cover_probe"
ok() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1 (${3:-$2})"; fi; }
key() { "$M" msg realkey "$@" >/dev/null; sleep 0.03; }
combo() { local k=$1 m; shift; for m; do key $m press; done; key $k; for m; do key $m release; done; }
at() { "$M" msg pointer "$1" "$2" >/dev/null; sleep 0.15; }
shot() { sleep "${2:-1.2}"; grim ${3:+-o "$3"} "$T/$1.png"; }
px() { python3 -I -c 'import sys; from PIL import Image; print(*Image.open(sys.argv[1]).convert("RGB").getpixel((int(sys.argv[2]), int(sys.argv[3]))))' "$T/$1.png" "$2" "$3"; }
stat() { "$M" msg stats $2 | python3 -c 'import json,sys; d=json.load(sys.stdin); print(int(d.get("stats", d)[sys.argv[1]]))' "$1"; }
notify() { gdbus call --session -d org.freedesktop.Notifications -o /org/freedesktop/Notifications -m org.freedesktop.Notifications.Notify probe 0 "" "$1" "Something short." '[]' '{}' "$2" >/dev/null; }
at 640 420
case "$PART" in
cut | plain)
    "$C" 60 >/dev/null 2>&1 & game=$!
    shot game 2.5
    notify "Over the game" 4000; shot notify 1.5; sleep 3.5
    "$M" msg plugin osd volume 40 >/dev/null; shot osd 0.9; sleep 2
    "$M" msg plugin session menu >/dev/null; shot power 1.5; key 1 press; key 1 release; sleep 0.8
    "$M" msg plugin overlay test >/dev/null; shot card 1.5; "$M" msg plugin overlay close >/dev/null; sleep 0.8; at 640 420
    shot game2
    "$M" msg plugin overview open >/dev/null; shot overview 1.8; "$M" msg plugin overview close >/dev/null; sleep 1
    kill $game; at 640 420; shot desktop 2
    ;;
rest)
    PROBE_WINDOWED=1 PROBE_FRAMES=1 PROBE_APP_ID=under "$C" 60 >"$T/under.txt" 2>&1 &
    sleep 2.5
    ok "a window is drawn as ever" '[ $(grep ^frames "$T/under.txt" | tail -1 | cut -d" " -f2) -gt 30 ]' "$(grep ^frames "$T/under.txt" | tail -1)"
    PROBE_FRAMES=1 "$C" 60 >"$T/game.txt" 2>&1 & game=$!
    sleep 2.5; "$M" msg stats --reset >/dev/null; "$M" msg plugin status >"$T/status-a.txt"; sleep 3
    "$M" msg stats >"$T/stats.txt"; "$M" msg plugin status >"$T/status-b.txt"
    # (The core once waited for itself for ever at the first of these: Settings opened, the whole session stood still.)
    ok "asked for a surface's formats: answered" '[ $(grep -c ^formats "$T/game.txt") = 3 ]' "$(grep -c ^formats "$T/game.txt")"
    ok "the frames are counted" '[ $(stat full_screen) -gt 90 ]' "$(stat full_screen)"
    ok "nothing lies over the game" '[ $(stat drawn_over) = 0 ]' "$(stat drawn_over)"
    ok "the window under it is quiet" '[ $(grep ^frames "$T/under.txt" | tail -1 | cut -d" " -f2) -le 2 ]' "$(grep ^frames "$T/under.txt" | tail -1)"
    "$M" msg stats --reset >/dev/null; notify "Over it" 1500; sleep 1.2
    ok "a card over it is counted" '[ $(stat drawn_over) -gt 20 ]' "$(stat drawn_over)"
    # (In the core it paints only what changed: nothing may be waiting.)
    [ -z "${SPLIT:-}" ] || ok "the bar under it isn't painted" '[ $("$M" msg plugin status | sed -n "s/^canvases.*window: //p") -gt 0 ]' "$("$M" msg plugin status | grep ^canvases)"
    sleep 3; "$M" msg stats --reset >/dev/null; sleep 1
    ok "alone again after it" '[ $(stat drawn_over) = 0 ]' "$(stat drawn_over)"
    ok "why it didn't on its way there is told" '"$M" msg plugin status | grep -q "^full screen, not covering (.*: window .*: on its way"' "$("$M" msg plugin status | grep "^full screen")"
    kill $game; sleep 2.5
    ok "the window under it goes on" '[ $(grep ^frames "$T/under.txt" | tail -1 | cut -d" " -f2) -gt 30 ]' "$(grep ^frames "$T/under.txt" | tail -1)"
    ok "and is again" '[ $("$M" msg plugin status | sed -n "s/^canvases.*window: //p") = 0 ]' "$("$M" msg plugin status | grep ^canvases)"
    PROBE_SIZE=640x480 "$C" 60 >"$T/small.txt" 2>&1 & game=$!
    shot small 2.5
    ok "4:3: black beside it" '[ "$(px small 40 400) $(px small 1240 400)" = "0 0 0 0 0 0" ]' "$(px small 40 400) $(px small 1240 400)"
    ok "4:3: the picture from edge to edge" '[ "$(px small 112 2)" != "0 0 0" ] && [ "$(px small 1168 797)" != "0 0 0" ]' "$(px small 112 2) $(px small 1168 797)"
    at 640 400; at 641 400; at 640 400
    ok "4:3: the pointer where it is seen" '[ "$(grep ^ptr "$T/small.txt" | tail -1)" = "ptr 320 240" ]' "$(grep ^ptr "$T/small.txt" | tail -1)"
    at 20 400
    ok "4:3: not in the black" '[ "$(grep ^ptr "$T/small.txt" | tail -1)" = "ptr left" ]' "$(grep ^ptr "$T/small.txt" | tail -1)"
    kill $game; sleep 1
    PROBE_ALPHA=1 "$C" 60 >/dev/null 2>&1 & game=$!
    shot through 2.5
    ok "a see-through one is over black" '[ "$(px through 640 400)" = "64 0 0" ]' "$(px through 640 400)"
    kill $game
    ;;
out)
    "$M" msg output create 1600x900 1 second >/dev/null; sleep 1
    A=$("$M" msg plugin outputs | sed -n 's/^extra \([0-9]*\) second .*/\1/p')
    PROBE_OUTPUT=second "$C" 60 >"$T/out.txt" 2>&1 & game=$!
    shot second 3 second; "$M" msg plugin outputs >"$T/outputs.txt"
    ok "on the monitor it asked for" 'grep -qE "^extra $A .* windows.* [0-9]+" "$T/outputs.txt"' "$(grep ^extra "$T/outputs.txt")"
    ok "at that monitor's size" '[ "$(grep ^size "$T/out.txt" | tail -1)" = "size 1600 900" ]' "$(grep ^size "$T/out.txt" | tr "\n" " ")"
    ok "all over it" '[ "$(px second 2 2)" != "0 0 0" ] && [ "$(px second 1597 897)" != "0 0 0" ]'
    "$M" msg stats --reset >/dev/null; at 700 420; notify "On the main one" 2000; sleep 1
    ok "the main monitor isn't covered" '[ $(stat drawn_over) = 0 ]' "$(stat drawn_over)"
    kill $game; sleep 1.5
    "$C" 60 >"$T/main.txt" 2>&1 & game=$!
    sleep 2.5
    ok "asking for none: where it is" '[ "$(grep ^size "$T/main.txt" | tail -1)" = "size 1280 800" ]' "$(grep ^size "$T/main.txt" | tr "\n" " ")"
    kill $game; sleep 1.5
    # Not to be resized: floating, over all of it all the same.
    PROBE_FIXED=1 PROBE_SIZE=800x450 PROBE_OUTPUT=second "$C" 60 >/dev/null 2>&1 & game=$!
    shot float 3 second
    ok "a floating one too" '[ "$(px float 2 2)" != "0 0 0" ] && [ "$(px float 1590 890 | cut -d" " -f3)" -gt 200 ]' "$(px float 2 2) $(px float 1590 890)"
    kill $game; sleep 1.5
    PROBE_OUTPUT=second PROBE_THEN=headless "$C" 60 >"$T/then.txt" 2>&1 & game=$!
    sleep 6.5
    ok "then on the main one" '[ "$(grep ^size "$T/then.txt" | tail -2 | tr "\n" " ")" = "size 1600 900 size 1280 800 " ]' "$(grep ^size "$T/then.txt" | tr "\n" " ")"
    "$M" msg plugin windows >"$T/then-windows.txt"; "$M" msg plugin outputs >>"$T/then-windows.txt"; "$M" msg plugin overview >>"$T/then-windows.txt"; "$M" msg windows >>"$T/then-windows.txt"
    shot then 0.3 headless; ok "and in view there" '[ "$(px then 1270 790 | cut -d" " -f3)" -gt 200 ]' "$(px then 1270 790)"
    kill $game
    ;;
esac
echo finished
"$M" msg quit >/dev/null
