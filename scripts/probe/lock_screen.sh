#!/usr/bin/env bash
# The lock screen (tools/lock, ipc/lock_controls.cpp), headless, in two sessions at once (ONLY_KEYS=1 skips them):
#   look    the picture, key flashes, the eye, a wrong password, the media card and its queue
#           (a stand-in MPRIS player with a cover)
#   power   the power button and key, the menu's asking twice, sleep, screens off and on,
#           "Lock and stay awake" (the suspend hold, 30 s to dark), the palette's Session group
# then two short ones:
#   superl  Super+L locks; the end of a Super+B shortcut opens no launcher
#   corner  the power menu's lock button (top left)
# systemctl and wlopm are stand-ins that only log. One wrong password goes to PAM.
# Prints PASS/FAIL lines; pictures in /tmp/msc-lock-look/ and /tmp/msc-lock-power/.
#   scripts/probe/lock_screen.sh [PLUGIN.so]        THEME=app_theme.json for its colours, DARK=1
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
export MYSHELL_LOCK_BIN="$root/build/tools/lock/stillwater-lock"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/seed/stillwater"
echo "super 0x62 mic_mute" >"$tmp/seed/stillwater/shortcuts.conf"
[ -z "${THEME:-}" ] || cp "$THEME" "$tmp/seed/stillwater/app_theme.json"

cp "$root/scripts/probe/mpris_player.py" "$tmp/player.py"

echo "R=$tmp" >"$tmp/lib.sh"
cat >>"$tmp/lib.sh" <<'LIB'
O="$XDG_RUNTIME_DIR"; M="$MSC_BIN"
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { local n="$1"; shift; if "$@"; then pass "$n"; else fail "$n"; fi; }
key() { local k; for k in "$@"; do "$M" msg realkey "$k" >/dev/null; sleep 0.05; done; }
move() { "$M" msg pointer "$1" "$2" >/dev/null; }
click() { move "$1" "$2"; sleep 0.15; "$M" msg pointer "$1" "$2" press >/dev/null; "$M" msg pointer "$1" "$2" release >/dev/null; sleep 0.3; }
shot() { timeout 5 grim "$O/$1.png"; }
# Two pictures' box, by its most changed 60 px tile: `differ A B x y w h`.
differ() { python3 -I - "$O/$1.png" "$O/$2.png" "${@:3}" <<'PY'
import sys
from PIL import Image, ImageChops, ImageStat
a, b = (Image.open(p).convert("RGB") for p in sys.argv[1:3]); x, y, w, h = map(int, sys.argv[3:7])
d = ImageChops.difference(a, b)
sys.exit(0 if max(sum(ImageStat.Stat(d.crop((i, j, min(i + 60, x + w), min(j + 60, y + h)))).mean)
                  for i in range(x, x + w, 60) for j in range(y, y + h, 60)) > 3 else 1)
PY
}
same() { ! differ "$@"; }
# The second's horizon is redder than the first's.
red() { python3 -I - "$O/$1.png" "$O/$2.png" <<'PY'
import sys
from PIL import Image, ImageStat
m = lambda p: ImageStat.Stat(Image.open(p).convert("RGB").crop((100, 480, 1340, 540))).mean
a, b = m(sys.argv[1]), m(sys.argv[2])
sys.exit(0 if (b[0] - b[1]) - (a[0] - a[1]) > 12 else 1)
PY
}
logged() { grep -qxF -- "$2" "$O/$1.log" 2>/dev/null; }
locked() { grep -aq "session locked" "$O/core.log"; }
unlocked() { ! locked; }
with_super() { "$M" msg realkey 125 press >/dev/null; [ -z "${1:-}" ] || "$M" msg realkey "$1" >/dev/null; sleep 0.1; "$M" msg realkey 125 release >/dev/null; sleep 1; }
notlogged() { ! logged "$@"; }
[ -z "${DARK:-}" ] || "$M" msg plugin dark on >/dev/null || true
ipc() { python3 -I - "$O/myshell-wm.sock" "$1" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.settimeout(8)
s.sendall(b"HELLO probe 0\n" + sys.argv[2].encode() + b"\n"); buf = b""
try:
    while b"LOCKED" not in buf:
        got = s.recv(4096)
        if not got: sys.exit(1)
        buf += got
except OSError: sys.exit(1)
PY
}
for c in systemctl wlopm; do
    printf '#!/bin/sh\necho "$*" >>"%s/%s.log"\n[ ! -e "%s/refuse" ]\n' "$O" $c "$O" >"$O/bin/$c"; chmod +x "$O/bin/$c"
done
LIB

