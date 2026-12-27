#!/bin/bash
# The palette's settings timers against a real myshell-settingsd, headless: the
# plugin's link to it (msg plugin timers), a timer and a schedule made from the
# palette's card by keys only, and the daemon's file after. Screenshots after
# each step (timers-<n>.png in the run's folder).
#   scripts/probe/timers_ui.sh [PLUGIN.so]        PASS/FAIL lines; the pictures in /tmp/msc-tmrs/
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" tmrs 55 "exec $here/build/tools/settingsd/stillwater-settingsd" "$@"
run="$XDG_RUNTIME_DIR"
n=0
shot() { sleep "${1:-0.6}"; n=$((n + 1)); grim "$run/timers-$n.png" 2>/dev/null; echo "shot $n: $2"; }
key() { "$core" msg key "$@" >/dev/null; }
tap() { key "$1" "${2:-0}"; key "$1" "${2:-0}" release; }
typ() {
    local s="$1" i c
    for ((i = 0; i < ${#s}; i++)); do
        c="${s:i:1}"
        tap "$(printf '0x%x' "'$c")"
    done
}
# A query into the palette: typed, all selected, typed again (under load a late release
# can repeat a key: the second typing replaces whatever the first made).
q() { typ "$1"; tap 0x61 2; typ "$1"; sleep 0.3; }
python3 "$here/scripts/probe/palette_feed.py" 40 --caps >"$run/palette-feed.log" 2>&1 &
"$core" msg plugin skiabar on
sleep 6
echo "--- the plugin's view of the daemon:"
"$core" msg plugin timers
echo "--- a timer from msg: Do Not Disturb on for an hour"
"$core" msg plugin timers start doNotDisturb 1 +3600
sleep 0.5
r="$("$core" msg plugin timers)"; echo "$r" | grep -E "^timer|doNotDisturb"
has "a timer from msg" "^timer .*doNotDisturb On until" "$r"

echo "--- the card: timr ␣ dark ␣, then a window typed (Repeat turns on), Enter"
tap 0xffeb; sleep 2
q "timr"; tap 0x20; typ "dark"; tap 0x20; shot 1.0 "the card on Dark mode (Once)"
typ "light daily 7-18"; shot 0.6 "typed a window: Repeat, Light, every day 07:00 - 18:00"
tap 0xff0d; sleep 1
r="$("$core" msg plugin timers)"; echo "$r" | grep -E "^schedule"
has "a schedule by keys only" "^schedule .*darkMode Light, Every day 07:00 – 18:00$" "$r"

echo "--- the schedule from the palette: its card, Ctrl+N skips the next"
tap 0xffeb; sleep 2
q "timr"; tap 0x20; q "light"; shot 0.8 "the schedule's entry"
tap 0xff0d; shot 0.8 "the schedule's card"
tap 0x6e 2; sleep 1
r="$("$core" msg plugin timers)"; echo "$r" | grep -E "^schedule"
has "Ctrl+N skips the next" "^schedule .*skipping the next" "$r"

echo "--- the running DND timer: its card, Ctrl+K keeps it"
tap 0xffeb; sleep 2
q "timr"; tap 0x20; q "disturb"; tap 0x20; shot 0.8 "the running timer's card (Keep / End now)"
tap 0x6b 2; sleep 1
r="$("$core" msg plugin timers)"; echo "$r" | grep -E "^timer|doNotDisturb"
has "Ctrl+K keeps what the timer set" "^doNotDisturb .*On" "$r"; hasnt "and the timer is gone" "^timer .*doNotDisturb" "$r"

echo "--- Once with Ctrl+R off and on again: Screen dim to Never for 45m"
tap 0xffeb; sleep 2
q "timr"; tap 0x20; q "screen dim"; tap 0x20; tap 0x72 2; shot 0.6 "Ctrl+R: Repeat"; tap 0x72 2
typ "never 45m"; shot 0.6 "Never for 45m"
tap 0xff0d; sleep 1
r="$("$core" msg plugin timers)"; echo "$r" | grep -E "^timer"
has "never 45m" "^timer .*dimTimeout Never until" "$r"

echo "--- the daemon's file:"
cat "$XDG_CONFIG_HOME/MyShell/SettingsTimers.conf"
echo "--- TelemetryService.conf (DND kept on):"
grep -A3 Notifications "$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
has "both are in the daemon's file" "key=darkMode.*key=dimTimeout" "$(tr "\n" " " <"$XDG_CONFIG_HOME/MyShell/SettingsTimers.conf")"
echo finished
