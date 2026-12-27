#!/usr/bin/env bash
# The music app, headless (packages/music, sdk/wit/media.wit, tools/app-host/media.cpp): a small
# library made here with ffmpeg (mp3 with an embedded cover, flac with a folder cover.jpg, a
# two-disc ogg/opus album, an m4a compilation with an album artist, an untagged file, a hidden
# folder and a text file that must be left out), kept in ~/Music and granted to the app.
# Checks: the scan (tracks, albums, artists, genres, years), playback through libmpv (ao=null),
# the queue and gapless advance, MPRIS (Player, TrackList, GoTo, Seek, Shuffle, LoopStatus, Volume,
# artUrl), the bar's media popout with "Up next", the app staying while it plays with no window,
# the queue kept for the next start, and the app ending when the package is turned off.
# Answers and screenshots in /tmp/msc-plugin-music/.
#   scripts/probe/plugin_music.sh [PLUGIN.so]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so,
# build/tools/app-host/stillwater-app, build/libs/plugins/stillwater-pkg, ffmpeg, busctl and the
# package built (packages/music/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
pkgtool="$root/build/libs/plugins/stillwater-pkg"
pkg="$root/build/plugin-pkg/dev.stillwater.music"
for f in "$app" "$pkgtool"; do [ -x "$f" ] || { echo "no $f" >&2; exit 1; }; done
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (packages/music/build.sh)" >&2; exit 1; }
command -v ffmpeg >/dev/null || { echo "no ffmpeg" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"

# ---- the library ----
lib="$seed/Music"
mkdir -p "$lib"
ff() { ffmpeg -nostdin -loglevel error -y "$@"; }
ff -f lavfi -i "color=c=0xd2691e:s=320x320" -frames:v 1 "$seed/cover-a.png"
ff -f lavfi -i "color=c=0x2e8b57:s=600x600" -frames:v 1 "$seed/cover-b.jpg"
# tone <out> <seconds> <hz> [-metadata k=v ...]
tone() { local out="$1" dur="$2" hz="$3"; shift 3; mkdir -p "$(dirname "$out")"; ff -f lavfi -i "sine=frequency=$hz:duration=$dur" "$@" "$out"; }
# Aurora Lanes — Northern Lights (2019, Electronic): mp3, the cover embedded.
for n in 1 2 3; do
    t="$lib/Aurora Lanes/Northern Lights/0$n.mp3"
    tone "$seed/raw$n.mp3" 6 $((300 + n * 40)) -metadata title="Polar Song $n" -metadata artist="Aurora Lanes" -metadata album="Northern Lights" \
        -metadata date=2019 -metadata track="$n/3" -metadata genre=Electronic
    mkdir -p "$(dirname "$t")"
    ff -i "$seed/raw$n.mp3" -i "$seed/cover-a.png" -map 0 -map 1 -c copy -id3v2_version 3 -disposition:v attached_pic "$t"
done
# The Harbour — Paper Boats (2021, Indie): flac, cover.jpg in the folder.
for n in 1 2; do
    tone "$lib/The Harbour/Paper Boats/$n - Boat $n.flac" 6 $((500 + n * 30)) -metadata title="Boat $n" -metadata artist="The Harbour" \
        -metadata album="Paper Boats" -metadata date=2021-04-02 -metadata track=$n -metadata genre=Indie
done
cp "$seed/cover-b.jpg" "$lib/The Harbour/Paper Boats/cover.jpg"
# Aurora Lanes — Double Feature (2022): two discs, ogg and opus.
tone "$lib/Aurora Lanes/Double Feature/CD1/01.ogg" 6 610 -c:a libvorbis -metadata title="First Reel" -metadata artist="Aurora Lanes" -metadata album="Double Feature" -metadata date=2022 -metadata track=1 -metadata disc=1 -metadata genre=Electronic
tone "$lib/Aurora Lanes/Double Feature/CD1/02.ogg" 6 620 -c:a libvorbis -metadata title="Second Reel" -metadata artist="Aurora Lanes" -metadata album="Double Feature" -metadata date=2022 -metadata track=2 -metadata disc=1 -metadata genre=Electronic
tone "$lib/Aurora Lanes/Double Feature/CD2/01.opus" 6 630 -c:a libopus -metadata title="Intermission" -metadata artist="Aurora Lanes" -metadata album="Double Feature" -metadata date=2022 -metadata track=1 -metadata disc=2 -metadata genre=Electronic
tone "$lib/Aurora Lanes/Double Feature/CD2/02.opus" 6 640 -c:a libopus -metadata title="Credits" -metadata artist="Aurora Lanes" -metadata album="Double Feature" -metadata date=2022 -metadata track=2 -metadata disc=2 -metadata genre=Electronic
cp "$seed/cover-b.jpg" "$lib/Aurora Lanes/Double Feature/folder.jpg"   # the album folder, above CD1/CD2
# Summer Mix (2020, Pop): a compilation, m4a, album artist "Various Artists".
i=0
for who in "Aurora Lanes" "The Harbour" "Kite Season"; do
    i=$((i + 1))
    tone "$lib/Compilations/Summer Mix/0$i.m4a" 6 $((700 + i * 20)) -c:a aac -metadata title="Summer $i" -metadata artist="$who" \
        -metadata album="Summer Mix" -metadata album_artist="Various Artists" -metadata date=2020 -metadata track=$i -metadata genre=Pop
done
# Untagged, hidden, not audio.
tone "$lib/Loose/untitled demo.mp3" 6 440
tone "$lib/.cache/hidden.mp3" 6 450
echo "notes" > "$lib/Loose/notes.txt"
echo "library: $(find "$lib" -type f | wc -l) files made" >&2

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-plugin-music
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5 >/dev/null; sleep 0.1; m pointer 6 6 >/dev/null; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
win() { m plugin windows | python3 -c 'import json,sys
def walk(o):
    if isinstance(o, dict):
        if o.get("app_id") == "sw.dev.stillwater.music.music": yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
said() { grep -a "\$1" \$run/app.log | sed 's/^.*music[^ ]* info: //' | tail -\${2:-1}; }
# This run's music app only: by the build's path (the scratchpad runs in stillwater-app too, and a live
# session's Music shows in ps as well).
alive() { ps -C stillwater-app -o stat=,args= 2>/dev/null | grep -v "^Z" | grep -q "$app dev.stillwater.music " && echo "app: running" || echo "app: ended"; }
bus=org.mpris.MediaPlayer2.sw_dev_stillwater_music
P=org.mpris.MediaPlayer2.Player
T=org.mpris.MediaPlayer2.TrackList
prop() { busctl --user get-property \$bus /org/mpris/MediaPlayer2 \$1 \$2 2>&1; }
meta() { busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 \$P Metadata 2>&1 | python3 -c 'import json,sys
d = json.load(sys.stdin)["data"]
g = lambda k: d.get(k, {}).get("data", "")
a = g("xesam:artist")
print("title=%s | artist=%s | album=%s | length=%ss | art=%s" % (g("xesam:title"), ", ".join(a) if isinstance(a, list) else a, g("xesam:album"),
      int(g("mpris:length") or 0) // 1000000, "yes" if str(g("mpris:artUrl")).startswith("file://") else "no"))'; }
tracks() { busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 \$T Tracks | python3 -c 'import json,sys; print(" ".join(json.load(sys.stdin)["data"]))'; }
titles() { local ids; ids=\$(tracks); [ -z "\$ids" ] && { echo "(none)"; return; }
    busctl --user --json=short call \$bus /org/mpris/MediaPlayer2 \$T GetTracksMetadata ao \$(echo \$ids | wc -w) \$ids | python3 -c 'import json,sys
print(" / ".join(t.get("xesam:title", {}).get("data", "?") for t in json.load(sys.stdin)["data"][0]))'; }
idof() { local ids; ids=\$(tracks)
    busctl --user --json=short call \$bus /org/mpris/MediaPlayer2 \$T GetTracksMetadata ao \$(echo \$ids | wc -w) \$ids | T="\$1" python3 -c 'import json,os,sys
print(next((t["mpris:trackid"]["data"] for t in json.load(sys.stdin)["data"][0] if t.get("xesam:title", {}).get("data") == os.environ["T"]), ""))'; }
call() { busctl --user call \$bus /org/mpris/MediaPlayer2 "\$@" 2>&1; }
setp() { busctl --user set-property \$bus /org/mpris/MediaPlayer2 "\$@" 2>&1; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater"
cp -r "$lib" "\$HOME/Music"
grant='"folders": {"music": {"path": "'\$HOME/Music'", "access": "read"}}'
on() { printf '{"enabled": {"dev.stillwater.music": {"permissions": ["files", "media"], %s}}}\n' "\$grant" >"\$cfg/stillwater/plugins.json"; }
on
export STILLWATER_MEDIA_AO=null STILLWATER_MEDIA_IDLE_S=8
sleep 15
: >\$run/app.log
start() { "$app" dev.stillwater.music music "\$@" >>\$run/app.log 2>&1 & }
{
echo "--- the package image, installed"
"$pkgtool" install "$pkg/../Music.swapp" >/dev/null && "$pkgtool" list | grep music
echo "--- started: the scan"
} >>\$run/answers.txt 2>&1
start
sleep 8
{
said "scan done" 1
said "library " 1
start status; sleep 3; said "command status" 1
read -r wx wy ww wh < <(win)
echo "window: \$wx \$wy \$ww \$wh"
} >>\$run/answers.txt 2>&1
shot albums
{
echo "--- play every song (a command handed to the running app)"
start play-all; sleep 2
said "command play-all" 1
said "playing " 1
echo "--- MPRIS"
busctl --user list --no-pager | grep -o "org.mpris.MediaPlayer2.sw_[a-z_]*" | head -1
echo "Identity: \$(prop org.mpris.MediaPlayer2 Identity)  DesktopEntry: \$(prop org.mpris.MediaPlayer2 DesktopEntry)  HasTrackList: \$(prop org.mpris.MediaPlayer2 HasTrackList)"
echo "status: \$(prop \$P PlaybackStatus)"
sleep 1.5
echo "metadata: \$(meta)"
echo "tracklist: \$(titles)"
} >>\$run/answers.txt 2>&1
shot playing
{
echo "--- Next, Previous (past 3 s: the start again; then the one before)"
call \$P Next; sleep 1; echo "after Next: \$(meta)"
call \$P Previous; sleep 1; echo "after Previous: \$(meta)"
echo "--- Pause, Play, Seek, SetPosition"
call \$P Pause; sleep 0.5; echo "status: \$(prop \$P PlaybackStatus)"
call \$P PlayPause; sleep 0.5; echo "status: \$(prop \$P PlaybackStatus)"
call \$P Seek x 2000000; sleep 0.3; echo "position after Seek +2 s: \$(prop \$P Position)"
tid=\$(busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 \$P Metadata | python3 -c 'import json,sys; print(json.load(sys.stdin)["data"]["mpris:trackid"]["data"])')
call \$P SetPosition ox "\$tid" 1000000; sleep 0.3; echo "position after SetPosition 1 s: \$(prop \$P Position)"
echo "--- GoTo the third in the track list"
third=\$(tracks | awk '{print \$3}')
call \$T GoTo o "\$third"; sleep 1; echo "after GoTo: \$(meta)"
echo "--- disc 1 before disc 2, the cover from the album folder above CD1/CD2"
echo "next after Polar Song 3: \$(titles | cut -d/ -f2-3)"
call \$T GoTo o "\$(idof "Intermission")"; sleep 1; echo "after GoTo: \$(meta)"
echo "--- a flac with the folder's cover.jpg"
call \$T GoTo o "\$(idof "Boat 1")"; sleep 1; echo "after GoTo: \$(meta)"
echo "--- gapless: on to the next by itself (6 s tracks)"
before=\$(meta); sleep 7; after=\$(meta)
[ "\$before" != "\$after" ] && echo "advanced: \$after" || echo "did not advance: \$after"
said "playing " 3
echo "--- Shuffle, LoopStatus, Volume (and the app sees them)"
setp \$P Shuffle b true; setp \$P LoopStatus s Playlist; setp \$P Volume d 0.5; sleep 0.5
echo "Shuffle: \$(prop \$P Shuffle)  LoopStatus: \$(prop \$P LoopStatus)  Volume: \$(prop \$P Volume)"
echo "tracklist (shuffled): \$(titles)"
setp \$P Shuffle b false   # LoopStatus stays Playlist: the queue keeps playing through the pages
} >>\$run/answers.txt 2>&1
shot shuffled
{
echo "--- pages"
read -r wx wy ww wh < <(win)
} >>\$run/answers.txt 2>&1
n=0
for page in artists songs genres years queue recent; do
    n=\$((n + 1))
    click \$((wx + 90)) \$((wy + 80 + n * 44)); sleep 0.5
    echo "\$page: \$(said 'page ' 1)" >>\$run/answers.txt
    shot "page-\$page"
done
{
start page album 0; sleep 1; said "command page" 1; nudge; sleep 1
} >>\$run/answers.txt 2>&1
shot album
{
start page search aurora; sleep 1; said "command page" 1; nudge; sleep 1
} >>\$run/answers.txt 2>&1
shot search
{
echo "--- a playlist from the queue"
start playlist Road trip; sleep 1; said "command playlist" 1
start page playlist 0; sleep 1; nudge; sleep 1
} >>\$run/answers.txt 2>&1
shot playlist
{
echo "--- the bar's media popout (MPRIS, with Up next)"
m plugin skiabar media
} >>\$run/answers.txt 2>&1
shot media-popout
{
m plugin skiabar media close >/dev/null
echo "--- the window closed while it plays: the app stays, MPRIS too"
read -r wx wy ww wh < <(win)
click \$((wx + ww - 22)) \$((wy + 26)); sleep 2
echo "window: \$(win)"; alive
echo "status: \$(prop \$P PlaybackStatus)"
echo "--- opened again: the same process, the same queue"
start; sleep 3
echo "window: \$(win)"
echo "status: \$(prop \$P PlaybackStatus)  \$(meta)"
read -r wx wy ww wh < <(win)
click \$((wx + ww - 22)) \$((wy + 26)); sleep 1
echo "--- paused with no window: it ends after the idle time (8 s here)"
call \$P Pause; sleep 1; alive
sleep 10; alive
echo "--- started again: the queue kept (paused at its track)"
} >>\$run/answers.txt 2>&1
start
sleep 4
{
said "queue " 1
echo "status: \$(prop \$P PlaybackStatus)  \$(meta)"
echo "--- MPRIS Raise and Quit"
call org.mpris.MediaPlayer2 Quit; sleep 2; alive
echo "--- turned off while playing: the app ends"
start play-all; sleep 3; alive
printf '{"enabled": {}}\n' >"\$cfg/stillwater/plugins.json"
sleep 3; alive
echo "--- warnings or errors from the app"
grep -a -E "warn|error|trap" \$run/app.log | grep -v "command .*error" | head -20 || true
[ -z "\$(grep -a -E 'warn|error|trap' \$run/app.log | grep -v 'command .*error')" ] && echo "(none)"
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-music/shots \
    "$root/scripts/headless-shell.sh" -t 260 -s true -p "$plugin" -n plugin-music -C "$seed/cfg" -- "mkdir -p /tmp/msc-plugin-music/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-music/answers.txt"