cat >"$tmp/look.sh" <<'LOOK'
. "$(dirname "$0")/lib.sh"
python3 "$R/player.py" "$O" >"$O/player.out" 2>&1 & pp=$!
sleep 1.5
check "it locks" ipc LOCK
sleep 1; shot look
key 35; sleep 0.08; shot flash1; sleep 0.8; key 30; sleep 0.08; shot flash2; sleep 0.8; shot typed
check "a key flashes the horizon" differ typed flash1 0 420 1440 180
check "the sun stays, the horizon is as it was" same look typed 0 420 1440 180
click 839 775; shot shown
check "the eye shows the password" differ typed shown 690 755 60 40
click 839 775; shot hidden
check "and hides it" same typed hidden 690 755 60 40
key 28; sleep 0.7; shot checking
for i in $(seq 25); do shot wrong; if red look wrong; then break; fi; sleep 0.15; done
check "wrong: the horizon is red" red look wrong
sleep 2; move 1000 300; sleep 0.3; shot after
check "and comes back" same look after 0 420 1440 180
click 150 858; shot queue
check "the queue opens" differ after queue 28 600 336 150
click 150 758; shot folded
check "and folds" same after folded 28 600 336 150
click 296 796; sleep 0.5; shot paused
check "pause reaches the player" logged player Paused
check "its card stays" same after paused 40 768 56 56
click 296 796; sleep 0.5
check "play too" logged player Playing
key 163; sleep 0.5; shot next
check "the next key" logged player Next
dbus-send --session --print-reply --dest=org.mpris.MediaPlayer2.probe /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player.Pause; sleep 1; shot gone
check "paused elsewhere: the card goes" differ next gone 40 768 56 56
kill $pp; touch "$O/finished"
LOOK

cat >"$tmp/power.sh" <<'POWER'
. "$(dirname "$0")/lib.sh"
"$M" msg plugin palette native | grep -q "plugin.session (Session)" && pass "the palette has a Session group" || fail "the palette has a Session group"
check "lock and stay awake" ipc LOCK_AWAKE
hold="$O/myshell/suspend-hold-lock"
sleep 1; shot awake
check "suspend is held by the lock" kill -0 "$(head -n1 "$hold")"
click 1389 849; shot menu
check "the button opens the menu" differ awake menu 1170 600 240 200
click 1300 712; check "restart asks first" notlogged systemctl "--no-ask-password reboot"; shot ask
click 1300 712; check "and restarts at the second" logged systemctl "--no-ask-password reboot"
key 116; sleep 0.6; shot key
check "the power key opens it" differ awake key 1170 600 240 200
key 116; sleep 0.4; check "again: sleep" logged systemctl "--no-ask-password suspend"
touch "$O/refuse"; sleep 0.5; key 116; sleep 0.5; key 28; sleep 0.6; shot refused; rm "$O/refuse"
check "a refusal is said" differ awake refused 560 805 320 24
click 1389 849; click 1300 668; sleep 1; move 900 300; sleep 0.3
check "turn off the screen" logged wlopm "--off *"
check "input: on again" logged wlopm "--on *"
: >"$O/wlopm.log"; sleep 27; check "not dark before 30 s" notlogged wlopm "--off *"
sleep 5; check "dark after 30 s alone" logged wlopm "--off *"
touch "$O/finished"
POWER
cat >"$tmp/superl.sh" <<'SUPERL'
. "$(dirname "$0")/lib.sh"
sleep 1; shot before
"$M" msg realkey 38 >/dev/null; sleep 0.5
check "L alone doesn't lock" unlocked
with_super; shot launcher; check "Super alone opens the launcher" differ before launcher 300 100 700 700
key 1; key 1; sleep 0.8; shot closed; check "Escape closes it" same before closed 300 100 700 700
with_super 48; shot bound; check "a Super+B shortcut opens no launcher" same before bound 300 100 700 700
with_super 38; sleep 1; shot after
check "Super+L locks" locked
touch "$O/finished"
SUPERL

cat >"$tmp/corner.sh" <<'CORNER'
. "$(dirname "$0")/lib.sh"
sleep 1; "$M" msg plugin session menu >/dev/null; sleep 1; shot menu
read -r x y < <(python3 -I - "$O/menu.png" <<'PY'
# The card: 560 wide in the middle; its top is the first row of its colour down the centre line.
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB"); mid = im.getpixel((460, 450))
top = next(y for y in range(450, 0, -1) if sum(abs(a - b) for a, b in zip(im.getpixel((460, y)), mid)) > 12)
print(440 + 30, top + 31)
PY
)
echo "lock button at $x $y"
move "$x" "$y"; sleep 0.6; shot hover
click "$x" "$y"; sleep 2; shot after
check "the menu's lock button locks" locked
"$M" msg plugin session state | grep -q "session: idle" && pass "and the menu is gone" || fail "and the menu is gone"
touch "$O/finished"
CORNER
chmod +x "$tmp"/*.sh

run() {  # NAME SECONDS
    MYSHELL_CORE_HEADLESS=1440x900 "$root/scripts/headless-shell.sh" -n lock-$1 -t "$2" -s true -p "$plugin" -C "$tmp/seed" -- \
        "$tmp/$1.sh >/tmp/msc-lock-$1/out.txt 2>&1" >/dev/null 2>"$tmp/$1.err" || true
    rm -f /tmp/msc-lock-$1/myshell-core-plugin-*.so  # 240 MB each
}
# Two at a time: each session's copy of the plugin takes 240 MB of /tmp.
if [ -z "${ONLY_KEYS:-}" ]; then run look 68 & run power 68 & wait; all="look power"; fi
run superl 40 & run corner 40 & wait
for s in ${all:-} superl corner; do
    echo "--- $s"; cat "/tmp/msc-lock-$s/out.txt" "$tmp/$s.err" || true
    [ -e "/tmp/msc-lock-$s/finished" ] || echo "FAIL the script didn't finish (/tmp/msc-lock-$s/core.log)"
    if grep -qE "panicked|protocol error" "/tmp/msc-lock-$s/core.log"; then echo "FAIL core.log"; fi
done
