#!/bin/bash
# Test scenarios run inside a headless session, results in the run folder
# ($XDG_RUNTIME_DIR, /tmp/msc-NAME):
#   scripts/headless-shell.sh -n NAME -t SECS -- "$PWD/scripts/probe/scenario.sh CASE"
# Cases:
#   tiles   three kittys (as many per workspace as fit it), then a reload:
#           tiles.txt (before / after), shots
#   ws      workspaces grow from the desktop and the emptied one goes: ws.txt
#   drag    the left kitty's titlebar dragged onto the right one: swap
#   split   the split resize handles: the line between two tiles, a 2x2's cross and
#           one piece of its middle line: split.txt, split-*.png (needs a
#           screen a 2x2 fits: MYSHELL_CORE_HEADLESS=1920x1200)
#   zoom    the third kitty dragged to the top edge and dropped on workspace 1
#   overview  the plugin's overview: toggled, stepped, shut, clicked into:
#           overview.txt, overview-events.txt, open.png, up.png, ...
#   ovinput the overview's wheel, touchpad scroll and swipes: ovinput.txt
#   ovmodes the overview in each bar layout (islands, side bar, top bar,
#           bottom bar) over three window_probes (build.sh first) and a
#           numbered workspace, with the Skia bar: the strip's axis and pivot,
#           the cross-axis arrows picking windows (ring), Return going to the
#           pick, a touchpad scroll along the strip, and a blur trace of the
#           open view (the bar's glass): ovmodes.txt, <layout>-*.png,
#           <layout>-blur.json
#   subpixel  motion between pixels at scale 1.25 (build.sh first): the
#           overview open and scrolled part way, a workspace step and the
#           overview caught mid-way, the round trip back matching the start
#           pixel for pixel: subpixel.txt, rest/step-mid/zooming/open/
#           scrolled/closing/back.png
#   popblur the start panel (glass) open over a patterned window_probe (build.sh
#           first) while the overview opens and closes, twice: frames of each
#           transition, blur traces, rest vs back: popblur.txt, pb-*.png,
#           pb-trace-*.json. POPBLUR_EMPTY=1 starts on the empty workspace
#           (the desktop picture under the panel)
#   idle    nothing moving: what composes a frame anyway. One window_probe
#           and the Skia bar (bottom bar), still on the desktop, with the start
#           panel open, in the open overview, then the pointer wiggled. Each
#           phase: frame stats (drawn vs idle composes), client commits and
#           a blur trace (compose, scene::build, scene cache): idle.txt,
#           idle-<phase>.json
#   slot    in the overview, a window of workspace 1 carried into the gap
#           under it: the strip parts into a slot with the new workspace's
#           symbolic (gradient backdrop behind), the drop lands it there:
#           slot.txt, slot-opening.png, slot-open.png, slot-dropped.png
#   popout  the clock island clicked open and closed (calendar hero): frames
#   lock    LOCK over the socket (swaylock): lock.txt + locked.png
#   power   wlopm off/on: power.txt
#   keys    Super tapped twice (launcher), a window minimized: keys.txt
#   minimize  the right kitty minimized and restored over the socket:
#           frames of each flight (min-*.png, restore-*.png)
#   switcher  Alt+Tab over three kittys (two workspaces): a tap goes to the
#           last used one and back, Tab Tab walks on, Escape returns,
#           Alt+Shift+Tab goes backwards; the focused id after each and the
#           EVENT:SWITCHER lines: switcher.txt, switching.png
#   fsswipe  3-finger swipes over a fullscreen kitty: up and sideways do
#           nothing (no overview, no workspace), down leaves fullscreen;
#           fullscreen/active after each: fsswipe.txt, fs-*.png
#   protocols  window_probe (build.sh first): its app menu reported, Alt+2
#           picked, Alt+4 (past the 3 choices) and plain 2 not, Escape
#           dismisses: protocols.txt
#   adaptive  adaptive brightness on a fake backlight (run with
#           MYSHELL_BACKLIGHT_DIR and MYSHELL_BACKLIGHT_STATE_OVERRIDE set,
#           brightness 400/1000): a dark kitty boosts it to 500 with the
#           light UI shrouded, kitty not (base.png before): adaptive.txt,
#           boosted.png. (The shell sets its own SET_UI_DARK: a dark UI is
#           checked with sock.py before the shell is up.)
#   pip     a kitty and a window_probe as "myshell-pip": the probe out of the
#           tiling, bottom-right over the kitty, gone in the overview: pip.txt
#   ssd     a Qt window (asks for server-side decorations) beside a kitty:
#           the frame, then a click on its close button: ssd.txt, ssd.png
#   window  CAPTURE_WINDOW of a white-over-black window_probe: window.txt (run with
#           MYSHELL_CORE_CAPTURE_ALLOW=<python3's real path>: listed programs only)
#   capture capture_probe as the monitor (run with MYSHELL_SHELL_EXE set to
#           it): a grim screenshot, a 3 s wf-recorder session, then grim
#           blanked: capture.txt, a stranger's view (not advertised), gray.png
#   users   instant user switch (run with MYSHELL_TEST_USER_SWITCH=1): a
#           kitty of ours, one of fake uid 2000 (parked), SWITCH_USER uid:2000
#           and back; the clipboard, captures and window lists along the
#           way: users.txt, ours.png, theirs.png, back.png, gray.png
#   switch  the real switch through myshell-lock and a fake helper (run with
#           MYSHELL_TEST_USER_SWITCH=1, MYSHELL_USER_SWITCH_SOCKET=RUN/helper.sock,
#           MYSHELL_LOCK_BIN=build/lock/myshell-lock): SWITCH_USER bob, a
#           wrong password, the right one, bob's kitty on his own socket, then
#           back with our lock PIN: switch.txt, helper.log, prompt.png,
#           wrong.png, theirs.png, pin.png, back.png
set -u
R="$XDG_RUNTIME_DIR"
M="$MSC_BIN"
here="$(cd "$(dirname "$0")" && pwd)"
sock() { python3 "$here/sock.py" "$@"; }
# No kitty: key_probe (build.sh first), a press anywhere on it its title bar.
command -v kitty >/dev/null || kitty() { PROBE_MOVE=1 exec "$here/../../build/probe/key_probe" 120; }
kitties() { for _ in $(seq "$1"); do kitty >/dev/null 2>&1 & sleep 2; done; sleep 1; }
shots() { local tag=$1 n=$2 gap=$3; for i in $(seq 0 $((n - 1))); do grim "$R/$tag-$i.png"; sleep "$gap"; done; }
plugin_so="$(dirname "$here")/../build/stillwater/libstillwater-interface.so"

