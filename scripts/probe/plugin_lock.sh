#!/usr/bin/env bash
# A plugin's lock screen (docs/plugins.md "Lock screens"): Backlit clock (packages/backlit, built by its build.sh),
# headless. Sessions, two at a time; ONLY=name runs one:
#   look     the picture, a key's light, the eye, a wrong password, the media card (play, seek, queue), the power menu
#   apps     the count of apps, closing them, which they are past the password; unlock
#   switch   where there is a login screen to go to: "Switch user" beside the power button, the count of apps beside that,
#            and the desktop's power menu with it
#   two      two monitors at 1.5 and 1.25: a frame on each, typing
#   faults   a plugin that crashes, hangs, is slow, a hostile one (what it saw is in no file); Escape held:
#            the built-in look, still locked, what was typed kept; a package that isn't turned on
#   settings Settings > Lock screen: Allow, Use, the plugin turned off while in use, Horizon again
#   install  Backlitclock.swplugin through the installer, "Use this lock screen"
#   speed    (only when asked) the time to lock, Horizon and Backlit, and a frame's, at SIZE (3840x2160)
# The right password is a stand-in's (developer builds only: STILLWATER_LOCK_TEST_PASSWORD).
# PASS/FAIL lines; pictures in /tmp/msc-plock-<session>/.   DARK=1 the dark theme, THEME=app_theme.json
#   scripts/probe/plugin_lock.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
build="${BUILD:-$root/build}"  # the lock and its view from another build (BUILD=build/fast, optimized: for speed)
export MYSHELL_LOCK_BIN="$build/tools/lock/stillwater-lock"
export STILLWATER_LOCK_VIEW="$build/tools/lock-view/stillwater-lock-view"
export STILLWATER_LOCK_TEST_PASSWORD="right"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.stillwater.backlit/lock.wasm" ] || { echo "no $pkgs/dev.stillwater.backlit (packages/backlit/build.sh)" >&2; exit 1; }
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/seed/stillwater"
[ -z "${THEME:-}" ] || cp "$THEME" "$tmp/seed/stillwater/app_theme.json"
echo "screen=dev.stillwater.backlit/backlit" >"$tmp/seed/stillwater/lock_screen.conf"

cat >"$tmp/lib.sh" <<LIB
R="$tmp"; ROOT="$root"; PKG="\${PKG:-$pkgs}"
LIB
cat >>"$tmp/lib.sh" <<'LIB'
O="$XDG_RUNTIME_DIR"; M="$MSC_BIN"
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { local n="$1"; shift; if "$@"; then pass "$n"; else fail "$n"; fi; }
not() { ! "$@"; }
key() { local k; for k in "$@"; do "$M" msg realkey "$k" >/dev/null; sleep 0.05; done; }
move() { "$M" msg pointer "$1" "$2" >/dev/null; }
click() { move "$1" "$2"; sleep 0.15; "$M" msg pointer "$1" "$2" press >/dev/null; sleep 0.05; "$M" msg pointer "$1" "$2" release >/dev/null; sleep 0.35; }
shot() { timeout 5 grim ${2:+-o "$2"} "$O/$1.png"; }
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
locked() { [ "$(grep -ac "session locked" "$O/core.log")" -gt "$(grep -ac "session unlocked" "$O/core.log")" ]; }
until_ok() { local n="$1" i; shift; for i in $(seq "$n"); do "$@" && return 0; sleep 0.1; done; return 1; }
logged() { grep -qxF -- "$2" "$O/$1.log" 2>/dev/null; }
viewup() { pgrep -f "^$STILLWATER_LOCK_VIEW --fd" >/dev/null; }  # this session's: run() names it so
said() { grep -aqF -- "$1" "$O/core.log"; }
declare -A K=([a]=30 [b]=48 [c]=46 [d]=32 [e]=18 [f]=33 [g]=34 [h]=35 [i]=23 [j]=36 [k]=37 [l]=38 [m]=50 [n]=49 [o]=24
 [p]=25 [q]=16 [r]=19 [s]=31 [t]=20 [u]=22 [v]=47 [w]=17 [x]=45 [y]=21 [z]=44 [-]=12)
