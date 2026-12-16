#!/usr/bin/env bash
# The system video player as the system's media player, headless (libs/services/services/player_bus.*,
# plugin/stillwater/glue/video_glue.cpp videoMprisSync): an owner (a small Gio client standing in for an
# app, as stillwater-app's video bridge does) opens a generated clip through org.myshell.Player, then:
# org.mpris.MediaPlayer2.stillwater_video's Identity/DesktopEntry, Metadata (title, subtitle as artist,
# art, length), PlaybackStatus, Position moving, Pause/Play/PlayPause, Seek/SetPosition (Seeked),
# Volume, the shell's own media reader (ui_service: the bar's card) seeing it, Stop (the owner hears Closed "user", the name goes); an owner that has its own MPRIS
# (Open's mprisName) gets none; `msg plugin video play` (no owner) gets one named "Video".
# Answers in /tmp/msc-video-mpris/answers.txt.
#   scripts/probe/video_mpris.sh [PLUGIN.so]
# Needs target/release/myshell-core, ffmpeg, busctl, python3 with gi (Gio).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
command -v ffmpeg >/dev/null || { echo "no ffmpeg" >&2; exit 1; }
python3 -c 'from gi.repository import Gio' 2>/dev/null || { echo "no python3 gi (Gio)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"
ffmpeg -nostdin -loglevel error -y -f lavfi -i "testsrc=size=320x180:rate=25:duration=40" -f lavfi -i "sine=frequency=440:duration=40" \
    -c:v libx264 -pix_fmt yuv420p -c:a aac -shortest "$seed/clip.mp4"

# The owner: Open, then stays on the bus (its departure closes the stream) printing the player's signals.
cat >"$seed/owner.py" <<'EOS'
import sys
from gi.repository import Gio, GLib
url, seconds, mpris_name = sys.argv[1], int(sys.argv[2]), (sys.argv[3] if len(sys.argv) > 3 else "")
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
me = bus.get_unique_name()
def on_signal(conn, sender, path, iface, member, params, *_):
    args = params.unpack()
    if args and args[0] == me and member not in ("PositionChanged",):
        print("owner heard:", member, *args[1:], flush=True)
bus.signal_subscribe("org.myshell.Player", "org.myshell.Player", None, "/org/myshell/Player", None, 0, on_signal)
opts = {
    "videoUrl": GLib.Variant("s", url),
    "title": GLib.Variant("s", "Probe Movie"),
    "subtitle": GLib.Variant("s", "S1 E2 · The Test"),
    "thumb": GLib.Variant("s", "https://image.example/poster.jpg"),
    "appId": GLib.Variant("s", "sw.dev.stillwater.watchlist.watchlist"),
    "identity": GLib.Variant("s", "Watchlist"),
    "mpvOptions": GLib.Variant("as", ["ao=null"]),
}
if mpris_name:
    opts["mprisName"] = GLib.Variant("s", mpris_name)
bus.call_sync("org.myshell.Player", "/org/myshell/Player", "org.myshell.Player", "Open", GLib.Variant("(a{sv})", (opts,)),
              None, 0, 5000, None)
print("owner opened", flush=True)
loop = GLib.MainLoop()
GLib.timeout_add_seconds(seconds, loop.quit)
loop.run()
EOS

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-video-mpris
bus=org.mpris.MediaPlayer2.stillwater_video
P=org.mpris.MediaPlayer2.Player
prop() { busctl --user get-property \$bus /org/mpris/MediaPlayer2 \$1 \$2 2>&1; }
call() { busctl --user call -- \$bus /org/mpris/MediaPlayer2 \$P "\$@" 2>&1; }
has() { busctl --user list --no-pager 2>/dev/null | grep -q "^\$bus " && echo "\$bus: present" || echo "\$bus: absent"; }
meta() { busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 \$P Metadata 2>&1 | python3 -c 'import json,sys
d = json.load(sys.stdin)["data"]
g = lambda k: d.get(k, {}).get("data", "")
a = g("xesam:artist")
print("title=%s | artist=%s | length=%ss | art=%s | track=%s" % (g("xesam:title"), ", ".join(a) if isinstance(a, list) else a,
      int(g("mpris:length") or 0) // 1000000, g("mpris:artUrl"), g("mpris:trackid")))'; }
pos() { prop \$P Position | awk '{printf "%d s\n", \$2 / 1000000}'; }
sleep 12
{
echo "--- before any stream"
has
echo "--- an owner opens a clip"
python3 "$seed/owner.py" "file://$seed/clip.mp4" 60 >\$run/owner.log 2>&1 &
owner=\$!
sleep 4
has
echo "Identity: \$(prop org.mpris.MediaPlayer2 Identity)  DesktopEntry: \$(prop org.mpris.MediaPlayer2 DesktopEntry)"
meta
echo "status: \$(prop \$P PlaybackStatus)  CanSeek: \$(prop \$P CanSeek)  CanGoNext: \$(prop \$P CanGoNext)"
a=\$(pos); sleep 2; b=\$(pos); echo "position moves: \$a -> \$b"
echo "the shell's media reader (the bar's media card):"
"\$MSC_BIN" msg plugin uiservice dump | sed -n '/^media /,/^audio /p' | grep -v "^audio "
echo "--- Pause, PlayPause, Play"
call Pause; sleep 1; echo "after Pause: \$(prop \$P PlaybackStatus)"
a=\$(pos); sleep 2; b=\$(pos); echo "position held while paused: \$a -> \$b"
call PlayPause; sleep 1; echo "after PlayPause: \$(prop \$P PlaybackStatus)"
call Pause; sleep 1; call Play; sleep 1; echo "after Pause, Play: \$(prop \$P PlaybackStatus)"
echo "--- Seek and SetPosition (Seeked is signalled)"
timeout 4 busctl --user monitor --match "type='signal',sender='\$bus',member='Seeked'" >\$run/seeked.log 2>&1 &
sleep 0.5
call SetPosition ox "\$(busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 \$P Metadata | python3 -c 'import json,sys; print(json.load(sys.stdin)["data"]["mpris:trackid"]["data"])')" 25000000
sleep 1; echo "after SetPosition 25 s: \$(pos)"
call Seek x -10000000; sleep 1; echo "after Seek -10 s: \$(pos)"
sleep 2
echo "Seeked signals: \$(grep -ci 'member=seeked' \$run/seeked.log)"
echo "--- Volume"
busctl --user set-property \$bus /org/mpris/MediaPlayer2 \$P Volume d 0.4 2>&1; sleep 1
echo "Volume: \$(prop \$P Volume)"
echo "--- Stop: the stream closes, the owner is told, the name goes"
call Stop; sleep 1.5
has
grep "owner heard" \$run/owner.log | grep -v PausedChanged | tail -3
kill \$owner 2>/dev/null; wait \$owner 2>/dev/null
echo "--- an owner with its own MPRIS (mprisName): none from the player"
python3 "$seed/owner.py" "file://$seed/clip.mp4" 6 org.mpris.MediaPlayer2.sw_probe >\$run/owner2.log 2>&1 &
owner=\$!
sleep 3
has
wait \$owner 2>/dev/null; sleep 1.5
echo "owner gone: \$(has)"
echo "--- msg plugin video play (no owner)"
"\$MSC_BIN" msg plugin video play "$seed/clip.mp4" >/dev/null; sleep 3
has
echo "Identity: \$(prop org.mpris.MediaPlayer2 Identity)"
meta
"\$MSC_BIN" msg plugin video stop >/dev/null 2>&1; sleep 1.5
echo "after stop: \$(has)"
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-video-mpris
"$root/scripts/headless-shell.sh" -t 90 -s true -p "$plugin" -n video-mpris -C "$seed/cfg" -- "mkdir -p /tmp/msc-video-mpris; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-video-mpris/answers.txt"
