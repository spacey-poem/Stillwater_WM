#!/usr/bin/env bash
# The lock screen (tools/lock, crates/lock-view, ipc/lock_controls.cpp), headless, two sessions at a time; ONLY="name ..." runs those:
#   look     Horizon: the picture, typing, the eye, a wrong password, the media card and its queue (a stand-in MPRIS player with a cover),
#            nothing drawn at rest
#   backlit  Backlit: typing, wrong; the count of apps, closing them, which they are past the password; unlock
#   power    the power button and key, the menu's asking twice, sleep, screens off and on, "Lock and stay awake" (the suspend hold,
#            30 s to dark), the palette's Session group
#   switch   where there is a login screen to go to: "Switch user" on the lock and on the desktop's power menu
#   two      two monitors at 1.5 and 1.25: typing on each
#   faults   the drawing program killed, hung, missing, Escape held, a file that is no theme: the plain screen, still locked, what was
#            typed kept, unlocks; what was typed is in no file
#   settings Settings > Lock screen > Look: Backlit, a theme of one's own, Horizon again
#   superl   Super+L locks; the end of a Super+B shortcut opens no launcher
#   corner   the power menu's lock button (top left)
# systemctl and wlopm are stand-ins that only log; the right password is one too (STILLWATER_LOCK_TEST_PASSWORD, developer builds only).
# Prints PASS/FAIL lines; pictures in /tmp/msc-lock-<session>/.
#   scripts/probe/lock_screen.sh [PLUGIN.so]        THEME=app_theme.json for its colours, DARK=1
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
export MYSHELL_LOCK_BIN="$root/build/tools/lock/stillwater-lock" STILLWATER_LOCK_THEMES="$root/crates/lock-view/themes" STILLWATER_LOCK_TEST_PASSWORD=right
view="$root/target/release/stillwater-lock-view"
[ -x "$view" ] || { echo "no $view (cargo build --release -p stillwater-lock-view)" >&2; exit 1; }
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/seed/stillwater" "$tmp/shots"
echo "super 0x62 mic_mute" >"$tmp/seed/stillwater/shortcuts.conf"
[ -z "${THEME:-}" ] || cp "$THEME" "$tmp/seed/stillwater/app_theme.json"

echo "R=$tmp; ROOT=$root" >"$tmp/lib.sh"
cat >>"$tmp/lib.sh" <<'LIB'
O="$XDG_RUNTIME_DIR"; M="$MSC_BIN"
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { local n="$1"; shift; if "$@"; then pass "$n"; else fail "$n"; fi; }
not() { ! "$@"; }
until_ok() { local n="$1" i; shift; for i in $(seq "$n"); do "$@" && return 0; sleep 0.1; done; return 1; }
key() { local k; for k in "$@"; do "$M" msg realkey "$k" >/dev/null; sleep 0.05; done; }
move() { "$M" msg pointer "$1" "$2" >/dev/null; }
click() { move "$1" "$2"; sleep 0.15; "$M" msg pointer "$1" "$2" press >/dev/null; sleep 0.05; "$M" msg pointer "$1" "$2" release >/dev/null; sleep 0.35; }
shot() { timeout 5 grim ${2:+-o "$2"} "$O/$1.png"; }
# Two pictures' box, by its most changed 40 px tile: `differ A B x y w h`.
differ() { python3 -I - "$O/$1.png" "$O/$2.png" "${@:3}" <<'PY'
import sys
from PIL import Image, ImageChops, ImageStat
a, b = (Image.open(p).convert("RGB") for p in sys.argv[1:3]); x, y, w, h = map(int, sys.argv[3:7])
d = ImageChops.difference(a, b)
sys.exit(0 if max(sum(ImageStat.Stat(d.crop((i, j, min(i + 40, x + w), min(j + 40, y + h)))).mean)
                  for i in range(x, x + w, 40) for j in range(y, y + h, 40)) > 3 else 1)
PY
}
same() { ! differ "$@"; }
# Everything in the second is redder than in the first.
red() { python3 -I - "$O/$1.png" "$O/$2.png" <<'PY'
import sys
from PIL import Image, ImageStat
m = lambda p: ImageStat.Stat(Image.open(p).convert("RGB")).mean
a, b = m(sys.argv[1]), m(sys.argv[2])
sys.exit(0 if (b[0] - b[1]) - (a[0] - a[1]) > 4 else 1)
PY
}
logged() { grep -qxF -- "$2" "$O/$1.log" 2>/dev/null; }
said() { [ "$(grep -acF -- "$1" "$O/core.log")" -ge "${2:-1}" ]; }
locked() { [ "$(grep -ac "session locked" "$O/core.log")" -gt "$(grep -ac "session unlocked" "$O/core.log")" ]; }
unlocked() { ! locked; }
view() { pgrep -f "^$STILLWATER_LOCK_VIEW --serve"; }  # this session's: run() names it so
viewup() { view >/dev/null; }
viewgone() { ! viewup; }
ticks() { awk '{print $14 + $15}' "/proc/$(view)/stat"; }  # the processor time the drawing program has had
declare -A K=([a]=30 [b]=48 [c]=46 [d]=32 [e]=18 [f]=33 [g]=34 [h]=35 [i]=23 [j]=36 [k]=37 [l]=38 [m]=50 [n]=49 [o]=24
 [p]=25 [q]=16 [r]=19 [s]=31 [t]=20 [u]=22 [v]=47 [w]=17 [x]=45 [y]=21 [z]=44 [-]=12)
