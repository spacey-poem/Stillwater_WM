#!/bin/bash
# The notifications in a headless session: the plugin's own daemon (a private session bus:
# the run is inside dbus-run-session), banners, the center; a screenshot after each step
# (notify-<n>.png in the run's folder).
#   dbus-run-session -- scripts/headless-shell.sh -s true -n notify -t 40 -- "$PWD/scripts/probe/notify_ui.sh"
here="$(cd "$(dirname "$0")/../.." && pwd)"
core="$here/target/release/myshell-core"
run="$XDG_RUNTIME_DIR"
n=0
shot() { sleep "${1:-0.6}"; n=$((n + 1)); grim "$run/notify-$n.png" 2>/dev/null; echo "shot $n: $2"; }
notify() { gdbus call --session -d org.freedesktop.Notifications -o /org/freedesktop/Notifications \
    -m org.freedesktop.Notifications.Notify "$@"; }
python3 "$here/scripts/probe/palette_feed.py" 34 --caps >"$run/notify-feed.log" 2>&1 &
"$core" msg plugin skiabar on
sleep 3
"$core" msg plugin notify
notify probe 0 "dialog-information" "Build finished" "All <b>12</b> targets built &amp; linked.
Second line of the body." '["default","Open","log","Show log"]' '{}' 8000
shot 1.0 "a banner with two actions"
notify probe 0 "" "Disk almost full" "Only 2 GB left on /home." '[]' '{"urgency":<byte 2>}' 0
notify probe 0 "" "Another one" "Short." '[]' '{}' 8000
shot 1.0 "three banners stacked, the critical one outlined"
"$core" msg plugin notify toggle
shot 1.2 "the center open"
"$core" msg plugin notify
"$core" msg plugin notify toggle
sleep 6
shot 0.6 "later: the timed banners are gone, the critical stays"
"$core" msg plugin notify
echo "--- the stand-in shell heard:"
grep -i "notify\|skia_notify" "$run/notify-feed.log" | head
