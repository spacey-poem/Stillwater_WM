#!/usr/bin/env bash
# Scroll capture when its program (stillwater-capture) goes wrong, headless: the interface goes on, the pointer's focus is
# given back, the person is told, nothing is left running. A copy of the core has a stand-in beside it, which does what
# $run/how says: missing, dies, mute (never answers), says nonsense, a picture bigger than its file, one that can shrink,
# a flood of words, a scroll before the last one was over, a real one killed half-way (what it had is kept), and a reload
# of the interface while one runs.
#   scripts/probe/scroll_capture_faults.sh [PLUGIN.so]
here="$(cd "$(dirname "$0")/../.." && pwd)"
rig=/tmp/msc-capture-rig
if [ -z "${MSC_BIN:-}" ]; then
    rm -rf "$rig"; mkdir -m 700 "$rig" || exit 1
    ln "$here/target/release/stillwater-core" "$rig/" 2>/dev/null || cp "$here/target/release/stillwater-core" "$rig/"
    cp "$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")" "$rig/interface.so"
    set -- "$rig/interface.so"
    export MSC_CORE="$rig/stillwater-core"
fi
. "$here/scripts/probe/in_session.sh" capture-faults 110 "sleep 200" "$@"
real="$here/target/release/stillwater-capture" fake="$rig/stillwater-capture"
probe="$here/build/probe/scroll_probe"
cap() { "$core" msg plugin scrollcap "$@"; }
idle() { for _ in $(seq "${1:-40}"); do s=$(cap status); case "$s" in idle*) echo "$s"; return;; esac; sleep 0.25; done; echo "still: $s"; }
stand_in() {  # $1: python, with `s` the socket and `first` the start line
    cat >"$rig/new" <<PY
#!/usr/bin/python3 -I
import array, os, socket, time
s = socket.socket(fileno=0)
first = s.recvmsg(16384, 64)[0]
def give(line, *fds): s.sendmsg([line.encode()], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", fds))])
def file(size, seal):
    f = os.memfd_create("x", 3); os.ftruncate(f, size)
    if seal: import fcntl; fcntl.fcntl(f, 1033, 2)
    return f
$1
PY
    chmod 755 "$rig/new"; mv "$rig/new" "$fake"
}
for _ in $(seq 80); do cap status 2>/dev/null | grep -q idle && break; sleep 0.25; done
PROBE_CONTENT=6000 "$probe" 100 >"$rig/probe.log" 2>&1 &
sleep 2.5
start() { cap app:scrollprobe 300 200; }

rm -f "$fake"
has "missing: said so" "isn't installed" "$(start)"
stand_in 'raise SystemExit(1)'
start >/dev/null; has "it dies at once" "program failed" "$(idle)"
stand_in 's.send(b"scroll 300 200 0 nan"); time.sleep(60)'
start >/dev/null; has "a scroll of no number" "program failed" "$(idle)"
stand_in 's.send(b"scroll 300 200 0 5"); s.send(b"scroll 300 200 0 5"); time.sleep(60)'
start >/dev/null; has "two scrolls at once" "program failed" "$(idle)"
stand_in 's.send(b"view 0 1000 100000 4000"); time.sleep(60)'
start >/dev/null; has "a picture without a file" "program failed" "$(idle)"
stand_in 'give("view 0 1000 100000 4000", file(4096, True)); time.sleep(60)'
start >/dev/null; has "a picture bigger than its file" "program failed" "$(idle)"
stand_in 'give("view 0 1000 10 4000", file(40000, False)); time.sleep(60)'
start >/dev/null; has "a picture that could shrink" "program failed" "$(idle)"
stand_in 'give("done 1 0 -5 9999999999 4 0 0 0 0 the end", file(4096, True), file(10, True)); time.sleep(60)'
start >/dev/null; has "sizes of nonsense" "program failed" "$(idle)"
stand_in 'give("done 0 0 0 0 0 1e300 1e300 0 0 the end"); time.sleep(60)'
start >/dev/null; has "a way back to nowhere" "program failed" "$(idle)"
stand_in $'while True: s.send(b"log " + b"x" * 9000)'
start >/dev/null
has "a flood: the interface still answers" "running|idle" "$(timeout 5 "$core" msg plugin scrollcap status)"
has "a flood: it can be cancelled" "cancelled" "$(timeout 5 "$core" msg plugin scrollcap cancel)"
has "a flood: over soon after" "last: cancelled" "$(idle)"
stand_in 'time.sleep(100)'
start >/dev/null; has "mute: given up after a while" "program failed" "$(idle 110)"

ln -sf "$real" "$rig/new" && mv "$rig/new" "$fake"
start >/dev/null
for _ in $(seq 60); do cap status | grep -qE "capture, [2-9] steps" && break; sleep 0.1; done
pkill -KILL -P "$(pgrep -f "^$rig/stillwater-core" | head -1)" -x stillwater-capt
out=$(idle); has "killed half-way: what it had is kept" "saved .*program failed" "$out"
start >/dev/null; sleep 1.5
"$core" msg plugin reload >/dev/null; sleep 3
has "a reload while one runs" "idle" "$(idle)"
start >/dev/null; has "and the next one is whole" "saved .*x6000, the end" "$(idle 160)"
sleep 6
hasnt "none is left running" . "$(pgrep -P "$(pgrep -o -f "^$rig/stillwater-core")" -f "stillwater-capture\$" | xargs -r ps -o pid=,stat=,args= -p)"  # this core's, no other session's
has "the core is the one it was" "generation" "$("$core" msg plugin status)"
echo finished