word() { local i; for ((i = 0; i < ${#1}; i++)); do key "${K[${1:i:1}]}"; done; }
opens() { word right; key 28; check "$1" until_ok 40 unlocked; }
win() { env PROBE_APP_ID=$1 PROBE_TITLE="$2" "${@:3}" "$ROOT/build/probe/window_probe" 100 >>"$O/probe.log" 2>&1 & }
with_super() { "$M" msg realkey 125 press >/dev/null; [ -z "${1:-}" ] || "$M" msg realkey "$1" >/dev/null; sleep 0.1; "$M" msg realkey 125 release >/dev/null; sleep 1; }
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
use() { mkdir -p "$XDG_CONFIG_HOME/stillwater"; echo "theme=$1" >"$XDG_CONFIG_HOME/stillwater/lock_screen.conf"; }
for c in systemctl wlopm; do
    printf '#!/bin/sh\necho "$*" >>"%s/%s.log"\n[ ! -e "%s/refuse" ]\n' "$O" $c "$O" >"$O/bin/$c"; chmod +x "$O/bin/$c"
done
[ -z "${DARK:-}" ] || "$M" msg plugin dark on >/dev/null || true
LIB

cat >"$tmp/look.sh" <<'LOOK'
. "$(dirname "$0")/lib.sh"
python3 "$ROOT/scripts/probe/mpris_player.py" "$O" >"$O/player.out" 2>&1 & pp=$!
sleep 1.5
check "it locks" ipc LOCK; sleep 1.2; shot look
check "the drawing program draws it" viewup
word hgr; sleep 0.8; shot typed
check "typing shows" differ look typed 500 700 440 130
click 839 775; shot shown; check "the eye shows the password" differ typed shown 600 750 180 50
click 839 775; shot hidden; check "and hides it" same typed hidden 600 750 180 50
key 28; sleep 0.9; shot wrong; check "wrong: it turns red" red look wrong; check "and stays locked" locked
sleep 2.5; move 1000 300; sleep 0.3; shot after; check "and comes back" same look after 0 420 1440 180
click 150 858; shot queue; check "the queue opens" differ after queue 28 600 336 150
click 150 772; shot folded; check "and folds" same after folded 28 600 336 150
click 296 796; sleep 0.5; shot paused; check "pause reaches the player" logged player Paused
check "its card stays" same after paused 40 768 56 56
click 296 796; sleep 0.5; check "play too" logged player Playing
key 163; sleep 0.5; shot next; check "the next key" logged player Next
dbus-send --session --print-reply --dest=org.mpris.MediaPlayer2.probe /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player.Pause >/dev/null; sleep 1; shot gone
check "paused elsewhere: the card goes" differ next gone 40 768 56 56
kill $pp; sleep 1; n=$(ticks); sleep 3; m=$(ticks); check "nothing is drawn at rest ($((m - n)) ticks)" test $((m - n)) -le 1
opens "the password unlocks"; check "and the drawing program ends" until_ok 20 viewgone
touch "$O/finished"
LOOK

cat >"$tmp/backlit.sh" <<'APPS'
. "$(dirname "$0")/lib.sh"
use backlit
win probe.notes "Secret plans"; P1=$!; win probe.mail "Inbox" PROBE_CLOSES=1; P2=$!; sleep 1.5
check "it locks" ipc LOCK; sleep 1.5; move 700 700; sleep 0.3; shot quiet
word hgr; sleep 0.6; shot typed; check "typing lights the numerals" differ quiet typed 60 150 480 640
key 28; sleep 0.9; shot wrong; check "a wrong password turns it red" red quiet wrong; check "and it stays locked" locked; sleep 2.5; move 700 700
click 1268 845; shot apps; check "the apps menu" differ quiet apps 1110 650 290 150
click 1250 720; sleep 0.3; check "closing all asks" kill -0 $P2; click 1250 720
check "the second click closes them" until_ok 30 not kill -0 $P2
check "one that refuses stays" kill -0 $P1
sleep 0.5; shot closed; check "and the count says so" differ quiet closed 1190 825 155 40
win probe.mail "Inbox" PROBE_CLOSES=1; sleep 1
click 1250 672; sleep 0.4; shot wants  # the menu is still open
word right; key 28; sleep 1.6; shot open
check "the password shows which" locked; check "by name" differ wants open 905 380 430 160
word x; sleep 0.3; check "a stray key doesn't unlock" locked
key 28; check "Enter unlocks" until_ok 30 unlocked
touch "$O/finished"
APPS

cat >"$tmp/power.sh" <<'POWER'
. "$(dirname "$0")/lib.sh"
"$M" msg plugin palette native | grep -q "plugin.session (Session)" && pass "the palette has a Session group" || fail "the palette has a Session group"
check "lock and stay awake" ipc LOCK_AWAKE
hold="$O/myshell/suspend-hold-lock"
sleep 1; shot awake
check "suspend is held by the lock" kill -0 "$(head -n1 "$hold")"
click 1389 849; shot menu
check "the button opens the menu" differ awake menu 1170 600 240 200
click 1300 712; check "restart asks first" not logged systemctl "--no-ask-password reboot"; shot ask
click 1300 712; check "and restarts at the second" logged systemctl "--no-ask-password reboot"
key 116; sleep 0.6; shot key
check "the power key opens it" differ awake key 1170 600 240 200
key 116; sleep 0.4; check "again: sleep" logged systemctl "--no-ask-password suspend"
touch "$O/refuse"; sleep 0.5; key 116; sleep 0.5; key 28; sleep 0.6; shot refused; rm "$O/refuse"
check "a refusal is said" differ awake refused 560 805 320 24
click 1389 849; click 1300 668; sleep 1; move 900 300; sleep 0.3
check "turn off the screen" logged wlopm "--off *"
check "input: on again" logged wlopm "--on *"
: >"$O/wlopm.log"; sleep 27; check "not dark before 30 s" not logged wlopm "--off *"
sleep 5; check "dark after 30 s alone" logged wlopm "--off *"
touch "$O/finished"
POWER

cat >"$tmp/switch.sh" <<'SWITCH'
. "$(dirname "$0")/lib.sh"
switched() { said "switch user: to the login screen" "$1"; }
win probe.notes "Secret plans"; sleep 1.5
"$M" msg plugin session menu >/dev/null; sleep 0.8; touch "$R/shots/shot"; sleep 0.6
key 106 28; check "the power menu's first tile switches" until_ok 20 switched 1
sleep 0.6; "$M" msg plugin session state >"$O/session.txt"; check "and it is gone" grep -q "session: idle" "$O/session.txt"
check "it locks" ipc LOCK; sleep 1.5; move 700 700; sleep 0.3; shot quiet
move 1290 845; sleep 0.4; shot over; check "the button is there" differ quiet over 1230 825 125 40
click 1290 845; check "a click switches" until_ok 20 switched 2
check "still locked" locked
touch "$O/finished"
SWITCH

cat >"$tmp/two.sh" <<'TWO'
. "$(dirname "$0")/lib.sh"
python3 -I - "$O/myshell-wm.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b"HELLO probe 0\nSET_SCALE 1.5\n"); s.recv(100)
PY
sleep 1; use backlit
check "it locks" ipc LOCK; sleep 1.5; check "the drawing program draws it" viewup
MAIN=$("$M" msg outputs | grep -o "headless[^ :\",]*" | grep -v headless-2 | head -1)
shot one-a "$MAIN"; shot two-a headless-2; word hgr; sleep 0.6; shot two-b headless-2; shot one-b "$MAIN"
check "typing lights the main monitor" differ one-a one-b 0 200 900 900
check "and the second one" differ two-a two-b 0 100 500 500
touch "$O/finished"
TWO

cat >"$tmp/faults.sh" <<'FAULTS'
. "$(dirname "$0")/lib.sh"
gone=0
over() { gone=$((gone + 1)); check "$1: the plain screen" until_ok 60 said "drawing is gone" $gone; check "$1: still locked" locked; }
begin() { ipc LOCK; sleep 1.2; check "$1: drawn" viewup; }
begin killed; click 839 775; word secr; shot killed-a; kill -9 $(view); over killed; sleep 0.3; shot killed
check "it looks different" differ killed-a killed 0 420 1440 180
sleep 1.2; check "started again" viewup; sleep 0.4; shot killed-b; check "with what was typed" same killed-a killed-b 0 100 1440 600
word et-leak; key 28; sleep 3; opens "killed: unlocks"
begin hung; word rig; kill -STOP $(view); over hung; word ht; key 28; check "hung: what was typed was kept: unlocks" until_ok 40 unlocked
begin escape; "$M" msg realkey 1 press >/dev/null; sleep 3.4; "$M" msg realkey 1 release >/dev/null; over escape; sleep 0.4; shot plain
word hgr; sleep 0.3; shot plain-typed; check "escape: typing shows" differ plain plain-typed 400 300 640 500
key 116; sleep 0.5; shot plain-menu; check "escape: the power menu" differ plain-typed plain-menu 900 400 540 480; key 1; sleep 0.3
key 28; sleep 0.9; shot plain-wrong; check "escape: a wrong password is said" differ plain plain-wrong 400 300 640 500; check "and stays locked" locked
sleep 2.5; check "it stays away for this lock" viewgone; opens "escape: unlocks"
use bad; mkdir -p "$HOME/.local/share/stillwater/lock-themes"; echo '{"format":1,"script":"x"}' >"$HOME/.local/share/stillwater/lock-themes/bad.json"
begin "no theme"; shot bad; check "no theme: drawn as Horizon" said "not a theme"; opens "no theme: unlocks"
mv "$STILLWATER_LOCK_VIEW" "$STILLWATER_LOCK_VIEW.off"
check "missing: it locks" ipc LOCK; sleep 1.5; shot missing; check "missing: the plain screen" same plain missing 0 700 600 200; opens "missing: unlocks"
mv "$STILLWATER_LOCK_VIEW.off" "$STILLWATER_LOCK_VIEW"
begin "back again"; opens "back again: unlocks"
check "what was typed is in no file or log" not grep -rlaF --exclude='*.sh' --exclude='*.so' --exclude='out.txt' "secret-leak" "$O" "$HOME"
touch "$O/finished"
FAULTS

cat >"$tmp/settings.sh" <<'SET'
. "$(dirname "$0")/lib.sh"
chose() { [ "$(grep ^theme= "$XDG_CONFIG_HOME/stillwater/lock_screen.conf" 2>/dev/null | tail -1)" = "$1" ]; }
mkdir -p "$HOME/.local/share/stillwater/lock-themes"
sed 's/"name": "Horizon"/"name": "Mine own"/' "$ROOT/crates/lock-view/themes/horizon.json" >"$HOME/.local/share/stillwater/lock-themes/mine.json"
"$ROOT/build/tools/settings/stillwater-settings" --page lock >"$O/settings.log" 2>&1 & sp=$!
sleep 4; shot look
click 1134 ${Y2:-240}; check "Use picks Backlit" until_ok 20 chose theme=backlit; sleep 0.6; shot used
click 1134 ${Y3:-312}; check "or one's own" until_ok 20 chose theme=mine; sleep 0.6; shot mine
ipc LOCK; sleep 1.3; shot locked; opens "unlocks"
click 1134 ${Y1:-168}; check "Horizon again" until_ok 20 not grep -q "^theme=[bm]" "$XDG_CONFIG_HOME/stillwater/lock_screen.conf"; shot back
kill $sp; touch "$O/finished"
SET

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

run() {  # NAME SECONDS [SIZE]
    ln -sfn "$view" "$tmp/view-$1"
    STILLWATER_LOCK_VIEW="$tmp/view-$1" MYSHELL_CORE_HEADLESS="${3:-1440x900}" "$root/scripts/headless-shell.sh" -n lock-$1 -t "$2" -s true -p "$plugin" -C "$tmp/seed" -- \
        "$tmp/$1.sh >/tmp/msc-lock-$1/out.txt 2>&1; \"\$MSC_BIN\" msg quit" >/dev/null 2>"$tmp/$1.err" || true
    rm -f /tmp/msc-lock-$1/myshell-core-plugin-*.so  # 240 MB each
}
all="look backlit power switch two faults settings superl corner"
want() { [[ " ${ONLY:-$all} " == *" $1 "* ]]; }
# Two at a time: each session's copy of the plugin takes 240 MB of /tmp.
(! want power || run power 80; ! want superl || run superl 40; ! want corner || run corner 40; ! want settings || run settings 60) &
(! want look || run look 60; ! want backlit || run backlit 60; ! want faults || run faults 110
 ! want switch || MYSHELL_CORE_HEADLESS_SHOTS="$tmp/shots" MYSHELL_TEST_PERSON=1 run switch 50; ! want two || MYSHELL_CORE_HEADLESS_EXTRA=1280x800@1.25 run two 50 2160x1350) &
wait
bad=0
for s in $all; do
    want $s || continue
    echo "--- $s"; cat "/tmp/msc-lock-$s/out.txt" "$tmp/$s.err" || true
    [ -e "/tmp/msc-lock-$s/finished" ] || { echo "FAIL the script didn't finish (/tmp/msc-lock-$s/core.log)"; bad=1; }
    if grep -aE "panicked|protocol error" "/tmp/msc-lock-$s/core.log" | grep -qv "src/server/mod.rs"; then  # (satellite, as the session ends)
        echo "FAIL core.log"; bad=1; fi
    ! grep -q "^FAIL" "/tmp/msc-lock-$s/out.txt" || bad=1
done
exit $bad