case "${1:-}" in
tiles)
    kitties 3
    $M msg plugin tiles > "$R/tiles.txt"; grim "$R/three.png"
    touch "$plugin_so"; sleep 2
    { echo "-- after reload"; $M msg plugin tiles; $M msg plugin status | grep loaded; } >> "$R/tiles.txt"
    grim "$R/reloaded.png" ;;
ws)
    sock 0.5 GET_WINDOWS > "$R/ws.txt"
    kitty >/dev/null 2>&1 & sleep 2; sock 0.5 GET_WINDOWS >> "$R/ws.txt"
    kitty >/dev/null 2>&1 & sleep 2; sock 0.5 GET_WINDOWS >> "$R/ws.txt"
    kitty >/dev/null 2>&1 & k3=$!; sleep 2; sock 0.5 GET_WINDOWS >> "$R/ws.txt"
    kill $k3; sleep 2.5; sock 0.5 GET_WINDOWS >> "$R/ws.txt"; $M msg plugin tiles >> "$R/ws.txt" ;;
drag)
    kitties 2
    $M msg plugin tiles > "$R/drag.txt"
    $M msg pointer 300 18; sleep 0.2; $M msg pointer 300 18 press; sleep 0.1
    $M msg pointer 310 30; $M msg pointer 600 400; shots pickup 3 0.08
    for p in "800 350" "900 400"; do $M msg pointer $p; sleep 0.1; done
    sleep 0.4; grim "$R/dragging.png"
    $M msg pointer 900 400 release; shots landing 3 0.1; sleep 1; grim "$R/dropped.png"
    { echo "-- after"; $M msg plugin tiles; } >> "$R/drag.txt" ;;
split)
    # The split resize handles (roles/split_handles.cpp): two kittys, the
    # line between them dragged right; four (2x2), the cross dragged, then
    # one piece of the middle line. split.txt, split-*.png
    sock 0.5 "SET_MAX_WINDOWS_PER_WORKSPACE 4" >/dev/null
    centre() { $M msg plugin splits | awk -v k="$1" '$1==k {print int($3+$5/2), int($4+$6/2); exit}'; }
    drag() {  # from x y, to x y
        $M msg pointer "$1" "$2"; sleep 0.2
        $M msg plugin splits | head -1 >> "$R/split.txt"
        $M msg pointer "$1" "$2" press; sleep 0.1
        $M msg pointer $(( ($1 + $3) / 2 )) $(( ($2 + $4) / 2 )); sleep 0.1
        $M msg pointer "$3" "$4"; sleep 0.2
        $M msg plugin splits | head -1 >> "$R/split.txt"
        $M msg pointer "$3" "$4" release; sleep 0.5
    }
    kitties 2
    { echo "-- two"; $M msg plugin tiles; $M msg plugin splits; } > "$R/split.txt"
    grim "$R/split-two.png"
    read -r x y <<< "$(centre line)"
    drag "$x" "$y" $((x + 200)) "$y"
    { echo "-- line +200"; $M msg plugin tiles; $M msg plugin splits; } >> "$R/split.txt"
    grim "$R/split-line.png"
    kitties 2
    { echo "-- four (reset)"; $M msg plugin tiles; $M msg plugin splits; } >> "$R/split.txt"
    grim "$R/split-four.png"
    read -r x y <<< "$(centre cross)"
    drag "$x" "$y" $((x - 150)) $((y + 100))
    { echo "-- cross -150 +100"; $M msg plugin tiles; $M msg plugin splits; } >> "$R/split.txt"
    grim "$R/split-cross.png"
    read -r x y <<< "$(centre segment)"
    drag "$x" "$y" $((x + 250)) "$y"
    { echo "-- segment 0 +250"; $M msg plugin tiles; $M msg plugin splits; } >> "$R/split.txt"
    grim "$R/split-segment.png"
    kill %4 2>/dev/null; sleep 1.5
    { echo "-- three (reset)"; $M msg plugin tiles; $M msg plugin splits; } >> "$R/split.txt"
    grim "$R/split-three.png" ;;
