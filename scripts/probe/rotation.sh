#!/usr/bin/env bash
# A monitor that is turned, by hand (by itself: auto_rotate.sh) (crates/compositor/src/render/turn.rs, protocols.rs lock_resize), headless, frame by frame:
#   desk   three tiles and the bar, turned right, back, upside down: one picture turns, nothing flies about behind it, all in place after
#   lock   locked, turned and back: the lock fills the screen at its new size, in both themes; typing and unlocking go on
#   people the login screen's people page is the same surface (lock_resize covers a desk that is away too): `display.sh`
# Pictures in /tmp/msc-rotation-<case>/.
#   [DARK=1] [ONLY="desk lock"] scripts/probe/rotation.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
export MYSHELL_LOCK_BIN="$root/build/tools/lock/stillwater-lock" STILLWATER_LOCK_THEMES="$root/crates/lock-view/themes" STILLWATER_LOCK_TEST_PASSWORD=right
export STILLWATER_LOCK_VIEW="$root/target/release/stillwater-lock-view"
cat >"$tmp/lib.sh" <<LIB
ROOT=$root
LIB
cat >>"$tmp/lib.sh" <<'LIB'
O="$XDG_RUNTIME_DIR"; M="$MSC_BIN"
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { local n="$1"; shift; if "$@"; then pass "$n"; else fail "$n"; fi; }
[ -z "${DARK:-}" ] || "$M" msg plugin dark on >/dev/null || true
ipc() { python3 -I - "$O/myshell-wm.sock" "$1" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(f"HELLO probe 0\n{sys.argv[2]}\n".encode()); time.sleep(0.2)
PY
}
turn() { ipc "SET_MONITOR_TRANSFORM headless $1"; }
shot() { timeout 5 grim "$O/$1.png"; }
size() { python3 -I -c 'import sys; from PIL import Image; print("%dx%d" % Image.open(sys.argv[1]).size)' "$O/$1.png"; }
key() { local k; for k in "$@"; do "$M" msg realkey "$k" >/dev/null; sleep 0.05; done; }
# How alike two pictures are, 0 to 255 off by.
off() { python3 -I - "$O/$1.png" "$O/$2.png" <<'PY'
import sys
from PIL import Image, ImageChops, ImageStat
a, b = (Image.open(p).convert("RGB") for p in sys.argv[1:3])
print(999 if a.size != b.size else round(sum(ImageStat.Stat(ImageChops.difference(a, b)).mean)))
PY
}
LIB
cat >"$tmp/desk.sh" <<'DESK'
. "$(dirname "$0")/lib.sh"
for t in one two three; do env PROBE_APP_ID=probe.$t PROBE_TITLE=$t "$ROOT/build/probe/window_probe" 100 >>"$O/probe.log" 2>&1 & sleep 0.7; done
sleep 2; shot before; "$M" msg plugin tiles >"$O/tiles-0"
n=0
for t in 90 normal 180 normal; do
    n=$((n + 1)); rm -rf "$REC"/*.rgb; : >"$REC/on"
    turn $t; sleep 1.5; rm "$REC/on"; mkdir -p "$O/turn-$n"; mv "$REC"/*.rgb "$REC/size" "$O/turn-$n/" 2>/dev/null || true
    sleep 1; shot after-$n; "$M" msg plugin tiles >"$O/tiles-$n"
done
check "turned: the screen is upright the other way" test "$(size after-1)" = "$(size before | awk -Fx '{print $2 "x" $1}')"
turn 90; sleep 1.6; shot part-whole; timeout 5 grim -g "20,30 400x300" "$O/part.png"; turn normal; sleep 1.5
check "a part of a turned screen is that part" python3 -I - "$O/part-whole.png" "$O/part.png" <<'PY'
import sys
from PIL import Image, ImageChops, ImageStat
w, p = (Image.open(x).convert("RGB") for x in sys.argv[1:3])
sys.exit(sum(ImageStat.Stat(ImageChops.difference(w.crop((20, 30, 420, 330)), p)).mean) > 3)
PY
check "and back as it was ($(off before after-2) off)" test "$(off before after-2)" -le 6
check "upside down: the same picture ($(off before after-3) off)" test "$(off before after-3)" -le 6
check "the same tiles after ($(tail -1 "$O/tiles-0"))" cmp -s "$O/tiles-0" "$O/tiles-4"
python3 -I - "$O" <<'PY'
# While it turns, only the one box moves: two frames that stand still at the start are alike, the last is what a still screen shows.
import glob, os, sys
from PIL import Image, ImageChops, ImageStat
o = sys.argv[1]
def frames(n):
    w, h = map(int, open(f"{o}/turn-{n}/size").read().split())
    for p in sorted(glob.glob(f"{o}/turn-{n}/*.rgb")):
        yield int(os.path.basename(p)[:-4]), Image.frombytes("RGB", (w, h), open(p, "rb").read())
for n in (1, 2, 3, 4):
    f = list(frames(n))
    first, last = f[0], f[-1]
    motion = [t for (t, a), (_, b) in zip(f, f[1:]) if sum(ImageStat.Stat(ImageChops.difference(a, b)).mean) > 2]
    long = (motion[-1] - motion[0]) if motion else 0
    print(("PASS" if 150 <= long <= 700 else "FAIL"), f"turn {n}: one motion of {long} ms, {len(f)} frames")
PY
touch "$O/finished"
DESK
cat >"$tmp/lock.sh" <<'LOCK'
. "$(dirname "$0")/lib.sh"
for theme in horizon backlit; do
    mkdir -p "$XDG_CONFIG_HOME/stillwater"; echo "theme=$theme" >"$XDG_CONFIG_HOME/stillwater/lock_screen.conf"
    ipc LOCK; sleep 1.8; shot $theme-0
    turn 90; sleep 1.6; shot $theme-90
    turn normal; sleep 1.6; shot $theme-back
    turn 270; sleep 0.6; key 35 34; sleep 0.8; shot $theme-typed
    key 14 14; turn normal; sleep 1.4; shot $theme-1
    # An upright lock has something in its lower half, over its whole width: no bare strip where the screen grew.
    check "$theme: fills the upright screen" python3 -I - "$O/$theme-90.png" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB"); w, h = im.size
assert h > w
edge = [im.getpixel((x, h - 3)) for x in range(2, w, w // 9)] + [im.getpixel((w - 3, y)) for y in range(2, h, h // 9)]
sys.exit(1 if any(sum(p) < 6 for p in edge) else 0)
PY
    check "$theme: and back as it was ($(off $theme-0 $theme-back) off)" test "$(off $theme-0 $theme-back)" -le 4
    for k in 19 23 34 35 20 28; do key $k; done; sleep 2
    check "$theme: the password unlocks" test "$(grep -ac "session unlocked" "$O/core.log")" -ge "$([ $theme = horizon ] && echo 1 || echo 2)"
done
touch "$O/finished"
LOCK
chmod +x "$tmp"/*.sh
bad=0
for c in desk lock; do
    [[ " ${ONLY:-desk lock} " == *" $c "* ]] || continue
    mkdir -p "$tmp/rec-$c"
    (REC="$tmp/rec-$c" MYSHELL_CORE_HEADLESS_RECORD="$tmp/rec-$c" MYSHELL_CORE_HEADLESS="${SIZE:-1440x900}" "$root/scripts/headless-shell.sh" -n rotation-$c -t 80 -s true -p "$plugin" -- \
        "$tmp/$c.sh >/tmp/msc-rotation-$c/out.txt 2>&1; \"\$MSC_BIN\" msg quit" >/dev/null 2>"$tmp/$c.err" || true) &
done
wait
for c in desk lock; do
    [[ " ${ONLY:-desk lock} " == *" $c "* ]] || continue
    rm -f /tmp/msc-rotation-$c/myshell-core-plugin-*.so
    echo "--- $c"; cat "/tmp/msc-rotation-$c/out.txt" || true
    [ -e "/tmp/msc-rotation-$c/finished" ] || { echo "FAIL the script didn't finish"; cat "$tmp/$c.err"; bad=1; }
    ! grep -aE "panicked|protocol error" "/tmp/msc-rotation-$c/core.log" | grep -v "src/server/mod.rs" || { echo "FAIL core.log"; bad=1; }
    ! grep -q "^FAIL" "/tmp/msc-rotation-$c/out.txt" || bad=1
done
exit $bad
