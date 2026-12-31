#!/usr/bin/env bash
# What floating windows cost to draw (experimental: plugin roles/floating.cpp, core render/stack.rs), headless: with N windows of
# glass over one another, what a frame shades, the core's CPU, and from the
# blur trace the blurs and the shadows made anew, how many and how large:
#   rest   nothing changes (frames drawn at all)      drag   the top window moved by hand
#   below  the lowest window draws all the time        top    the active one does
#   popout the launcher opened and closed over them
# A session for each N, two at a time (JOBS=). On a machine without a GPU the times are the CPU's: compare, don't quote.
#   [N="1 4 8"] [SPLIT=1] scripts/probe/floating_cost.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ] && [ -z "${COUNT:-}" ]; then
    echo "                    each frame:  shaded  core's CPU      blurs        shadows made"
    printf '%-3s %-6s %7s %9s %9s %8s %8s %8s %8s\n' n what frames Mpx ms number Mpx number Mpx
    out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
    for n in ${N:-1 2 4 8}; do
        while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-2}" ]; do sleep 0.3; done
        COUNT=$n "$0" "$@" >"$out/$n" 2>&1 &
    done; wait
    for n in ${N:-1 2 4 8}; do cat "$out/$n"; done
    exit
fi
export COUNT MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1920x1080}" MYSHELL_DRAW_STATS=1
if [ -z "${MSC_BIN:-}" ]; then
    name="floatcost${TAG:-}-$COUNT"; plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    conf=$(mktemp -d); trap 'rm -rf "$conf"' EXIT; mkdir -p "$conf/MyShell"; cp "$here/data/defaults/TelemetryService.conf" "$conf/MyShell/"
    printf '\n[WindowRules]\njson="[{\\"appId\\":\\"frameprobe\\",\\"blur\\":true,\\"opacity\\":80},{\\"appId\\":\\"pane\\",\\"blur\\":true,\\"opacity\\":80}]"\n' >>"$conf/MyShell/TelemetryService.conf"
    "$here/scripts/headless-shell.sh" -s true -n "$name" -t 62 -p "$plugin" -C "$conf" -- "$(realpath "$0")" >/dev/null 2>&1
    grep '^[0-9]' "/tmp/msc-$name/extra.log"; exit
fi
core="$MSC_BIN"; R="$(dirname "$XDG_RUNTIME_DIR")"; [ -f "$R/core.log" ] || R="$XDG_RUNTIME_DIR"
q() { "$core" msg plugin "$@"; }
sock() { python3 "$here/scripts/probe/sock.py" 0.5 "$@" >/dev/null 2>&1; sleep 0.3; }
ptr() { "$core" msg pointer "$@" >/dev/null; }
ticks() { awk '{ print $14 + $15 }' "/proc/$pid/stat" 2>/dev/null; }
pid=$(pgrep -f -- "$core" | while read -r p; do [ "$(readlink "/proc/$p/exe")" = "$core" ] && tr '\0' '\n' <"/proc/$p/environ" 2>/dev/null | grep -q "$XDG_RUNTIME_DIR\|$(basename "$R")" && echo "$p"; done | head -1)
[ -n "$pid" ] || pid=$PPID
# measure WHAT SECONDS COMMAND...
measure() {
    local what=$1 secs=$2; shift 2
    local from; from=$(wc -l <"$R/core.log")
    local tr="$XDG_RUNTIME_DIR/myshell-blur-trace.log"; rm -f "$tr"
    "$core" msg blur-trace "$secs" >/dev/null; local c0; c0=$(ticks)
    "$@"; local c1; c1=$(ticks)
    for _ in $(seq 60); do [ -s "$tr" ] && break; ptr $((RANDOM % 5)) 1070; sleep 0.2; done; sleep 0.2   # (written with the frame after its end)
    tail -n +"$from" "$R/core.log" >"$R/$what.log"; cp "$tr" "$R/$what.trace" 2>/dev/null
    python3 -I - "$COUNT" "$what" "$R/$what.log" "$R/$what.trace" "$((c1 - c0))" <<'EOS'
import os, re, sys
n, what, log, trace, ticks = sys.argv[1:]
px = [float(m) for m in re.findall(r"draw (?:total|stats): frame \d+: ([\d.]+) Mpx", open(log, errors="replace").read())]
frames = blurs = blurred = shadows = baked = 0
for l in open(trace, errors="replace") if os.path.exists(trace) else ():
    m = re.match(r"\s*[\d.]+\s+[\d.]+  (.{9})  \s*(.*)", l)
    if not m: continue
    outcome, call = m[1].strip(), m[2]
    size = re.search(r" (\d+)x(\d+)\+", call)
    done = re.search(r"redrew (\d+) px", call)
    area = int(done[1]) if done else int(size[1]) * int(size[2]) if size else 0
    if re.match(r"compose( |$)", call): frames += 1
    elif re.match(r"blur( |$)", call): blurs += 1; blurred += area
    elif re.match(r"shadow (bake|patch)( |$)", call) and done: shadows += 1; baked += area
f, d = max(frames, 1), max(len(px), 1)
print("%-3s %-6s %7d %9.2f %9.1f %8.2f %8.2f %8.2f %8.2f" % (n, what, frames, sum(px) / d, float(ticks) * 10 / d if px else 0, blurs / f, blurred / 1e6 / f, shadows / f, baked / 1e6 / f))
EOS
}
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1
sock "SET_INPUT floating_windows 1"
PROBE_DAMAGE=0,0,200,100 "$here/build/probe/frame_probe" 200 >/dev/null 2>&1 & low=$!; sleep 1; q floating set 1 on >/dev/null; kill -STOP $low
for ((i = 1; i < COUNT; i++)); do PROBE_PATTERN=1 PROBE_SSD=1 PROBE_APP_ID=pane "$here/build/probe/window_probe" 200 >/dev/null 2>&1 & sleep 0.7; done
for i in $(seq 40); do [ "$(q floating | grep -c ' ws ')" = "$COUNT" ] && break; sleep 0.25; done; sleep 1.5; q floating >"$R/floating.txt"; grim "$R/there.png"
IFS=', x' read -r x y w h < <(awk 'NR == 2 { print $8, $9 }' "$R/floating.txt")
rest() { sleep 4; }
drag() {
    "$core" msg realkey 125 press >/dev/null; ptr $((x + 300)) $((y + 200)); ptr $((x + 300)) $((y + 200)) press
    for i in $(seq 90); do ptr $((x + 300 + i * 2)) $((y + 200 + i)); sleep 0.02; done
    ptr $((x + 480)) $((y + 290)) release; "$core" msg realkey 125 release >/dev/null; }
run() { kill -CONT $low; sleep 4; kill -STOP $low; }
measure rest 4 rest
measure drag 5 drag
measure below 4 run
popout() { for i in 1 2; do "$core" msg realkey 125 press >/dev/null; "$core" msg realkey 125 release >/dev/null; sleep 1.7; [ $i = 2 ] || grim "$R/popout.png"; done; }
measure popout 4 popout
sock "FOCUS_WINDOW $(awk '$2 == "frameprobe" { print $1 }' "$R/floating.txt")"
measure top 4 run
kill -CONT $low; kill $low; echo finished