zoom)
    kitties 3
    $M msg plugin tiles > "$R/zoom.txt"
    $M msg pointer 300 18; sleep 0.2; $M msg pointer 300 18 press; sleep 0.1
    for p in "310 30" "320 10" "330 1"; do $M msg pointer $p; sleep 0.05; done
    sleep 0.6; $M msg pointer 640 120; sleep 0.6; grim "$R/zoomed.png"
    $M msg pointer 640 120 release; sleep 1.4; grim "$R/dropped.png"
    { echo "-- after"; $M msg plugin tiles; } >> "$R/zoom.txt" ;;
overview)
    # The plugin's overview (roles/overview.cpp): TOGGLE_OVERVIEW, Up steps a
    # workspace, Escape shuts it, the core's binding toggles it, a click on a
    # window goes to it, one on a workspace goes there; the events the shell
    # gets alongside: overview.txt, open.png, up.png, ...
    kitties 3
    sleep 10  # the shell's islands up
    o() { echo "-- $1"; $M msg plugin overview; $M msg plugin tiles; }
    sock 22 > "$R/overview-events.txt" &
    sleep 0.3
    o start > "$R/overview.txt"
    sock 0.3 TOGGLE_OVERVIEW; sleep 0.9; grim "$R/open.png"; o toggled >> "$R/overview.txt"
    $M msg key 0xff52; sleep 0.9; grim "$R/up.png"; o up >> "$R/overview.txt"
    $M msg key 0xff1b; sleep 0.9; grim "$R/escaped.png"; o escape >> "$R/overview.txt"
    $M msg overview; sleep 0.9; grim "$R/binding.png"; o binding >> "$R/overview.txt"
    $M msg pointer 700 400; sleep 0.2; $M msg pointer 700 400 press; $M msg pointer 700 400 release
    sleep 0.9; grim "$R/clicked.png"; o "clicked the centre" >> "$R/overview.txt"
    sock 0.3 TOGGLE_OVERVIEW; sleep 0.9
    $M msg pointer 700 40; sleep 0.2; $M msg pointer 700 40 press; $M msg pointer 700 40 release
    sleep 0.9; grim "$R/clicked-above.png"; o "clicked above" >> "$R/overview.txt"
    # The left window of the workspace on screen picked up and dropped on the
    # right one: they trade tiles, the view stays.
    sock 0.3 TOGGLE_OVERVIEW; sleep 0.9
    $M msg pointer 460 400; sleep 0.2; $M msg pointer 460 400 press; sleep 0.1
    for p in "470 400" "550 400" "650 400" "770 400"; do $M msg pointer $p; sleep 0.1; done
    sleep 0.5; grim "$R/ov-dragging.png"
    $M msg pointer 770 400 release; sleep 1.2; grim "$R/ov-dropped.png"; o "dragged in the view" >> "$R/overview.txt"
    wait ;;
slot)
    kitties 3
    sleep 10
    sock 0.3 TOGGLE_OVERVIEW; sleep 0.9
    $M msg key 0xff52; sleep 0.9; grim "$R/slot-start.png"
    $M msg plugin tiles > "$R/slot.txt"
    $M msg pointer 480 400; sleep 0.2; $M msg pointer 480 400 press; sleep 0.1
    for p in "490 410" "520 460" "560 540" "600 600" "640 622" "640 628"; do $M msg pointer $p; sleep 0.08; done
    sleep 0.12; grim "$R/slot-opening.png"
    sleep 0.9; grim "$R/slot-open.png"
    $M msg pointer 640 640; sleep 0.3; grim "$R/slot-still.png"
    $M msg pointer 640 640 release; sleep 0.1; grim "$R/slot-landing.png"; sleep 1.2; grim "$R/slot-dropped.png"
    { echo "-- after"; $M msg plugin tiles; $M msg plugin overview; } >> "$R/slot.txt" ;;
