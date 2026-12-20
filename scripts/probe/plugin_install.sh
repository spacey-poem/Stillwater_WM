#!/usr/bin/env bash
# The system installer and an app's own storage, headless (tools/app-host/installer.cpp,
# docs/storage.md), with the music package (packages/music) as the third party's file:
#   Music.swapp in ~/Downloads -> stillwater-app --install (what Files runs on a double-click):
#   the review (permissions in words, its storage), Install: moved to ~/Applications, turned on with
#   what it showed, its storage made, Open starts it. Then the app's "app" folder through the host
#   (music's app-storage command), and the music window's side panes: playlists as theme-radius
#   navigation rows with the click fill, the frame's pages unselected on a playlist, the queue with
#   what played in the right pane, the larger cover in the player.
# Storage here is STILLWATER_STORAGE_DIR (plain folders: dm-crypt needs root; system/storage/test.sh
# checks the encrypted images). Answers and screenshots in /tmp/msc-plugin-install/.
#   scripts/probe/plugin_install.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
image="$root/build/plugin-pkg/Music.swapp"
for f in "$app" "$image"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
command -v ffmpeg >/dev/null || { echo "no ffmpeg" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"
# Under an id of its own: where Music came with the system, an image can't take its name.
pkgtool="$root/build/libs/plugins/stillwater-pkg"
mkdir "$seed/pkg" && python3 - "$image" "$seed/pkg" <<'EOF'
import json, sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as z: z.extractall(sys.argv[2])
p = sys.argv[2] + "/manifest.json"
m = json.load(open(p)); m["id"] = "dev.probe.music"; m["enabledByDefault"] = False
json.dump(m, open(p, "w"), indent=2)
EOF
image="$seed/Music.swapp"
"$pkgtool" pack --unsigned "$seed/pkg" "$image" >/dev/null 2>&1
lib="$seed/Music"
ff() { ffmpeg -nostdin -loglevel error -y "$@"; }
for n in 1 2 3 4 5; do
    mkdir -p "$lib/Tidewater/Low Light"
    ff -f lavfi -i "sine=frequency=$((300 + n * 30)):duration=40" -metadata title="Low Light $n" -metadata artist="Tidewater" \
        -metadata album="Low Light" -metadata date=2018 -metadata track=$n -metadata genre=Ambient "$lib/Tidewater/Low Light/0$n.mp3"
done
for n in 1 2 3; do
    mkdir -p "$lib/Kite Season/Updraft"
    ff -f lavfi -i "sine=frequency=$((600 + n * 30)):duration=40" -metadata title="Updraft $n" -metadata artist="Kite Season" \
        -metadata album="Updraft" -metadata date=2023 -metadata track=$n -metadata genre=Pop "$lib/Kite Season/Updraft/0$n.flac"
done

mkdir -p "$seed/bin" && ln -s "$app" "$seed/bin/stillwater-app"   # the installer's Open starts this build's
cat >"$seed/drive.sh" <<EOS
set -u
export PATH="$seed/bin:\$PATH"
run=/tmp/msc-plugin-install
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5 >/dev/null; sleep 0.1; m pointer 6 6 >/dev/null; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if o.get("app_id") == os.environ["APPID"]: yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
said() { grep -a "\$1" \$run/app.log | sed 's/^.*music[^ ]* info: //' | tail -\${2:-1}; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads"
cp -r "$lib" "\$HOME/Music"
cp "$image" "\$HOME/Downloads/Music.swapp"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_MEDIA_AO=null STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
sleep 15
: >\$run/app.log
{
echo "--- the installer: Music.swapp from Downloads"
"$app" --install "\$HOME/Downloads/Music.swapp" --move >>\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer window: \$ix \$iy \$iw \$ih"
} >>\$run/answers.txt 2>&1
shot install-review
{
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Install
sleep 2
} >>\$run/answers.txt 2>&1
shot install-done
{
echo "in Downloads: \$(ls "\$HOME/Downloads" | tr '\n' ' ')"
echo "in Applications: \$(ls "\$HOME/Applications" 2>/dev/null | tr '\n' ' ')"
python3 -c 'import json,sys; e=json.load(open(sys.argv[1]))["enabled"].get("dev.probe.music"); print("turned on:", e)' "\$cfg/stillwater/plugins.json"
echo "its storage: \$(ls -d "\$STILLWATER_STORAGE_DIR"/* 2>/dev/null | xargs -n1 basename | tr '\n' ' ')"
echo "--- Open"
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && click \$((ix + iw - 56)) \$((iy + ih - 38))   # Open
sleep 5
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer after Open: \$ix"
read -r wx wy ww wh < <(win sw.dev.probe.music.music)
echo "music window: \$wx \$wy \$ww \$wh"
# Its music folder, as the folder picker would grant it.
python3 - "\$cfg/stillwater/plugins.json" "\$HOME/Music" <<'PY'
import json, sys
p, music = sys.argv[1], sys.argv[2]
d = json.load(open(p))
d["enabled"]["dev.probe.music"]["folders"] = {"music": {"path": music, "access": "read"}}
json.dump(d, open(p, "w"))
PY
sleep 3
start() { "$app" dev.probe.music music "\$@" >>\$run/app.log 2>&1 & }
start scan; sleep 6
start status; sleep 2; said "command status" 1
echo "--- its own storage, through the host (folder \"app\")"
start app-storage; sleep 2; said "command app-storage" 1
echo "on disk: \$(cat "\$STILLWATER_STORAGE_DIR/dev.probe.music/probe.txt" 2>&1)"
echo "--- the queue: play every song, two along"
start play-all; sleep 2
busctl --user call org.mpris.MediaPlayer2.sw_dev_probe_music /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Next; sleep 1
busctl --user call org.mpris.MediaPlayer2.sw_dev_probe_music /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Next; sleep 1
said "playing " 1
} >>\$run/answers.txt 2>&1
shot queue-past
{
echo "--- a playlist: its row selected, the frame's pages not"
start playlist Evening; sleep 1; said "command playlist" 1
start page playlist 0; sleep 1; nudge; sleep 1
} >>\$run/answers.txt 2>&1
shot playlist-selected
{
read -r wx wy ww wh < <(win sw.dev.probe.music.music)
# The second row in the left pane: "New playlist" (a navigation row: the dialog opens)
echo "--- shuffle on: what played, then what comes"
busctl --user set-property org.mpris.MediaPlayer2.sw_dev_probe_music /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Shuffle b true; sleep 1
busctl --user call org.mpris.MediaPlayer2.sw_dev_probe_music /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Next; sleep 1
busctl --user call org.mpris.MediaPlayer2.sw_dev_probe_music /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Next; sleep 1
start page albums; sleep 1; nudge
} >>\$run/answers.txt 2>&1
shot shuffle-history
{
echo "--- warnings"
grep -a -i -E "warn|error" \$run/app.log | grep -v "took [0-9]* ms" | tail -8
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-install/shots \
    "$root/scripts/headless-shell.sh" -t 150 -s true -p "$plugin" -n plugin-install -C "$seed/cfg" -- "mkdir -p /tmp/msc-plugin-install/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-install/answers.txt"
