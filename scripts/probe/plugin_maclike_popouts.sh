#!/usr/bin/env bash
# Mac-like's own popouts, menus and window animation (packages/maclike src/{popouts,panels,apps,flight}.rs), headless: PASS/FAIL lines and
# pictures in /tmp/msc-macpop-<part>/ (-dark/). The runs go side by side, each about a minute.
#   [DARK=1] [ONLY="control panels launcher menus notes motion"] scripts/probe/plugin_maclike_popouts.sh [PLUGIN.so]
#   control  the control centre on a private PipeWire and a fake backlight: under its button, as high as its page, levels, pages
#   panels   the calendar with a feed, what plays, a timer
#   launcher over the dock: search, keys, an app's menu, the floating dock held out
#   menus    a window's and a tray icon's, by their icon; what they do
#   notes    the notifications
#   motion   a window into the dock and back, popouts out of their button, with the dock floating too; without the permission
# Build first: packages/maclike/build.sh, scripts/probe/build.sh.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.example.maclike/shell.wasm" ] || { echo "no $pkgs/dev.example.maclike (packages/maclike/build.sh)" >&2; exit 1; }
[ -x "$root/build/probe/hosted_probe" ] || "$root/scripts/probe/build.sh" >/dev/null
seed="$(mktemp -d)"; trap 'rm -rf "$seed"' EXIT
other="$root/scripts/probe/plugin_tidebar_popouts.sh" desk="$root/scripts/probe/plugin_tidebar_desk.sh"
mine() { sed -e 's/dev\.example\.tidebar/dev.example.maclike/g; s/ext-dev-example-tidebar-tide/ext-dev-example-maclike-dock/; s/grep -q tidebar/grep -q maclike/'; }
# The helpers, the sound server's settings and the feed are Tidebar's probes'.
sed -n "/common.sh\" <<'EOS'/,/^EOS/p" "$other" | sed '1d;$d' | mine >"$seed/common.sh"
sed -n "/common.sh\" <<'EOS'/,/^EOS/p" "$desk" | sed '1d;$d' | mine >>"$seed/common.sh"
for p in control panels launcher menus notes motion; do mkdir -p "$seed/$p/MyShell"; cp "$root/data/defaults/TelemetryService.conf" "$seed/$p/MyShell/"; done
mkdir -p "$seed/bl"; echo 1000 >"$seed/bl/max_brightness"; echo 400 >"$seed/bl/brightness"
sed -n '/^mkdir -p "\$seed\/control\/wireplumber/p; /^# The sound server/,/^P$/p' "$other" | sed 's/\$seed\/media/$seed\/panels/g; /^cp /d; s/^python3 - /mkdir -p "$seed\/panels"; python3 - /' >"$seed/files.sh"; . "$seed/files.sh"
cp "$root/data/defaults/TelemetryService.conf" "$seed/control/MyShell/"
cat >>"$seed/common.sh" <<'EOS'
state() { q pkg run dev.example.maclike/state; }
flight() { q pkg run dev.example.maclike/flight; }
card() { q pkg popout | grep -oE '[0-9]+x[0-9]+ at [0-9.-]+,[0-9.-]+|at [0-9.-]+,[0-9.-]+.*'; }
ask() { python3 -I -c 'import os, socket, sys; s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall((" ".join(sys.argv[1:]) + "\n").encode()); s.settimeout(0.1)
try: s.recv(4096)
except TimeoutError: pass' "$@"; }
wins() { q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2; }
text() { seq 1 60 | sed 's/.*/&  The ferry leaves the harbour at a quarter past, wind and tide allowing./' >$run/text.txt; local n=$(wins | wc -l); zenity --text-info --title="$1" --filename=$run/text.txt --width=700 --height=480 >/dev/null 2>&1 & for i in $(seq 40); do [ "$(wins | wc -l)" -gt "$n" ] && break; sleep 0.25; done; sleep 1; }
snap() { touch $run/shots/shot; for i in $(seq 40); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.25; for f in $run/shots/*.png; do mv "$f" "$run/$1.png"; done; }
EOS
cat >"$seed/control.sh" <<'EOS'
pipewire >$run/pipewire.log 2>&1 & sleep 0.5; wireplumber >$run/wireplumber.log 2>&1 & pipewire-pulse >$run/pulse.log 2>&1 &
start; text "Harbour times"
open status:audio; has "a status icon opens the plugin's own, at its page" '^control audio' "$(pop)"; echo "card $(q pkg popout)"; shot audio
on "output/Night headphones"; sleep 0.5; has "another output is taken" 'output 0 done' "$(pop)"
on back; s=$(pop); has "back to the control centre" '^control overview' "$s"; has "with the sound and the screen" 'brightness=.*volume=' "$s"; echo "card $(q pkg popout)"; shot control
b0=$(cat $bl/brightness); read -r x y < <(spot brightness); move $x $y; sleep 0.2; "$MSC_BIN" msg axis -60 -120 wheel >/dev/null; sleep 0.8
has "the wheel changes the brightness" 'brightness.* done' "$(pop)"; has "the backlight moved from $b0" '^yes' "$([ "$(cat $bl/brightness)" != "$b0" ] && echo yes)"
read -r x y < <(spot volume); move $x $y press; for d in 5 15 25 35; do move $((x + d)) $y; sleep 0.05; done; move $((x + 35)) $y release; sleep 0.5; has "a drag sets the volume" 'volume [0-9]+ done' "$(pop)"
on do-not-disturb; has "do not disturb" 'do-not-disturb 1 done' "$(pop)"; shot quiet; on do-not-disturb
on page/Sound; has "the way to its page" '^control audio' "$(pop)"; on mute; has "mute" 'mute 1 done' "$(pop)"; key 0xff1b; sleep 0.4; has "Escape closes it" '^closed' "$(pop)"
b=$(q skiabar target status:battery); if [ -n "$b" ]; then open status:battery; s=$(pop); has "the battery's page is only as high as it is" '^control battery high (1|2)[0-9][0-9]$' "$s"; echo "card $(q pkg popout)"; shot battery; key 0xff1b; sleep 0.4; fi
open status:audio; pop >/dev/null; sleep 2; has "at rest nothing is painted" 'frames=[0-2] ' "$(pop)"; on settings; has "its last line opens Settings" 'settings 0 done' "$(pop)"; key 0xff1b; sleep 0.4
open status:audio; on back; on power; sleep 0.6; has "power opens the system's own menu" 'session: menu' "$(q session)"; key 0xff1b; sleep 0.4
has "an action nobody asked for is refused" 'unasked: false' "$(q pkg run dev.example.maclike/unasked)"
revoke system.control; open status:audio; has "without the permission it isn't the plugin's" '^closed|^$' "$(pop | head -1)"; shot builtin
EOS
cat >"$seed/panels.sh" <<'EOS'
cd $XDG_CONFIG_HOME || echo "FAIL no config folder"; python3 -u -I -m http.server 0 --bind 127.0.0.1 >$run/http.log 2>&1 &
for i in $(seq 20); do port=$(grep -oE 'port [0-9]+' $run/http.log | head -1 | cut -d' ' -f2); [ -n "$port" ] && break; sleep 0.1; done
d="$HOME/.local/share/MyShell/TelemetryService"; mkdir -p "$d"
echo "[{\"id\":1,\"name\":\"Probe\",\"url\":\"http://127.0.0.1:$port/feed.ics\",\"color\":\"#c0563a\",\"enabled\":true}]" >"$d/calendar_feeds.json"
python3 $scripts/mpris_player.py $run >$run/player.out 2>&1 &
q reload >/dev/null; sleep 1  # the feeds' list is read at the start, then only now and again
start; text "Harbour times"
open clock; s=$(pop); for i in $(seq 30); do grep -q "events [1-9]" <<<"$s" && break; sleep 0.2; s=$(pop); done; has "the calendar is the plugin's" "^calendar $(date +%Y-%m) " "$s"; has "with the feed's events" 'events [1-9]' "$s"; echo "card $(q pkg popout)"; shot calendar
on next; has "the next month" "^calendar $(date -d "$(date +%Y-%m-01) +1 month" +%Y-%m) " "$(pop)"; on today; key 0xff53; has "the arrow key: tomorrow" "day $(date -d tomorrow +%Y-%m-%d)" "$(pop)"; key 0xff1b; sleep 0.4
open media; s=$(pop); has "what plays is the plugin's, with its cover" '^media players 1 cover true' "$s"; has "and its button is lit" '^song .*open=true' "$(state)"; echo "card $(q pkg popout)"; shot media
x=$(q pkg popout | grep -oE 'at [0-9]+' | cut -d' ' -f2); has "centred under the song ($x)" '^yes' "$(read -r a b < <(centre media); [ $((x + 170 - 640)) -lt 4 ] && [ $((640 - x - 170)) -lt 4 ] && echo yes)"
on play-pause; has "pause reaches the player" 'Paused' "$(cat $run/player.log)"; pop >/dev/null; sleep 2; has "paused, nothing is painted" 'frames=[0-3] ' "$(pop)"
on next; has "next" 'Next' "$(cat $run/player.log)"; on up-next; has "the one up next" 'GoTo' "$(cat $run/player.log)"; key 0xff1b; sleep 0.4
q timers start doNotDisturb 1 +3600 >/dev/null; sleep 1; w0=$(state | grep ^strip); shot timer; open clock; has "a timer is in the calendar" 'timers 1' "$(pop)"; shot timer-calendar; on timer/0; sleep 0.8; has "its cross ends it" 'timers 0' "$(pop)"; key 0xff1b; sleep 0.4
open status:battery; on back; sleep 0.4; shot control-playing; key 0xff1b
EOS
cat >"$seed/launcher.sh" <<'EOS'
app probe-harbour "Zz Harbour Viewer" "Chart viewer"; app probe-tide "Zz Tide Tables" "Almanac"
start; text "Harbour times"
open start; s=$(pop); has "the start button opens the plugin's launcher" '^launcher apps [1-9]' "$s"; c=$(q pkg popout); echo "card $c"; shot launcher
has "over the dock" '^yes' "$(python3 -I -c 'import re,sys; m = re.search(r"at (-?\d+)[\d.]*,(-?\d+)", sys.argv[1]); print("yes" if int(m[2]) + 560 <= 728 and abs(int(m[1]) + 340 - 640) < 120 else m[0])' "$c")"
type "zz har"; has "typing searches" "query 'zz har' shown 1 picked 'Zz Harbour Viewer'" "$(pop)"; shot search
key 0xff0d; has "Enter opens it" '^probe-harbour$' "$(ran)"; has "and the launcher closes" '^closed' "$(pop)"
open start; type "almanac"; has "by what it is" "picked 'Zz Tide Tables'" "$(pop)"; rclick $(spot "app/Zz Tide Tables"); sleep 0.7; s=$(pop); has "a right click: the app's menu" "menu menu 'Zz Tide Tables'" "$s"; shot menu
on "menu/Pinned here"; has "a switch keeps it" "menu menu" "$(pop)"; sleep 2; on "menu/Call the ferry"; has "the app's own action" '^probe-tide-ferry$' "$(ran)"
open start; has "it is a favourite now" 'pinned/Zz Tide Tables=' "$(pop)"; key 0xff54; key 0xff53; has "the arrows pick" "picked '[^']+'" "$(pop)"; pop >/dev/null; sleep 2; has "at rest nothing is painted" 'frames=[0-2] ' "$(pop)"; key 0xff1b; sleep 0.4; has "Escape closes it" '^closed' "$(pop)"
q barstyle float on; sleep 1.6; dock() { q barstyle | grep -oE 'floats (away|out)'; }; move 640 799; sleep 0.8; open start; move 640 200; sleep 0.9; has "it holds a floating dock out" 'floats out' "$(dock)"; shot floating; key 0xff1b; sleep 1.6; has "and lets it go" 'floats away' "$(dock)"
move 640 799; sleep 0.8; rclick $(centre win:$(wins | head -1)); sleep 0.8; has "a menu there" '^menu' "$(pop)"; move 640 200; sleep 0.9; has "holds it too" 'floats out' "$(dock)"; key 0xff1b; sleep 1.6; has "and lets it go" 'floats away' "$(dock)"
EOS
cat >"$seed/menus.sh" <<'EOS'
app probe-harbour "Zz Harbour Viewer" "Chart viewer"; start
$probes/hosted_probe 70 probe-harbour@0 >$run/hosted.log 2>&1 & python3 -u $scripts/sni_tray.py >$run/tray.log 2>&1 & sleep 2.5
win=$(wins | tail -1); rclick $(centre win:$win); sleep 0.9; s=$(pop); has "a right click in the dock: the plugin's menu" "^menu 'Zz Harbour Viewer'" "$s"; c=$(q pkg popout); echo "card $c"; shot window
has "over its icon, clear of the dock" '^yes' "$(read -r x y < <(centre win:$win); python3 -I -c 'import re,sys; m = re.search(r"at (-?\d+)[\d.]*,(-?\d+)", sys.argv[1]); print("yes" if abs(int(m[1]) + 125 - int(sys.argv[2])) < 6 else m[0])' "$c" $x)"
on "menu/Pinned to the bar"; sleep 1.5; has "a switch keeps it open" '^menu' "$(pop)"; shot switched; key 0xff1b; sleep 0.5
rclick $(centre win:$win); sleep 0.8; on "menu/Force stop"; sleep 0.6; has "force stop: the host asks, on its own card" '^closed' "$(pop)"; shot sure; key 0xff1b; sleep 0.5; has "Escape says no" "window $win " "$(q launches)"
rclick $(centre win:$win); sleep 0.8; on "menu/Minimize"; sleep 0.6; has "it minimizes" '[0-9]' "$(q skiabar target min:$win)"; rclick $(centre min:$win); sleep 0.8; has "and is offered back" 'menu/Restore=' "$(pop)"; on "menu/Call the ferry"; has "the app's own action" '^probe-harbour-ferry$' "$(ran)"
rclick $(centre home); sleep 0.8; has "the desktop's" 'menu/Show widgets=' "$(pop)"; key 0xff1b; sleep 0.5
found=; for i in $(state | grep ^strip | grep -oE 'Status=[0-9]+' | cut -d= -f2); do rclick $i 15; sleep 0.9; s=$(pop); if grep -q 'Quit Test Tray' <<<"$s"; then found=$i; break; fi; key 0xff1b; sleep 0.3; done
has "a tray icon's menu, on the strip" '^[0-9]+' "$found"; echo "card $(q pkg popout)"; shot tray; on "menu/Submenu"; s=$(pop); has "its submenu" 'page 1' "$s"; shot submenu; on "menu/Subitem Beta"; has "reaches the app" '32' "$(cat $run/tray.log)"; has "and closes it" '^closed' "$(pop)"
EOS
sed -n "/notes.sh\" <<'EOS'/,/^EOS/p" "$desk" | sed '1d;$d' | mine | sed 's/^start$/start; text "Harbour times"/' >"$seed/notes.sh"
cat >"$seed/motion.sh" <<'EOS'
start; text "Harbour times"; w=$(wins | tail -1); shot rest; flight >/dev/null
for at in 0.05 0.12 0.2 0.28; do ask MINIMIZE_WINDOW $w; sleep $at; snap down-$at; sleep 0.5; click $(centre min:$w); sleep $at; snap up-$at; sleep 0.6; done
move 640 300; sleep 0.8; s=$(flight); has "the plugin drew it going down and coming back" 'minimize frames=[1-9][0-9]+; restore frames=[1-9]' "$s"; echo "$s"; shot after
python3 - $run/rest.png $run/after.png <<'PY'
import sys
from PIL import Image, ImageChops
a, b = (Image.open(p).convert('RGB') for p in sys.argv[1:3])
box = (0, 34, a.width, a.height - 90); n = sum(ImageChops.difference(a.crop(box), b.crop(box)).convert('L').point(lambda v: 255 if v > 24 else 0).histogram()[255:])
print("PASS" if n < 1500 else "FAIL", "back as it was:", n, "pixels differ")
PY
click $(centre clock); sleep 0.1; snap pour-1; sleep 0.8; key 0xff1b; sleep 0.05; snap pour-back; sleep 0.5; has "a popout grows out of its button and goes back" 'popout open=[1-9][0-9]* close=[1-9]' "$(flight)"
flight >/dev/null; sleep 1; has "at rest no flight is drawn" 'minimize frames=0; restore frames=0; popout open=0 close=0' "$(flight)"
ask MINIMIZE_WINDOW $w; sleep 0.12; click $(centre min:$w); sleep 1; has "turned round on the way" '[0-9]' "$(q skiabar target win:$w)"
q barstyle float on; sleep 1.8; flight >/dev/null; ask MINIMIZE_WINDOW $w; sleep 0.25; snap floating-down; sleep 0.9; has "into a floating dock, that came out for it" 'minimize frames=[1-9]' "$(flight)"; shot floating-after
move 640 799; sleep 0.8; click $(centre min:$w); sleep 1; has "and back" '[0-9]' "$(q skiabar target win:$w)"; q barstyle float off; sleep 1
q barstyle shrink on; flight >/dev/null; ask MINIMIZE_WINDOW $w; sleep 0.1; snap shrink-1; sleep 1.2; has "told to shrink to their icon, windows go the host's way" 'minimize frames=0' "$(flight)"; has "into its place" '[0-9]' "$(q skiabar target min:$w)"
click $(centre min:$w); sleep 0.1; snap shrink-back; sleep 1.2; has "and come back so" 'restore frames=0; ' "$(flight)"; has "there again" '[0-9]' "$(q skiabar target win:$w)"
q reload >/dev/null; sleep 2; ask MINIMIZE_WINDOW $w; sleep 1.2; has "kept over a reload" 'minimize frames=0' "$(flight)"; click $(centre min:$w); sleep 1.2; q barstyle shrink off; flight >/dev/null; ask MINIMIZE_WINDOW $w; sleep 1.2; has "off again: the bar's own" 'minimize frames=[1-9]' "$(flight)"; click $(centre min:$w); sleep 1
q pkg log dev.example.maclike | grep -iE 'takes|trap|error' && echo "FAIL its log" || echo "PASS its log has no complaint"
revoke windows.animate; flight >/dev/null; ask MINIMIZE_WINDOW $w; sleep 1.2; has "without the permission the host draws it" 'minimize frames=0' "$(flight)"; has "and it is minimized" '[0-9]' "$(q skiabar target min:$w)"
EOS
python3 -c "from PIL import Image; im = Image.new('RGB', (300, 200), (30, 90, 160)); im.paste((240, 160, 60), (90, 40, 210, 160)); im.save('$seed/pic.png')"
one() {
    local run=/tmp/msc-macpop-$1${DARK:+-dark} shell=true; [ $1 != panels ] || shell="exec $root/build/tools/settingsd/stillwater-settingsd"; rm -rf "$run"; mkdir -p "$run/shots"; cp "$seed/pic.png" "$run/"
    { echo "run=$run pkgs=$pkgs probes=$root/build/probe scripts=$root/scripts/probe bl=$seed/bl DARK=${DARK:-}"; cat "$seed/common.sh" "$seed/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/$1.run.sh"
    MYSHELL_KBD_BACKLIGHT_DIR="$seed/bl" MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$seed/bl" MYSHELL_CORE_HEADLESS_SHOTS=$run/shots \
        "$root/scripts/headless-shell.sh" -t 88 -s "$shell" -p "$plugin" -n "macpop-run-$1${DARK:+-dark}" -C "$seed/$1" -- "bash $seed/$1.run.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
parts="${ONLY:-control panels launcher menus notes motion}"
for r in $parts; do one "$r" & done
wait
rc=0
for r in $parts; do
    f=/tmp/msc-macpop-$r${DARK:+-dark}/answers.txt; echo "== $r"; cat "$f"
    grep -qx finished "$f" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }
    ! grep -q '^FAIL' "$f" || rc=1
done
exit $rc