ovmodes)
    # Screenshots through the core (MYSHELL_CORE_HEADLESS_SHOTS=DIR set for the run), else grim.
    snap() {
        if [ -n "${MYSHELL_CORE_HEADLESS_SHOTS:-}" ]; then
            touch "$MYSHELL_CORE_HEADLESS_SHOTS/shot"
            for _ in $(seq 20); do [ -e "$MYSHELL_CORE_HEADLESS_SHOTS/shot" ] || break; sleep 0.1; done; sleep 0.2
            for f in "$MYSHELL_CORE_HEADLESS_SHOTS"/*.png; do [ -e "$f" ] && cp "$f" "$R/$1.png"; break; done
        else grim "$R/$1.png" 2>/dev/null; fi
    }
    P="$here/../../build/probe/window_probe"
    "$P" 300 >/dev/null 2>&1 & sleep 1.5
    sock 0.3 "LAUNCH_PLACEMENT here" >/dev/null; "$P" 300 >/dev/null 2>&1 & sleep 1.5  # two on workspace 1
    "$P" 300 >/dev/null 2>&1 & sleep 1.5                                               # one on workspace 2
    $M msg plugin fixed move 3 >/dev/null; sleep 1   # that one onto numbered workspace 3 (its label)
    $M msg workspace 2 >/dev/null; sleep 1            # back to workspace 1 (the core counts from 1)
    $M msg plugin skiabar on >/dev/null
    st() { echo "-- $1"; $M msg plugin overview; }
    : > "$R/ovmodes.txt"
    $M msg plugin windows > "$R/ovmodes-windows.json"
    for L in islands sidebar topbar bottombar; do
        case $L in
        islands) sock 0.5 "SET_SHELL_LAYOUT sidebar" "SET_SIDEBAR_STYLE islands right" >/dev/null ;;
        sidebar) sock 0.5 "SET_SHELL_LAYOUT sidebar" "SET_SIDEBAR_STYLE bar right" >/dev/null ;;
        topbar) sock 0.5 "SET_SHELL_LAYOUT topbar" >/dev/null ;;
        bottombar) sock 0.5 "SET_SHELL_LAYOUT bottombar" >/dev/null ;;
        esac
        sleep 2
        $M msg workspace 2 >/dev/null; sleep 0.8  # each layout from workspace 1 (two windows)
        {
            echo "==== $L"
            $M msg plugin overview open >/dev/null; sleep 1.2; snap "$L-open"; st open
            if $M msg plugin overview | grep -q "strip row"; then cross=0xff54; along=0xff53; dx=120; dy=0
            else cross=0xff53; along=0xff54; dx=0; dy=120; fi
            $M msg blur-trace 1 >/dev/null; sleep 1.3; $M msg blur-trace result > "$R/$L-blur.json"
            $M msg key $cross; sleep 0.5; st "cross arrow once"
            $M msg key $cross; sleep 0.6; snap "$L-picked"; st "cross arrow twice"
            $M msg key $along; sleep 0.8; st "along arrow (pick dropped, next workspace)"
            $M msg key $along; sleep 0.8; snap "$L-numbered"; st "along arrow (the numbered one)"
            for _ in 1 2 3; do $M msg plugin overview axis -$dx -$dy >/dev/null; sleep 0.05; done
            $M msg plugin overview axis 0 0 >/dev/null; sleep 0.8; st "scrolled back along the strip"
            $M msg key $cross; sleep 0.4; picked=$($M msg plugin overview | sed -n 's/.* selected \([0-9]*\).*/\1/p')
            $M msg key 0xff0d; sleep 1.2; st "Return on the pick ($picked)"
            echo "focused: $($M msg plugin windows | python3 -c 'import json,sys; print(*[w["id"] for s in json.load(sys.stdin)["workspaces"] for w in s["windows"] if w["focused"]])')"
        } >> "$R/ovmodes.txt" 2>&1
    done ;;
