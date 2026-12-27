#!/usr/bin/env bash
# Tidebar's own popouts (packages/tidebar src/popouts.rs), headless (docs/plugins.md "Bars that draw their
# popouts"): PASS/FAIL lines and screenshots in /tmp/msc-tidepop*/. Two runs side by side: the control panel
# (a private PipeWire with two made-up outputs, no hardware; a fake backlight), and the calendar and what
# plays (a made-up player on the run's own bus, a feed served on localhost).
# Each opens from the bar in the plugin's drawing; a click, drag or the wheel does what it says; an action
# with no input behind it is refused; without its permissions the built-in one opens instead.
# A third (`timers`, under a real myshell-settingsd): a settings timer's icon on the clock, the calendar's list of running
# timers and its cancel; the desktop's Home slot.
#   scripts/probe/plugin_tidebar_popouts.sh [PLUGIN.so]        DARK=1: the dark theme; ONLY=control|media|timers
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.example.tidebar/shell.wasm" ] || { echo "no $pkgs/dev.example.tidebar (packages/tidebar/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/control/wireplumber/wireplumber.conf.d" "$seed/control/pipewire/pipewire.conf.d" "$seed/media" "$seed/bl"
echo 1000 >"$seed/bl/max_brightness"; echo 400 >"$seed/bl/brightness"
# The sound server's session manager may not look at this machine's devices at all.
cat >"$seed/control/wireplumber/wireplumber.conf.d/probe.conf" <<'C'
wireplumber.profiles = { main = { hardware.audio = disabled, hardware.bluetooth = disabled, hardware.video-capture = disabled } }
C
cat >"$seed/control/pipewire/pipewire.conf.d/probe.conf" <<'C'
context.objects = [
  { factory = adapter args = { factory.name = support.null-audio-sink node.name = probe-a node.description = "Harbour speakers" media.class = Audio/Sink object.linger = true audio.position = [ FL FR ] priority.session = 1010 } }
  { factory = adapter args = { factory.name = support.null-audio-sink node.name = probe-b node.description = "Night headphones" media.class = Audio/Sink object.linger = true audio.position = [ FL FR ] priority.session = 1000 } }
]
C
cp "$root/scripts/probe/mpris_player.py" "$seed/media/player.py"
python3 - "$seed/media/feed.ics" <<'P'
import sys, datetime as d
t = d.date.today(); f = "%Y%m%d"
ev = [("Harbour walk", f"DTSTART:{t:{f}}T091500\nDTEND:{t:{f}}T103000"), ("Tide tables due", f"DTSTART;VALUE=DATE:{t:{f}}\nDTEND;VALUE=DATE:{t + d.timedelta(1):{f}}"),
      ("Ferry", f"DTSTART:{t + d.timedelta(1):{f}}T180000\nDTEND:{t + d.timedelta(1):{f}}T190000")]
open(sys.argv[1], "w").write("BEGIN:VCALENDAR\nVERSION:2.0\n" + "".join(f"BEGIN:VEVENT\nUID:{i}\nSUMMARY:{n}\n{w}\nEND:VEVENT\n" for i, (n, w) in enumerate(ev)) + "END:VCALENDAR\n")
P

cat >"$seed/common.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
pop() { q pkg run dev.example.tidebar/popout; }
shot() { sleep 0.3; touch $run/shots/shot; sleep 0.9; for f in $run/shots/*.png; do mv "$f" "$run/$1.png"; done; }
centre() { q skiabar target "$1" | { read -r x y w h && echo $((x + w / 2)) $((y + h / 2)); }; }
move() { "$MSC_BIN" msg pointer "$@" >/dev/null; }
click() { move $1 $2; sleep 0.15; move $1 $2 press; sleep 0.08; move $1 $2 release; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $(head -c 700 <<<"$3")"; fi; }
# Where the popout lies on the screen, and its spot NAME there (the plugin reports its own coordinates).
spot() {
    local b s; b=$(q pkg popout | sed -E 's/.* at ([0-9-]+)[0-9.]*,([0-9-]+).*/\1 \2/'); s=$(pop | grep -oE "(^| )$1=[0-9-]+,[0-9-]+" | tail -1 | sed 's/.*=//')
    read -r px py <<<"$b"; echo $((px + ${s%,*})) $((py + ${s#*,}))
}
on() { click $(spot "$1"); sleep 0.5; }
open() { click $(centre "$1"); sleep 1.2; }
start() {
    mkdir -p "$HOME/.local/share/stillwater/plugins"; cp -r $pkgs/dev.example.tidebar "$HOME/.local/share/stillwater/plugins/"
    for i in $(seq 60); do q pkg list 2>/dev/null | grep -q tidebar && break; sleep 0.5; done
    [ -z "${DARK:-}" ] || q dark on >/dev/null
    q pkg enable dev.example.tidebar; q barstyle ext-dev-example-tidebar-tide
    for i in $(seq 20); do q pkg run dev.example.tidebar/state | grep -q 'draws=true' && break; sleep 0.5; done; sleep 1
}
revoke() {
    python3 -I - "$XDG_CONFIG_HOME/stillwater/plugins.json" "$1" <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); p = j["enabled"]["dev.example.tidebar"]["permissions"]
j["enabled"]["dev.example.tidebar"]["permissions"] = [x for x in p if x != sys.argv[2]]
json.dump(j, open(sys.argv[1], "w"))
PY
    sleep 2.5
}
EOS

cat >"$seed/control/drive.sh" <<'EOS'
pipewire >$run/pipewire.log 2>&1 & sleep 0.5; wireplumber >$run/wireplumber.log 2>&1 & pipewire-pulse >$run/pulse.log 2>&1 &
start
has "an action nobody asked for is refused" 'unasked: false' "$(q pkg run dev.example.tidebar/unasked)"
open status:audio; has "a status icon opens the control panel at its tab" '^control audio' "$(pop)"
on tab/overview; s=$(pop)
has "the control panel is the plugin's" '^control overview' "$s"
has "it has the sound and the screen" 'volume=.*brightness=' "$s"
shot control
b0=$(cat $bl/brightness)
read -r x y < <(spot brightness); move $x $y; sleep 0.2; "$MSC_BIN" msg axis -60 -120 wheel >/dev/null; sleep 0.8
has "the wheel changes the screen's brightness" 'brightness.* done' "$(pop)"
[ "$(cat $bl/brightness)" != "$b0" ] && echo "PASS the backlight moved" || echo "FAIL the backlight stayed at $b0"
read -r x y < <(spot volume); move $x $y; sleep 0.1; move $x $y press; for d in 5 15 25 35; do move $x $((y - d)); sleep 0.05; done; move $x $((y - 35)) release; sleep 0.5
has "a drag fills the sound's tank" 'volume [0-9]+ done' "$(pop)"
on volume/button; has "its glyph mutes" 'mute 1 done' "$(pop)"
shot muted
on volume/button; has "and back" 'mute 0 done' "$(pop)"
on tab/audio; s=$(pop)
has "the audio tab, with both outputs" '^control audio' "$s"; has "outputs" 'output/Night headphones=' "$s"
shot audio
on "output/Night headphones"; sleep 0.5; has "another output is taken" 'output 0 done' "$(pop)"
for t in wifi bluetooth battery; do on tab/$t; has "the $t tab" "^control $t" "$(pop)"; shot $t; done
s=$(pop); tail -1 <<<"$s"
"$MSC_BIN" msg key 0xff1b; sleep 0.8; has "Escape closes it" '^closed' "$(pop)"
q reload >/dev/null; sleep 1; for i in $(seq 20); do q pkg run dev.example.tidebar/state 2>/dev/null | grep -q 'draws=true' && break; sleep 0.5; done
open status:audio; has "after a reload too" '^control audio' "$(pop)"
"$MSC_BIN" msg key 0xff1b; sleep 0.5
revoke system.control
open status:audio; has "without the permission it isn't the plugin's" 'closed|^$|^ *$' "$(pop | head -1)"
shot builtin
EOS
cat >"$seed/media/drive.sh" <<'EOS'
cd $run/config; python3 -u -I -m http.server 0 --bind 127.0.0.1 >$run/http.log 2>&1 & http=$!
for i in $(seq 20); do port=$(grep -oE 'port [0-9]+' $run/http.log | head -1 | cut -d' ' -f2); [ -n "$port" ] && break; sleep 0.1; done
d="$HOME/.local/share/MyShell/TelemetryService"; mkdir -p "$d"
echo "[{\"id\":1,\"name\":\"Probe\",\"url\":\"http://127.0.0.1:$port/feed.ics\",\"color\":\"#c0563a\",\"enabled\":true}]" >"$d/calendar_feeds.json"
python3 $run/config/player.py $run >$run/player.out 2>&1 & player=$!
# (The calendar's reader looks at its file every 30 s: a reload reads it now.)
for i in $(seq 40); do q status >/dev/null 2>&1 && break; sleep 0.25; done; q reload >/dev/null; sleep 1
start; sleep 1
open clock; s=$(pop)
has "the calendar is the plugin's" "^calendar $(date +%Y-%m) " "$s"; has "it has the feed's events" 'events [1-9]' "$s"
shot calendar
on next; has "the next month" "^calendar $(date -d "$(date +%Y-%m-01) +1 month" +%Y-%m) " "$(pop)"
read -r x y < <(spot next); move $x $((y + 120)); "$MSC_BIN" msg axis 60 120 wheel >/dev/null; sleep 0.6
has "the wheel, one more" "^calendar $(date -d "$(date +%Y-%m-01) +2 month" +%Y-%m) " "$(pop)"
on today; "$MSC_BIN" msg key 0xff53; sleep 0.5
has "back to today, and the arrow key goes to tomorrow" "day \\($(date -d tomorrow +'%Y, %-m, %-d')\\)" "$(pop)"
shot tomorrow
tail -1 <<<"$(pop)"; "$MSC_BIN" msg key 0xff1b; sleep 0.7
q pkg run dev.example.tidebar/state | grep -iE 'media' | head -2
open media; s=$(pop)
has "what plays is the plugin's, with its cover" '^media players 1 cover true' "$s"
shot media
pop >/dev/null; sleep 3; tail -1 <<<"$(pop)"
on play-pause; has "pause reaches the player" 'Paused' "$(cat $run/player.log)"; shot paused
pop >/dev/null; sleep 3; has "paused, nothing is painted" 'frames=[0-3] ' "$(pop)"
on next; has "next" 'Next' "$(cat $run/player.log)"
on up-next; has "the one up next" 'GoTo' "$(cat $run/player.log)"
shot next
"$MSC_BIN" msg key 0xff1b; sleep 0.6
revoke calendar.read
open clock; has "without calendar.read it isn't the plugin's" '^closed|^$' "$(pop | head -1)"
shot builtin
kill $http $player
EOS
mkdir -p "$seed/timers"
cat >"$seed/timers/drive.sh" <<'EOS'
start; zenity --info --text=harbour >/dev/null 2>&1 & sleep 1.5
for i in $(seq 20); do q timers | grep -q '^setting' && break; sleep 0.5; done
q timers start doNotDisturb 1 +3600 >/dev/null; sleep 1
shot clock-timer
q timers start notificationBanners 0 +1800 >/dev/null; sleep 1
shot clock-timers
open clock; s=$(pop); has "the calendar lists both running timers" 'timers 2$' "$(head -1 <<<"$s")"
shot calendar-timer
on timer/0; sleep 1
has "its cancel is the plugin's, by a click" 'timer-cancel 0 done' "$(pop)"
has "one timer is gone" '^1$' "$(q timers | grep -c '^timer ' || true)"
has "and so is its row" 'timers 1$' "$(pop | head -1)"
on timer/0; sleep 1
has "the other is gone too" '^$' "$(q timers | grep '^timer ' || true)"
"$MSC_BIN" msg key 0xff1b; sleep 0.6
has "the desktop has its slot" '^[0-9]+ [0-9]+ [1-9]' "$(q skiabar target home)"
shot home-off
click $(centre home); sleep 1.5
shot home-on
EOS
one() {
    local run=/tmp/msc-tidepop-$1 shell=true; [ $1 = timers ] && shell="exec $root/build/tools/settingsd/stillwater-settingsd"; rm -rf "$run"; mkdir -p "$run"
    { echo '#!/bin/bash'; echo "run=$run pkgs=$pkgs bl=$seed/bl"; cat "$seed/common.sh"; echo 'mkdir -p $run/shots'; cat "$seed/$1/drive.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/$1.sh"
    MYSHELL_KBD_BACKLIGHT_DIR="$seed/bl" MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$seed/bl" MYSHELL_CORE_HEADLESS_SHOTS=$run/shots \
        "$root/scripts/headless-shell.sh" -t 60 -p "$plugin" -n "tidepop-$1" -C "$seed/$1" ${shell:+-s "$shell"} -- "bash $seed/$1.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-control media timers}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-control media timers}; do echo "== $r"; cat "/tmp/msc-tidepop-$r/answers.txt"; grep -qx finished "/tmp/msc-tidepop-$r/answers.txt" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }; grep -q '^FAIL' "/tmp/msc-tidepop-$r/answers.txt" && rc=1; done
exit $rc