word() { local i; for ((i = 0; i < ${#1}; i++)); do key "${K[${1:i:1}]}"; done; }
unlocked() { ! locked; }
frames() { grep -ac "stillwater-lock-view: frame" "$O/core.log"; }
gone() { said "the plugin's lock screen is gone"; }
viewgone() { ! viewup; }
goodbye() { grep -aE "^stillwater-lock" "$O/core.log" | grep -v ": frame" | sort | uniq -c | sed 's/^/NOTE /'; }
win() { env PROBE_APP_ID=$1 PROBE_TITLE="$2" "${@:3}" "$ROOT/build/probe/window_probe" 100 >>"$O/probe.log" 2>&1 & }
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
for c in systemctl wlopm; do printf '#!/bin/sh\necho "$*" >>"%s/%s.log"\n' "$O" $c >"$O/bin/$c"; chmod +x "$O/bin/$c"; done
mkdir -p "$HOME/.local/share/stillwater/plugins"
cp -r "$PKG/${1:-dev.stillwater.backlit}" "$HOME/.local/share/stillwater/plugins/"
for i in $(seq 40); do "$M" msg plugin pkg list 2>/dev/null | grep -q backlit && break; sleep 0.25; done
[ -z "${DARK:-}" ] || "$M" msg plugin dark on >/dev/null || true
LIB

cat >"$tmp/look.sh" <<'LOOK'
. "$(dirname "$0")/lib.sh"
"$M" msg plugin pkg enable dev.stillwater.backlit
python3 "$ROOT/scripts/probe/mpris_player.py" "$O" >"$O/player.out" 2>&1 & pp=$!
win probe.notes "Secret plans"; win probe.mail "Inbox"; P2=$!; sleep 1.5
check "it locks" ipc LOCK
sleep 1.5; shot look
check "the plugin draws it" viewup
word hgr; sleep 0.1; shot typing; sleep 1.5; shot typed
check "a key lights the numerals" differ look typing 60 150 480 640
click 1245 377; sleep 0.3; shot eye; check "the eye shows it" differ typed eye 920 355 200 45
key 28; sleep 1.0; shot wrong; check "a wrong password turns it red" differ typed wrong 60 150 480 640; check "and it stays locked" locked
sleep 2.5
# What plays.
click 1305 501; check "next" until_ok 10 logged player Next
click 1121 547; check "a click on the line seeks" until_ok 10 grep -q "^SetPosition" "$O/player.log"
click 1255 501; check "pause" until_ok 10 logged player Paused
sleep 0.6; shot paused; check "the paused player stays" differ paused eye 1230 480 50 45
click 1255 501; check "and plays on" until_ok 10 logged player Playing
click 1120 573; sleep 0.6; shot queue; check "the queue opens" differ paused queue 905 600 430 60
click 1000 610; check "a click plays one of the queue" until_ok 10 grep -q "^GoTo" "$O/player.log"
click 1120 573; kill $pp; sleep 1; shot quiet; check "no player, no card" differ queue quiet 905 460 430 130
n=$(frames); sleep 3; check "nothing is drawn at rest ($(($(frames) - n)))" test "$(frames)" = "$n"
# The menus.
click 1384 845; shot power; check "the power menu" differ quiet power 1110 570 290 230
click 1250 693; sleep 0.2; shot asked; check "Restart asks" differ power asked 1110 670 290 45
check "once is not enough" not grep -q reboot "$O/systemctl.log"
click 1250 693; check "the second click restarts" until_ok 10 grep -q reboot "$O/systemctl.log"
click 1250 597; check "Sleep" until_ok 10 grep -q suspend "$O/systemctl.log"
goodbye
LOOK

cat >"$tmp/apps.sh" <<'APPS'
. "$(dirname "$0")/lib.sh"
"$M" msg plugin pkg enable dev.stillwater.backlit
C=PROBE_CLOSES=1
win probe.notes "Secret plans"; P1=$!; win probe.mail "Inbox" $C; P2=$!; sleep 1.5
check "it locks" ipc LOCK; sleep 1.5; move 700 700; sleep 0.3; shot quiet
click 1268 845; shot apps; check "the apps menu" differ quiet apps 1110 650 290 150
click 1250 720; sleep 0.3; check "closing all asks" kill -0 $P2; click 1250 720
check "the second click closes them" until_ok 30 not kill -0 $P2
check "one that refuses stays" kill -0 $P1
sleep 0.5; shot closed; check "and the count says so" differ quiet closed 1190 825 155 40
win probe.mail "Inbox" $C; P2=$!; sleep 1
click 1250 672; sleep 0.4; shot wants  # the menu is still open
word right; key 28; sleep 1.6; shot open
check "the password shows which" locked; check "by name" differ wants open 905 380 430 160
word x; sleep 0.3; check "a stray key doesn't unlock" locked
touch "$O/open"; key 28; check "Enter unlocks" until_ok 30 unlocked
check "the view ends" until_ok 20 viewgone; sleep 0.6; shot desk
ipc LOCK; sleep 1.2; word right; key 28; check "the password unlocks" until_ok 30 unlocked
goodbye
APPS

cat >"$tmp/switch.sh" <<'SWITCH'
. "$(dirname "$0")/lib.sh"
switched() { [ "$(grep -ac "switch user: to the login screen" "$O/core.log")" = "$1" ]; }
"$M" msg plugin pkg enable dev.stillwater.backlit
win probe.notes "Secret plans"; win probe.mail "Inbox"; sleep 1.5
"$M" msg plugin session menu >/dev/null; sleep 0.8; touch "$R/shots/shot"; sleep 0.6
key 106 28; check "the power menu's first tile switches" until_ok 20 switched 1
sleep 0.6; "$M" msg plugin session state >"$O/session.txt"; check "and it is gone" grep -q "session: idle" "$O/session.txt"
check "it locks" ipc LOCK; sleep 1.5; move 700 700; sleep 0.3; shot quiet
move 1290 845; sleep 0.4; shot over; check "the button is there" differ quiet over 1230 825 125 40
click 1290 845; check "a click switches" until_ok 20 switched 2
check "still locked" locked
click 1130 845; shot apps; check "the count of apps beside it" differ quiet apps 1110 650 290 150
goodbye
SWITCH

cat >"$tmp/two.sh" <<'TWO'
. "$(dirname "$0")/lib.sh"
python3 -I - "$O/myshell-wm.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b"HELLO probe 0\nSET_SCALE 1.5\n"); s.recv(100)
PY
sleep 1
"$M" msg plugin pkg enable dev.stillwater.backlit; sleep 0.5
check "it locks" ipc LOCK; sleep 1.5
check "the plugin draws it" viewup
MAIN=$("$M" msg outputs | grep -o "headless[^ :\",]*" | grep -v headless-2 | head -1)
shot one-a "$MAIN"; shot two-a headless-2; word hgr; sleep 0.1; shot two-b headless-2; shot one-b "$MAIN"
check "typing lights the second monitor too" differ two-a two-b 0 100 500 500
goodbye
TWO

cat >"$tmp/faults.sh" <<'FAULTS'
. "$(dirname "$0")/lib.sh"
check "not turned on: the built-in look locks" ipc LOCK; check "and no plugin runs" until_ok 40 viewgone
word crash; key 28; check "unlocks" until_ok 30 unlocked
"$M" msg plugin pkg enable dev.stillwater.backlit; sleep 0.5
strike() {  # WORD: typed with the eye open
    ipc LOCK; sleep 1.3; check "$1: the plugin draws it" viewup
    word "${1:0:1}"; click 1245 "$EYE"; sleep 0.2; word "${1:1}"; }
over() { check "$1: the built-in look" until_ok 80 viewgone; sleep 1; shot "$1"; check "$1: still locked" locked; }
EYE=455
strike crash; over crash
key 28; check "what was typed was kept: Enter unlocks" until_ok 30 unlocked
strike hang; over hang
key 1; word crash; key 28; check "hang: unlocks" until_ok 30 unlocked
strike slow; over slow
key 1; word crash; key 28; check "slow: unlocks" until_ok 30 unlocked
ipc LOCK; sleep 1.3; check "Escape: the plugin draws it" viewup
"$M" msg realkey 1 press >/dev/null 2>&1 || true; sleep 3.4; "$M" msg realkey 1 release >/dev/null 2>&1 || true
over escape; word crash; key 28; check "escape: unlocks" until_ok 30 unlocked
strike secret-leak; sleep 0.8; shot hostile
check "hostile: every way out refused (green)" python3 -I -c "
from PIL import Image; import sys
r, g, b = Image.open('$O/hostile.png').convert('RGB').resize((1, 1), 4, (0, 0, 600, 900)).getpixel((0, 0)); sys.exit(not g > r + 10)"
key 1; sleep 0.3; word crash; key 28; check "hostile: unlocks" until_ok 30 unlocked
sleep 0.5
check "what was typed is in no file or log" not grep -rlaE --exclude='*.sh' --exclude='*.wasm' --exclude='*.so' --exclude='out.txt' --exclude='*.cwasm' "secret-leak|the text was" "$O"
goodbye
FAULTS
cat >"$tmp/settings.sh" <<'SET'
. "$(dirname "$0")/lib.sh"
conf() { cat "$XDG_CONFIG_HOME/stillwater/lock_screen.conf" 2>/dev/null; }
chose() { [ "$(conf | grep ^screen= | tail -1)" = "$1" ]; }
rm -f "$XDG_CONFIG_HOME/stillwater/lock_screen.conf"
"$ROOT/build/tools/settings/stillwater-settings" --page lock >"$O/settings.log" 2>&1 & sp=$!
sleep 4; "$M" msg plugin windows >"$O/windows.txt" 2>&1 || true; shot look
click 1134 240; sleep 1; shot consent
click 1090 504; sleep 1.5; shot allowed; "$M" msg plugin pkg list
kill $sp; wait $sp 2>/dev/null; sleep 1; "$ROOT/build/tools/settings/stillwater-settings" --page lock >>"$O/settings.log" 2>&1 & sp=$!; sleep 3; shot on
click 1134 240; check "Use picks it" until_ok 20 chose screen=dev.stillwater.backlit/backlit; sleep 0.6; shot used
ipc LOCK; sleep 1.3; check "the plugin draws the lock" viewup; word right; key 28; check "unlocks" until_ok 30 unlocked
"$M" msg plugin pkg disable dev.stillwater.backlit; sleep 1.5; shot off
ipc LOCK; sleep 1.3; check "turned off while in use: Horizon" not viewup; word right; key 28; check "unlocks" until_ok 30 unlocked
click 1138 168; sleep 0.6; check "Use picks Horizon again" not grep -q "^screen=." "$XDG_CONFIG_HOME/stillwater/lock_screen.conf"; shot back
kill $sp; goodbye
SET

cat >"$tmp/install.sh" <<'INST'
. "$(dirname "$0")/lib.sh"
rm -rf "$XDG_CONFIG_HOME/stillwater/lock_screen.conf" "$HOME/.local/share/stillwater/plugins/dev.stillwater.backlit"
"$ROOT/build/tools/app-host/stillwater-app" --install "$PKG/Backlitclock.swplugin" >"$O/installer.log" 2>&1 & ip=$!
sleep 4; shot review
click 883 721; sleep 2; shot done
click 883 721; sleep 0.5
check "Use this lock screen" grep -q "^screen=dev.stillwater.backlit/backlit" "$XDG_CONFIG_HOME/stillwater/lock_screen.conf"
ipc LOCK; sleep 1.6; check "the plugin draws the lock" viewup; shot locked; word right; key 28; check "unlocks" until_ok 30 unlocked
goodbye
INST

cat >"$tmp/speed.sh" <<'SPEED'
. "$(dirname "$0")/lib.sh"
covered() { [ "$(grep -ac "lock covers the screen" "$O/core.log")" -ge "$1" ]; }
"$M" msg plugin pkg enable dev.stillwater.backlit; sleep 0.5
conf="$XDG_CONFIG_HOME/stillwater/lock_screen.conf"
for i in 1 2 3 4 5 6; do
    if [ $((i % 2)) = 1 ]; then : >"$conf"; w=Horizon; else echo "screen=dev.stillwater.backlit/backlit" >"$conf"; w=Backlit; fi
    a=$(date +%s%N); ipc LOCK; for t in $(seq 300); do covered $i && break; sleep 0.01; done
    echo "NOTE $w: $((($(date +%s%N) - a) / 1000000)) ms from the command to covered"
    sleep 1.2; f=$(frames); word hgr; sleep 1; key 1; word right; key 28; until_ok 30 unlocked || fail unlock; sleep 1
done
grep -a "lock-view: frame" "$O/core.log" | awk '{print $3}' | sort -n | awk '{a[NR]=$1} END {print "NOTE frames: " NR ", ms at 50% " a[int(NR*.5)] ", 95% " a[int(NR*.95)] ", most " a[NR]}'
goodbye
SPEED
chmod +x "$tmp"/*.sh
run() {  # NAME SECONDS SIZE PACKAGES
    ln -sfn "$STILLWATER_LOCK_VIEW" "$tmp/view-$1"
    STILLWATER_LOCK_VIEW="$tmp/view-$1" \
    MYSHELL_CORE_HEADLESS="$3" "$root/scripts/headless-shell.sh" -n plock-$1 -t "$2" -s true -p "$plugin" -C "$tmp/seed" -- \
        "PKG=$4 $tmp/$1.sh >/tmp/msc-plock-$1/out.txt 2>&1; \"\$MSC_BIN\" msg quit" >/dev/null 2>"$tmp/$1.err" || true
    rm -f /tmp/msc-plock-$1/myshell-core-plugin-*.so  # 240 MB each
}
want() { [ -z "${ONLY:-}" ] && [ "$1" != speed ] || [ "${ONLY:-}" = "$1" ]; }
(! want look || STILLWATER_LOCK_VIEW_PROFILE=1 run look 100 1440x900 "$pkgs") &
(! want apps || run apps 100 1440x900 "$pkgs") &
wait
(! want switch || { mkdir -p "$tmp/shots"; MYSHELL_CORE_HEADLESS_SHOTS="$tmp/shots" MYSHELL_TEST_PERSON=1 run switch 60 1440x900 "$pkgs"; cp "$tmp"/shots/*.png /tmp/msc-plock-switch/ 2>/dev/null; }) &
(! want faults || { [ -f "$pkgs-faults/dev.stillwater.backlit/lock.wasm" ] || FEATURES=faults "$root/packages/backlit/build.sh" "$pkgs-faults" >/dev/null
    STILLWATER_LOCK_TEST_PASSWORD=crash run faults 120 1440x900 "$pkgs-faults"; }) &
(! want two || MYSHELL_CORE_HEADLESS_EXTRA=1280x800@1.25 run two 60 2160x1350 "$pkgs") &
wait
(! want settings || run settings 80 1440x900 "$pkgs") &
(! want install || run install 60 1440x900 "$pkgs") &
wait
[ "${ONLY:-}" != speed ] || STILLWATER_LOCK_VIEW_PROFILE=1 run speed 100 "${SIZE:-3840x2160}" "$pkgs"
bad=0
for s in look apps switch two faults settings install speed; do
    want $s || continue
    echo "== $s"; cat /tmp/msc-plock-$s/out.txt || bad=1
    ! grep -q "^FAIL" /tmp/msc-plock-$s/out.txt || bad=1
done
exit $bad