subpixel)
    # Motion between pixels at a fractional scale (1.25): the overview held
    # open, the strip scrolled part way, a workspace step caught mid-way,
    # and the round trip back. Everything lands on whole pixels again, so
    # rest.png and back.png match pixel for pixel: subpixel.txt, *.png
    snap() {
        if [ -n "${MYSHELL_CORE_HEADLESS_SHOTS:-}" ]; then
            rm -f "$MYSHELL_CORE_HEADLESS_SHOTS"/*.png
            touch "$MYSHELL_CORE_HEADLESS_SHOTS/shot"
            # Taken at the next frame (mid-motion), copied once written out.
            local f="" n=-1 m
            for _ in $(seq 60); do
                f=$(ls "$MYSHELL_CORE_HEADLESS_SHOTS"/*.png 2>/dev/null | head -1)
                if [ -n "$f" ]; then m=$(stat -c %s "$f"); [ "$m" -gt 0 ] && [ "$m" = "$n" ] && break; n=$m; fi
                sleep 0.05
            done
            [ -n "$f" ] && cp "$f" "$R/$1.png"
        else grim "$R/$1.png" 2>/dev/null; fi
    }
    P="$here/../../build/probe/window_probe"
    sock 0.5 "SET_SCALE 1.25" >/dev/null; sleep 1.5
    "$P" 300 >/dev/null 2>&1 & sleep 1.5
    sock 0.3 "LAUNCH_PLACEMENT here" >/dev/null; "$P" 300 >/dev/null 2>&1 & sleep 1.5
    "$P" 300 >/dev/null 2>&1 & sleep 1.5
    $M msg workspace 1 >/dev/null; sleep 1.5
    snap warmup
    {
        $M msg plugin overview | head -1
        snap rest
        $M msg workspace 2 >/dev/null; sleep 0.12; snap step-mid; sleep 1.5
        $M msg workspace 1 >/dev/null; sleep 1.5
        $M msg plugin overview open >/dev/null; sleep 0.15; snap zooming; sleep 1.2; snap open
        for _ in 1 2; do $M msg plugin overview axis 0 37 >/dev/null; $M msg plugin overview axis 37 0 >/dev/null; sleep 0.05; done
        sleep 0.4; snap scrolled
        $M msg plugin overview axis 0 0 >/dev/null; sleep 1.2
        $M msg plugin overview | head -1
        $M msg plugin overview close >/dev/null; sleep 0.15; snap closing; sleep 1.5
        $M msg workspace 1 >/dev/null; sleep 1.5
        snap back
        $M msg plugin overview | head -1
        python3 - "$R/rest.png" "$R/back.png" <<'PY'
import sys, zlib, struct
def rows(p):
    d = open(p, 'rb').read(); i = 8; idat = b''; w = h = 0
    while i < len(d):
        n, t = struct.unpack('>I4s', d[i:i+8]); c = d[i+8:i+8+n]; i += 12 + n
        if t == b'IHDR': w, h = struct.unpack('>II', c[:8])
        elif t == b'IDAT': idat += c
    return w, h, zlib.decompress(idat)
a, b = rows(sys.argv[1]), rows(sys.argv[2])
print("rest vs back:", "identical" if a == b else "DIFFERENT (%dx%d vs %dx%d)" % (a[0], a[1], b[0], b[1]))
PY
    } > "$R/subpixel.txt" 2>&1 ;;
idle)
    # Nothing moving: the composes it runs anyway and what they cost.
    P="$here/../../build/probe/window_probe"
    PROBE_PATTERN=1 "$P" 300 >/dev/null 2>&1 & sleep 1.5
    $M msg plugin skiabar on >/dev/null
    sock 0.5 "SET_SHELL_LAYOUT bottombar" >/dev/null; sleep 3
    $M msg pointer 640 300; sleep 1
    phase() {
        local name=$1 secs=${IDLE_SECS:-6}
        $M msg stats --reset >/dev/null; $M msg commits --reset >/dev/null
        $M msg blur-trace "$secs" >/dev/null
        if [ -n "${2:-}" ]; then
            local t=0; while [ "$(echo "$t < $secs" | bc)" = 1 ]; do $M msg pointer $((600 + RANDOM % 80)) $((280 + RANDOM % 40)) >/dev/null; sleep 0.05; t=$(echo "$t + 0.05" | bc); done
        else sleep "$secs"; fi
        sleep 0.4
        $M msg blur-trace result > "$R/idle-$name.json"
        echo "== $name"
        $M msg stats
        $M msg commits
        python3 - "$R/idle-$name.json" <<'PY'
import json, sys
t = json.load(open(sys.argv[1]))
print("trace: frames", t.get("frames"), "total_ms", round(t.get("total_ms", 0), 2))
rows = {}
for g in t.get("groups", []):
    k = g["func"]
    r = rows.setdefault(k, [0, 0.0, 0.0, {}])
    r[0] += g.get("count", 0); r[1] += g.get("total_ms", 0); r[2] = max(r[2], g.get("max_ms", 0))
    for o, n in g.get("outcomes", []):
        r[3][o] = r[3].get(o, 0) + n
for k, (n, tot, mx, oc) in sorted(rows.items(), key=lambda kv: -kv[1][1])[:14]:
    print(f"  {k:<24} x{n:<5} {tot:8.2f} ms  max {mx:6.2f}  {oc}")
PY
    }
    {
        phase desktop
        # The start panel (glass), from the bar's start button.
        $M msg pointer 14 792; sleep 0.3; $M msg pointer 14 792 press; $M msg pointer 14 792 release
        $M msg pointer 640 300; sleep 1.5
        phase panel
        $M msg pointer 900 300; $M msg pointer 900 300 press; $M msg pointer 900 300 release; sleep 1
        $M msg plugin overview open >/dev/null; sleep 1.5
        phase overview
        $M msg plugin overview close >/dev/null; sleep 1.5
        phase pointer wiggle
    } > "$R/idle.txt" 2>&1 ;;
popblur)
    # A popout's glass while the overview opens and closes under it (bottom
    # bar, the start panel open): frames through each transition, the
    # rest and back views compared: popblur.txt, pb-*.png
    snap() {
        if [ -n "${MYSHELL_CORE_HEADLESS_SHOTS:-}" ]; then
            rm -f "$MYSHELL_CORE_HEADLESS_SHOTS"/*.png
            touch "$MYSHELL_CORE_HEADLESS_SHOTS/shot"
            local f="" n=-1 m
            for _ in $(seq 60); do
                f=$(ls "$MYSHELL_CORE_HEADLESS_SHOTS"/*.png 2>/dev/null | head -1)
                if [ -n "$f" ]; then m=$(stat -c %s "$f"); [ "$m" -gt 0 ] && [ "$m" = "$n" ] && break; n=$m; fi
                sleep 0.05
            done
            [ -n "$f" ] && cp "$f" "$R/pb-$1.png"
        else grim "$R/pb-$1.png" 2>/dev/null; fi
    }
    P="$here/../../build/probe/window_probe"
    # One patterned window filling the workspace (an editor under the panel).
    PROBE_PATTERN=1 "$P" 300 >/dev/null 2>&1 & sleep 1.5
    $M msg plugin skiabar on >/dev/null
    sock 0.5 "SET_SHELL_LAYOUT bottombar" >/dev/null; sleep 2
    # POPBLUR_EMPTY=1: from the empty workspace after it (the cached picture under the panel).
    [ -n "${POPBLUR_EMPTY:-}" ] && { $M msg workspace ${POPBLUR_EMPTY} >/dev/null; sleep 1.2; }
    snap warmup
    {
        # The start panel (glass), from the bar's start button.
        $M msg pointer 14 792; sleep 0.3; $M msg pointer 14 792 press; $M msg pointer 14 792 release
        $M msg pointer 640 300
        sleep 1.2; snap rest
        for c in 1 2; do
            $M msg plugin overview open >/dev/null
            for i in 1 2 3 4 5 6; do snap open$c-$i; done
            sleep 1; snap open$c; $M msg plugin overview | head -1
            $M msg plugin overview close >/dev/null
            for i in 1 2 3 4 5 6; do snap close$c-$i; done
            sleep 1.5; snap back$c; $M msg plugin overview | head -1
        done
        cp "$R/pb-back2.png" "$R/pb-back.png"
        # What the glass reads through a transition and at rest (blur traces).
        $M msg blur-trace 1.2 >/dev/null; $M msg plugin overview open >/dev/null; sleep 1.4; $M msg blur-trace result > "$R/pb-trace-open.json"
        $M msg blur-trace 1.2 >/dev/null; $M msg plugin overview close >/dev/null; sleep 1.4; $M msg blur-trace result > "$R/pb-trace-close.json"
        $M msg blur-trace 0.5 >/dev/null; sleep 0.8; $M msg blur-trace result > "$R/pb-trace-rest.json"
        python3 - "$R/pb-rest.png" "$R/pb-back.png" <<'PY'
import sys, zlib, struct
def rows(p):
    d = open(p, 'rb').read(); i = 8; idat = b''
    while i < len(d):
        n, t = struct.unpack('>I4s', d[i:i+8]); c = d[i+8:i+8+n]; i += 12 + n
        if t == b'IDAT': idat += c
    return zlib.decompress(idat)
print("rest vs back:", "identical" if rows(sys.argv[1]) == rows(sys.argv[2]) else "DIFFERENT")
PY
    } > "$R/popblur.txt" 2>&1 ;;
ovinput)
    # The overview's wheel, touchpad and swipe: a notch back and forward, the
    # fingers scrolling a workspace on and lifting, a 3-finger swipe open
    # and back shut: ovinput.txt, swiped.png
    kitties 3
    o() { echo "-- $1"; $M msg plugin overview; }
    o start > "$R/ovinput.txt"
    sock 0.3 TOGGLE_OVERVIEW; sleep 0.9; o open >> "$R/ovinput.txt"
    $M msg axis -15 -120; sleep 0.8; o "wheel back" >> "$R/ovinput.txt"
    $M msg axis 15 120; sleep 0.8; o "wheel on" >> "$R/ovinput.txt"
    for _ in 1 2 3 4 5 6; do $M msg axis -60 0 finger; sleep 0.03; done
    $M msg axis 0 0 finger; sleep 0.9; o "fingers back, lifted" >> "$R/ovinput.txt"
    $M msg key 0xff1b; sleep 0.9; o shut >> "$R/ovinput.txt"
    $M msg swipe 300 0; sleep 0.9; grim "$R/swiped.png"; o "swiped open" >> "$R/ovinput.txt"
    $M msg swipe -300 0; sleep 0.9; o "swiped shut" >> "$R/ovinput.txt" ;;
popout)
    sleep 2
    $M msg pointer 1259 20; sleep 0.3; $M msg pointer 1259 20 press; $M msg pointer 1259 20 release
    shots open 6 0.08; sleep 1.5; grim "$R/opened.png"
    $M msg pointer 1259 20 press; $M msg pointer 1259 20 release
    shots close 5 0.08; sleep 1.5; grim "$R/closed.png" ;;
switch)
    typekeys() { for k in "$@"; do $M msg testkey "$k" >/dev/null; sleep 0.05; done; }
    python3 "$here/fake_helper.py" "$R" & sleep 0.5
    kitties 1
    # Our PIN, kept by the (fake) helper: the plugin asks it, the lock checks with it.
    # Before the switch: off screen we get no answers.
    { echo "-- our PIN"; sock 1 "SET_LOCK_PIN 1234 nope"; sock 1 "SET_LOCK_PIN 1234 secret"; sock 0.5 GET_LOCK_PIN; } > "$R/switch.txt" 2>&1
    sock 1 "SWITCH_USER bob" >> "$R/switch.txt"; sleep 1.5; grim "$R/prompt.png"
    typekeys 30 48 46 28; sleep 0.3; grim "$R/wrong.png"; sleep 2      # abc Enter
    typekeys 31 18 46 19 18 20 28; sleep 1.5                           # secret Enter
    MYSHELL_TEST_UID=2000 WAYLAND_DISPLAY="$R/bob-wl" kitty >/dev/null 2>&1 & sleep 3
    grim "$R/waiting.png"; sleep 12                                    # no desktop of his: the 15 s hold
    MYSHELL_TEST_UID=2000 grim "$R/theirs.png"
    { echo "-- bob on screen"; MYSHELL_TEST_UID=2000 MYSHELL_WM_SOCKET="$R/bob-wm.sock" python3 "$here/sock.py" 0.5 GET_WINDOWS LIST_USERS; } >> "$R/switch.txt"
    MYSHELL_TEST_UID=2000 MYSHELL_WM_SOCKET="$R/bob-wm.sock" python3 "$here/sock.py" 1 "SWITCH_USER $(id -un)" >> "$R/switch.txt"
    sleep 1; MYSHELL_TEST_UID=2000 grim "$R/pin.png"
    typekeys 2 3 4 5; sleep 2                                          # the PIN: no Enter
    { echo "-- ours back"; sock 0.5 GET_WINDOWS GET_LOCK_PIN; } >> "$R/switch.txt"
    grim "$R/back.png" ;;
users)
    me=$(id -u)
    as2000() { MYSHELL_TEST_UID=2000 "$@"; }
    kitties 1
    MYSHELL_TEST_UID=2000 kitty >/dev/null 2>&1 & sleep 3
    echo copied | wl-copy
    {
        echo "-- ours on screen (theirs parked)"; sock 0.5 GET_WINDOWS
        echo "clipboard: $(timeout 2 wl-paste -n 2>&1)"
        echo "their paste: $(as2000 timeout 2 wl-paste -n 2>&1 | head -1) (exit $?)"
        $M msg plugin tiles
    } > "$R/users.txt"
    grim "$R/ours.png"
    sock 1 "SWITCH_USER uid:2000" >> "$R/users.txt"; sleep 1.5
    {
        echo "-- theirs on screen"; as2000 python3 "$here/sock.py" 0.5 GET_WINDOWS
        echo "ours (off screen) asks: $(sock 0.5 GET_WINDOWS | wc -l) lines back"
        echo "clipboard after the switch: '$(timeout 2 wl-paste -n 2>&1)'"
        $M msg plugin tiles
    } >> "$R/users.txt"
    grim "$R/gray.png"; as2000 grim "$R/theirs.png"
    as2000 python3 "$here/sock.py" 1 "SWITCH_USER uid:$me" >> "$R/users.txt"; sleep 1.5
    { echo "-- ours back"; sock 0.5 GET_WINDOWS; $M msg plugin tiles; } >> "$R/users.txt"
    grim "$R/back.png" ;;
lock)
    kitties 1
    sock 3 GET_WORKSPACE_ROOM DUMP_SCENE LOCK > "$R/lock.txt"; grim "$R/locked.png" ;;
power)
    { wlopm; wlopm --off headless; sleep 0.3; wlopm; wlopm --on headless; sleep 0.3; wlopm; } > "$R/power.txt" 2>&1 ;;
switcher)
    kitties 3
    focused() { python3 - <<'PY'
import json, os, socket, time
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test %d\nGET_WINDOWS\n" % os.getpid()); s.settimeout(0.3); buf = b""
end = time.time() + 0.6
while time.time() < end:
    try: buf += s.recv(1 << 20)
    except socket.timeout: pass
for line in buf.decode().splitlines():
    if line.startswith("{"):
        j = json.loads(line)
        ids = [(w["id"], i) for i, ws in enumerate(j["workspaces"]) for w in ws["windows"]]
        f = [w["id"] for ws in j["workspaces"] for w in ws["windows"] if w["focused"]]
        print("focused", f, "active ws", j["active"], "windows", ids)
PY
}
    alt() { $M msg key 0xffe9 0 press; }
    tab() { $M msg key 0xff09 "$1" press; $M msg key 0xff09 "$1" release; sleep 0.4; }
    unalt() { $M msg key 0xffe9 4 release; sleep 0.6; }
    sock 9 > "$R/switcher-events.txt" &
    sleep 0.5
    { echo "-- start"; focused; } > "$R/switcher.txt"
    alt; tab 4; unalt; { echo "-- Alt+Tab"; focused; } >> "$R/switcher.txt"
    alt; tab 4; unalt; { echo "-- Alt+Tab again (back)"; focused; } >> "$R/switcher.txt"
    alt; tab 4; tab 4; grim "$R/switching.png"; unalt; { echo "-- Alt+Tab+Tab"; focused; } >> "$R/switcher.txt"
    alt; tab 4; tab 4; $M msg key 0xff1b 4 press; $M msg key 0xff1b 4 release; unalt
    { echo "-- Alt+Tab+Tab Escape (unchanged)"; focused; } >> "$R/switcher.txt"
    alt; tab 5; unalt; { echo "-- Alt+Shift+Tab"; focused; } >> "$R/switcher.txt"
    wait; { echo "-- events"; cat "$R/switcher-events.txt"; } >> "$R/switcher.txt" ;;
keys)
    kitties 1
    sock 3 "MINIMIZE_WINDOW 1" > "$R/keys.txt" &
    sleep 4
    $M msg key 0xffeb 0 press; $M msg key 0xffeb 0 release; sleep 1.5; grim "$R/launcher.png"
    $M msg key 0xffeb 0 press; $M msg key 0xffeb 0 release; sleep 1.5; grim "$R/launcher-closed.png" ;;
minimize)
    kitties 2
    sleep 8  # the shell's dock up (the tray tile to fly to)
    focused() { python3 - <<'PY'
import json, os, socket, time
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test %d\nGET_WINDOWS\n" % os.getpid()); s.settimeout(0.3); buf = b""
end = time.time() + 0.6
while time.time() < end:
    try: buf += s.recv(1 << 20)
    except socket.timeout: pass
for line in buf.decode().splitlines():
    if line.startswith("{"):
        print([w["id"] for ws in json.loads(line)["workspaces"] for w in ws["windows"] if w["focused"]][0])
PY
}
    id=$(focused); echo "window $id" > "$R/minimize.txt"
    sock 1 "MINIMIZE_WINDOW $id" & shots min 10 0.08; sleep 1.5; grim "$R/minimized.png"
    sock 1 "RESTORE_WINDOW $id" & shots restore 10 0.08; sleep 1.5; grim "$R/restored.png" ;;
protocols)
    probe="$(dirname "$here")/../build/probe/window_probe"
    "$probe" 8 > "$R/probe.txt" 2>&1 &
    sleep 2
    sock 1 GET_APP_MENU > "$R/protocols.txt"
    $M msg key 0x32 4; $M msg key 0x34 4; $M msg key 0x32 0; $M msg key 0xff1b 0
    sleep 1; cat "$R/probe.txt" >> "$R/protocols.txt" ;;
adaptive)
    sock 1 "SET_UI_DARK 0" "SET_ADAPTIVE_BRIGHTNESS enabled 1" "WATCH_LUMINANCE 1" > "$R/adaptive.txt"
    sleep 1.5; grim "$R/base.png"
    echo "before: $(cat "$MYSHELL_BACKLIGHT_DIR/brightness")" >> "$R/adaptive.txt"
    kitty >/dev/null 2>&1 & sleep 4
    echo "dark kitty: $(cat "$MYSHELL_BACKLIGHT_DIR/brightness")" >> "$R/adaptive.txt"
    grim "$R/boosted.png"
    sock 1 GET_BACKLIGHT_STATE GET_ADAPTIVE_BRIGHTNESS >> "$R/adaptive.txt"
    sock 0.5 "SET_ADAPTIVE_BRIGHTNESS enabled 0" > /dev/null
    sleep 0.5; echo "disabled: $(cat "$MYSHELL_BACKLIGHT_DIR/brightness")" >> "$R/adaptive.txt" ;;
pip)
    kitties 1
    PROBE_APP_ID=myshell-pip "$(dirname "$here")/../build/probe/window_probe" 10 >/dev/null 2>&1 &
    sleep 2
    $M msg plugin tiles > "$R/pip.txt"; grim "$R/pip.png"
    sock 1 TOGGLE_OVERVIEW > /dev/null; sleep 1; grim "$R/overview.png"
    sock 1 TOGGLE_OVERVIEW > /dev/null; sleep 1; grim "$R/back.png" ;;
ssd)
    kitties 1
    QT_QPA_PLATFORM=wayland QT_WAYLAND_DISABLE_WINDOWDECORATION=0 /usr/lib64/qt6/bin/qml "$here/ssd_window.qml" >"$R/qml.log" 2>&1 &
    sleep 3
    grim "$R/ssd.png"
    sock 0.5 GET_WINDOWS > "$R/ssd.txt"
    # The close button: the last of three at the bar's right end (right tile).
    W=$(python3 -c "import json,os,socket,time
s=socket.socket(socket.AF_UNIX); s.connect(os.environ['XDG_RUNTIME_DIR']+'/myshell-wm.sock'); s.sendall(b'HELLO t 1\nGET_WINDOWS\n'); time.sleep(0.3)
j=next(json.loads(l) for l in s.recv(1<<20).decode().splitlines() if l.startswith('{'))
w=[w for ws in j['workspaces'] for w in ws['windows'] if 'ssd' in w['title']][0]; print(w['x'], w['y'], w['width'])" 2>>"$R/ssd.txt")
    echo "qt window at: $W" >> "$R/ssd.txt"
    set -- $W
    cx=$(( $1 + $3 - 22 )); cy=$(( $2 - 26 ))
    $M msg pointer $cx $cy; sleep 0.2; $M msg pointer $cx $cy press; $M msg pointer $cx $cy release
    sleep 1.5; grim "$R/closed.png"; sock 0.5 GET_WINDOWS >> "$R/ssd.txt" ;;
window)
    PROBE_SPLIT=1 "$(dirname "$here")/../build/probe/window_probe" 8 >/dev/null 2>&1 &
    sleep 2
    python3 "$here/capture_window.py" 0 > "$R/window.txt" 2>&1
    python3 "$here/capture_window.py" 999 >> "$R/window.txt" 2>&1 ;;
capture)
    probe="$(dirname "$here")/../build/probe/capture_probe"
    # Something that keeps changing: wf-recorder only gets frames on damage
    # (and only quits on its next frame).
    kitty sh -c 'while :; do date +%s.%N; sleep 0.05; done' >/dev/null 2>&1 &
    sleep 2
    "$probe" 12 > "$R/capture.txt" 2>&1 &
    sleep 1
    grim "$R/shot.png"; sleep 1.5
    timeout -k 1 3 wf-recorder -f "$R/rec.mp4" >/dev/null 2>&1; sleep 2.5
    BLANK="$(command -v grim)" "$probe" 2 > "$R/blanker.txt" 2>&1 &
    sleep 0.5; grim "$R/gray.png"; sleep 2
    # Anyone else doesn't get the monitor at all.
    cp "$probe" "$R/stranger"; "$R/stranger" 1 > "$R/stranger.txt" 2>&1
    sleep 1; cat "$R/stranger.txt" >> "$R/capture.txt" ;;
fsswipe)
    kitty --start-as=fullscreen >/dev/null 2>&1 & sleep 3
    state() { python3 - "$1" <<'PY'
import json, os, socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test %d\nGET_WINDOWS\n" % os.getpid()); s.settimeout(0.3); buf = b""
end = time.time() + 0.6
while time.time() < end:
    try: buf += s.recv(1 << 20)
    except socket.timeout: pass
for line in buf.decode().splitlines():
    if line.startswith("{"):
        j = json.loads(line)
        fs = [w["fullscreen"] for ws in j["workspaces"] for w in ws["windows"]]
        print(sys.argv[1], "fullscreen", fs, "active ws", j["active"])
PY
}
    { state start; $M msg plugin overview; } > "$R/fsswipe.txt"; grim "$R/fs-start.png"
    $M msg swipe 0 -300; sleep 1; { state up; $M msg plugin overview; } >> "$R/fsswipe.txt"
    $M msg swipe 300 0; sleep 1; { state sideways; $M msg plugin overview; } >> "$R/fsswipe.txt"
    $M msg swipe 0 300; sleep 1; { state down; $M msg plugin overview; } >> "$R/fsswipe.txt"; grim "$R/fs-down.png" ;;
*)
    sed -n 2,24p "$0"; exit 2 ;;
esac
