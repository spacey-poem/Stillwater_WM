#!/usr/bin/env bash
# Video Edit (../videoedit-app, dev.stillwater.videoedit; built by its build.sh), headless, by real input. Each group is a
# session of its own, two at a time:
#   files   VideoEdit.swapp through the installer; two videos selected in Files, "Edit 2 videos"; one alone: its crop and trim
#   quick   one video: a corner of the crop dragged, the end trimmed, Ctrl+S: a copy beside it, the original as it was
#   tracks  three videos: the master plays, an effect, a sound from the library, split, undo; kept as a project; saved to Edits
#   again   a project opened in a later run: one video moved away (missing, saving refused), a playlist file refused, delete
#   library pictures: into the library, "+" to the track, shown for a while, saved; music and effects of one's own; removed; kept
#   stacks  the four stacks in Files: files offered to each, videos, pictures and sounds changed in another app and back as
#           copies, nonsense turned down, the window closed while one is out
#   page    a stack's page in Files: a video there edited with a stand-in editor ("Edit with…")
#   [GROUPS_="quick tracks"] [DARK=1] scripts/probe/plugin_videoedit.sh [PLUGIN.so] [VideoEdit.swapp]
# Pictures and logs in /tmp/msc-ve-<group>/. Needs ffmpeg, ffprobe, libmpv.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="$(realpath "${1:-$root/build/plugin/stillwater/libstillwater-interface.so}")"
image="$(realpath "${2:-$root/../videoedit-app/out/VideoEdit.swapp}")"
app="$root/build/tools/app-host/stillwater-app"
files="$root/build/tools/files-neo/stillwater-files-neo"
id=dev.stillwater.videoedit
groups="${GROUPS_:-files quick tracks again library stacks page}"
for f in "$plugin" "$image" "$app" "$files"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/videos" "$seed/bin"
ff() { ffmpeg -nostdin -loglevel error -y "$@"; }
v() { ff -f lavfi -i "$1" -f lavfi -i "sine=frequency=$2:sample_rate=48000" -t "$3" -c:v libx264 -preset ultrafast -pix_fmt yuv420p -c:a aac -shortest "$seed/videos/$4" & }
v "testsrc2=size=1280x720:rate=25" 440 8 Harbour.mp4
v "mandelbrot=size=640x480:rate=25" 660 5 Fractal.mp4
v "gradients=size=1280x720:rate=30:c0=0x203080:c1=0xffb040:speed=0.03" 550 6 Dusk.mp4
ff -f lavfi -i "color=c=white:s=1600x900" -frames:v 1 "$seed/videos/Card.png" &
ff -f lavfi -i "testsrc2=size=900x1200" -frames:v 1 "$seed/videos/Tall.jpg" &
ff -f lavfi -i "sine=frequency=330:sample_rate=48000" -t 30 "$seed/videos/Song.wav" &
ff -f lavfi -i "sine=frequency=880:sample_rate=48000" -t 1 "$seed/videos/Ping.wav" &
wait
echo "a list" >"$seed/videos/notes.txt"; echo "no picture" >"$seed/videos/Broken.png"
ln -s "$app" "$seed/bin/stillwater-app"; ln -s "$files" "$seed/bin/stillwater-files-neo"

cat >"$seed/common.sh" <<EOS
export PATH="$seed/bin:\$PATH" MYSHELL_MPV_AO=null
app="$app" image="$image" id=$id seed="$seed" DARK="${DARK:-}"
EOS
cat >>"$seed/common.sh" <<'EOS'
run=$(dirname "$MYSHELL_CORE_HEADLESS_SHOTS")
export STILLWATER_STORAGE_DIR="$HOME/.app-storage-dev"
cfg="${XDG_CONFIG_HOME:-$HOME/.config}" t="$HOME/Videos/Trip"
CTRL=29 SHIFT=42 ESC=1 SPACE=57 DEL=111
m() { "$MSC_BIN" msg "$@" 2>&1; }
ok() { echo "PASS $1"; }
no() { echo "FAIL $1: ${2:-}"; }
check() { if [ "$2" = "$3" ]; then ok "$1"; else no "$1" "'$2', not '$3'"; fi; }
# said PATTERN [SECONDS]: the app's log has it, now or within the time, past what was seen before (seen=).
seen=0
said() { local n=$(( ${2:-6} * 10 + 1 )) l; while [ $n -gt 0 ]; do
    l=$(tail -n +$((seen + 1)) "$run/app.log" 2>/dev/null | grep -a -m1 -oE -- "$1" ) && { echo "$l"; return 0; }; sleep 0.1; n=$((n - 1)); done; return 1; }
mark() { seen=$(wc -l <"$run/app.log"); }
hears() { if r=$(said "$2" "${3:-6}"); then ok "$1"; else no "$1" "no '$2'; last: $(tail -n 2 "$run/app.log" | tr '\n' '|' | cut -c1-300)"; fi; }
shot() { sleep 0.5; touch $run/shots/shot; for _ in $(seq 30); do sleep 0.1; [ -e $run/shots/shot ] || break; done; sleep 0.2; mv $run/shots/*.png "$run/$1.png" 2>/dev/null; }
at() { m pointer $1 $2 >/dev/null; }
click() { at $1 $2; sleep 0.15; m pointer $1 $2 press ${3:-} >/dev/null; sleep 0.05; m pointer $1 $2 release ${3:-} >/dev/null; sleep 0.4; }
drag() { at $1 $2; sleep 0.15; m pointer $1 $2 press >/dev/null; sleep 0.05
    for k in 1 2 3 4 5 6; do at $(( $1 + ($3 - $1) * k / 6 )) $(( $2 + ($4 - $2) * k / 6 )); sleep 0.04; done; [ -n "${5:-}" ] && shot $5
    m pointer $3 $4 release >/dev/null; sleep 0.4; }
key() { m testkey $1 >/dev/null; sleep 0.3; }
chord() { local last=${@: -1}; local mods=("${@:1:$#-1}"); for k in "${mods[@]}"; do m testkey $k press >/dev/null; done; sleep 0.05
    m testkey $last >/dev/null; sleep 0.05; for k in "${mods[@]}"; do m testkey $k release >/dev/null; done; sleep 0.4; }
win() { m plugin windows | APPID="$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])' 2>/dev/null; }
# The window's place in wx wy ww wh, once it is there and still.
window() { local a= b n=80; while [ $n -gt 0 ]; do b=$(win "$1"); [ -n "$b" ] && [ "$b" != none ] && [ "$a" = "$b" ] && { read -r wx wy ww wh <<<"$b"; return 0; }; a=$b; sleep 0.2; n=$((n - 1)); done; wx=none; return 1; }
grant() { python3 - "$cfg/stillwater/plugins.json" "$HOME/Videos" <<'PY'
import json, sys
p, d = sys.argv[1], sys.argv[2]
try: j = json.load(open(p))
except Exception: j = {"enabled": {}}
e = j["enabled"].setdefault("dev.stillwater.videoedit", {})
e["folders"] = {"exports": {"path": d, "access": "read-write"}}
json.dump(j, open(p, "w"))
PY
}
# Through the installer, as a person would.
install_it() { cp "$image" "$HOME/Downloads/VideoEdit.swapp"; "$app" --install "$HOME/Downloads/VideoEdit.swapp" --move >>$run/app.log 2>&1 &
    window myshell-dialog:stillwater-installer || { no installer "no window"; return; }
    sleep 1; [ -n "${1:-}" ] && shot $1; click $((wx + ww - 60)) $((wy + wh - 38)); for _ in $(seq 40); do sleep 0.2; [ -n "$(ls $HOME/Applications 2>/dev/null)" ] && break; done; sleep 0.5; key $ESC; }
start() { mark; "$app" $id videoedit "$@" >>$run/app.log 2>&1 & appid=$!; window sw.$id || no "its window" "none"; }
offer() { local s=$1; shift; "$app" $id videoedit --offer $s --files "$@" 2>/dev/null; }
reg="$XDG_RUNTIME_DIR/stillwater/app-stacks/$id.json"
# stack ID [FIELD]: its items' names (or keys, files), "*" on what is out.
stack() { python3 - "$reg" "$1" "${2:-name}" <<'PY'
import json, sys
try: d = json.load(open(sys.argv[1]))
except Exception: print("no stacks"); sys.exit()
for s in d["stacks"]:
    if s["id"] == sys.argv[2]: print("|".join(str(i.get(sys.argv[3], "-")) + ("*" if i.get("editing") else "") for i in s["items"]))
PY
}
probe() { ffprobe -v error -show_entries "$1" -of csv=p=0 "$2" 2>&1 | head -1; }
mkdir -p "$cfg/stillwater" "$HOME/Downloads" "$t"
cp "$seed/videos/"* "$t/"
echo '{"enabled": {}}' >"$cfg/stillwater/plugins.json"
: >$run/app.log
for _ in $(seq 100); do m plugin status | grep -q generation && break; sleep 0.2; done
sleep 2
[ -z "$DARK" ] || m plugin dark on >/dev/null
EOS

cat >"$seed/files.sh" <<'EOS'
install_it 01-installer
check "installed" "$(ls "$HOME/Applications" 2>&1)" "Video Edit.swapp"
grant
stillwater-files-neo --select "$t/Harbour.mp4" --select "$t/Fractal.mp4" >>$run/files.log 2>&1 &
window ${FILES_ID:-stillwater-files-neo} || no "Files" "no window"
sleep 2
click 120 31       # the header: the keyboard to Files, the selection kept
chord $CTRL 127    # Ctrl+Menu: the selection's page
shot 02-files-menu
click ${ENTRY:-861 268}
window sw.$id && ok "Files opens it" || no "Files opens it" "no window"
sleep 4
shot 03-opened-two
args=$(ps -eo args | grep -a "[s]tillwater-app.*$id" | grep -a "ve-files\|$HOME" | head -1)
case "$args" in *Harbour.mp4*Fractal.mp4*|*Fractal.mp4*Harbour.mp4*) ok "both videos given" ;; *) no "both videos given" "$args" ;; esac
EOS
cat >"$seed/quick.sh" <<'EOS'
install_it
sum=$(md5sum <"$t/Harbour.mp4")
start --files "$t/Harbour.mp4"
hears "one video opens to crop and trim" "clip [0-9]+" 10
sleep 1.5
shot 01-clip
mark; drag 1187 747 700 747; hears "the end trimmed" "trim 0.00 [34]\.[0-9]+"
mark; drag 146 115 613 378 02-crop-drag; hears "a corner of the crop dragged" "crop [0-9]+ [0-9]+ [0-9]+ [0-9]+"
crop=$(said "crop .*" 1); set -- $crop; cw=${4:-0} ch=${5:-0}; echo "$crop"
mark; chord $CTRL 44; hears "undo" "undo"; shot 03-undone
mark; chord $CTRL $SHIFT 44; hears "redo" "redo"
mark; key $SPACE; sleep 1.5; shot 04-playing; key $SPACE
if e=$(said "show error.*" 0); then no "it plays" "$e"; else ok "it plays"; fi
mark; chord $CTRL 31; hears "saved beside it" "saved Harbour \(edited\).mp4" 30
shot 05-saved
out="$t/Harbour (edited).mp4"
check "the copy's size" "$(probe stream=width,height "$out" | tr -d '\n')" "$((cw / 2 * 2)),$((ch / 2 * 2))"
d=$(probe format=duration "$out"); python3 -c "import sys; sys.exit(not 3 < float('${d:-0}') < 5)" && ok "the copy's length ($d)" || no "the copy's length" "$d"
check "the original as it was" "$(md5sum <"$t/Harbour.mp4")" "$sum"
EOS
cat >"$seed/tracks.sh" <<'EOS'
install_it
grant
start --files "$t/Harbour.mp4" "$t/Fractal.mp4" "$t/Dusk.mp4"
hears "three videos" "clips 3 on [0-9]+" 10
sleep 3
shot 01-master
mark; click 51 555; sleep 1.5; shot 02-playing; click 51 555
click 700 597; sleep 1.5; shot 03-second-clip      # the ruler at 0:10: Fractal
if e=$(said "show error.*" 0); then no "the master plays" "$e"; else ok "the master plays"; fi
mark; click 700 690; hears "a clip opened" "clip [0-9]+"
sleep 1.5; shot 04-clip
mark; click 342 557; sleep 1.5; shot 05-slide      # In: Slide
key $ESC; sleep 1.5
click 590 597; sleep 1.5; shot 06-overlap
if e=$(said "show error.*" 0); then no "an effect plays" "$e"; else ok "an effect plays"; fi
click 403 597; sleep 0.5
click 300 690 right; shot 07-clip-menu; click 400 590; sleep 1   # Split at the playhead
click 870 31; sleep 0.6; click 1079 135; at 1040 700; sleep 0.6   # the library, Music
mark; click 904 189; hears "a sound listened to" "listening"; sleep 0.8; shot 08-library
mark; click 1174 189; hears "added at the playhead" "sounds 1 on [0-9]+"; sleep 1.5; shot 09-sound
mark; click 945 31; hears "kept as a project" "project saved [^ ]+"
pj=$(ls "$STILLWATER_STORAGE_DIR/$id"/projects/*/project.json 2>/dev/null | head -1)
check "in it: clips a track" "$(python3 -c 'import json,sys; print(*(len(t["clips"]) for t in json.load(open(sys.argv[1]))["tracks"]))' "$pj" 2>&1 | tail -1)" "4 1"
mark; chord $CTRL 31; sleep 0.6; shot 10-saving; hears "saved to Videos/Edits" "saved .*mp4" 40
shot 11-saved
out=$(ls "$HOME/Videos/Edits/"*.mp4 | head -1)
check "its size" "$(probe stream=width,height "$out" | tr -d '\n')" "1280,720"
echo "$out: $(probe format=duration "$out") s, $(ffprobe -v error -show_entries stream=codec_name -of csv=p=0 "$out" | tr '\n' ' ')"
EOS
cat >"$seed/again.sh" <<'EOS'
install_it
grant
start --files "$t/Harbour.mp4" "$t/Fractal.mp4"
hears "two videos" "clips 2 on [0-9]+" 10
sleep 2
mark; click 945 31; hears "kept as a project" "project saved [^ ]+"
shot 01-kept
click 1199 31; sleep 1.5
check "closed" "$(kill -0 $appid 2>/dev/null && echo runs || echo gone)" gone
mv "$t/Fractal.mp4" "$HOME/Videos/elsewhere.mp4"
start; sleep 1.5; shot 02-projects
mark; click 157 260; hears "the project opens" "project open [^ ]+ clips 2"; hears "the video moved away is missed" "missing Fractal.*"
sleep 1.5; shot 03-missing
mark; chord $CTRL 31; hears "not saved without it" "toast: .*"; shot 04-not-saved
click 1199 31; sleep 1.5
mv "$HOME/Videos/elsewhere.mp4" "$t/Fractal.mp4"
start; sleep 1; mark; click 157 260; hears "it opens again" "project open [^ ]+ clips 2"; sleep 1.5
if e=$(said "(missing|show error).*" 0); then no "with everything there" "$e"; else ok "with everything there"; fi
shot 05-back
click 907 31; sleep 0.8; click 157 260 right; sleep 0.3; shot 06-card-menu; click 230 360; sleep 0.5; shot 07-delete
mark; key 28; hears "deleted" "project deleted [^ ]+"
check "nothing of it left" "$(ls "$STILLWATER_STORAGE_DIR/$id/projects" 2>/dev/null | wc -l)" 0
click 1199 31; sleep 1.5
# Lists of other files under a video's name.
printf '# mpv EDL v0\n%s,0,1\n' "$t/Dusk.mp4" >"$t/list.mp4"
printf '#EXTM3U\n#EXT-X-TARGETDURATION:5\n#EXTINF:5,\n%s\n' "$t/Dusk.mp4" >"$t/hls.mp4"
start --files "$t/list.mp4" "$t/hls.mp4"
hears "an EDL refused" "unread list.*"; hears "an HLS list refused" "unread hls.*"
shot 08-refused
EOS
cat >"$seed/library.sh" <<'EOS'
install_it
grant
start --files "$t/Harbour.mp4" "$t/Fractal.mp4"
hears "two videos" "clips 2 on [0-9]+" 10
sleep 2
mark; check "pictures offered" "$(offer images "$t/Card.png" "$t/Tall.jpg" | tr '\t\n' ' ;')" "0 1 ;1 1 ;"
sleep 1; shot 01-images
mark; click 1174 189; hears "a picture onto the track" "from library [0-9]+ on [0-9]+"; sleep 1.5
shot 02-on-track
click 780 597; sleep 1.5; shot 03-shown
if e=$(said "show error.*" 0); then no "the picture is shown in its place" "$e"; else ok "the picture is shown in its place"; fi
mark; click 740 690; hears "its clip opened" "clip [0-9]+"; sleep 1.5; shot 04-its-clip
if e=$(said "show error.*" 0); then no "alone too" "$e"; else ok "alone too"; fi
key $ESC; sleep 0.5
click 921 135; sleep 0.8; shot 05-videos
click 1079 135; sleep 0.3
check "music offered" "$(offer music "$t/Song.wav" | tr '\t\n' ' ;')" "0 1 ;"
check "an effect offered" "$(offer effects "$t/Ping.wav" | tr '\t\n' ' ;')" "0 1 ;"
sleep 0.5; shot 06-effects
at 1040 189; sleep 0.3; mark; click 1140 189; sleep 0.5
case "|$(stack effects)|" in *"|Ping|"*) no "one's own effect removed" "$(stack effects | cut -c1-80)" ;; *) ok "one's own effect removed" ;; esac
case "|$(stack music)|" in "|Song|"*) ok "the music stays, first" ;; *) no "the music stays, first" "$(stack music | cut -c1-80)" ;; esac
mark; chord $CTRL 31; hears "saved" "saved .*mp4" 40
out=$(ls "$HOME/Videos/Edits/"*.mp4 | head -1)
d=$(probe format=duration "$out"); python3 -c "import sys; sys.exit(not 17.5 < float('${d:-0}') < 18.5)" && ok "with the picture's five seconds ($d)" || no "with the picture's five seconds" "$d"
c=$(ffmpeg -nostdin -loglevel error -ss 15.5 -i "$out" -frames:v 1 -vf scale=1:1 -f rawvideo -pix_fmt rgb24 - | od -An -tu1 | tr -s ' ')
set -- $c; [ "${1:-0}" -gt 240 ] && [ "${3:-0}" -gt 240 ] && ok "the picture in it" || no "the picture in it" "$c"
mark; click 577 31; sleep 0.3; [ -n "$(ls "$STILLWATER_STORAGE_DIR/$id"/projects 2>/dev/null)" ] || click 945 31; sleep 1
check "kept: both pictures, used or not" "$(python3 -c 'import json,glob,sys; print(*sorted(s["name"] for s in json.load(open(glob.glob(sys.argv[1])[0]))["sources"] if s["still"]))' "$STILLWATER_STORAGE_DIR/$id/projects/*/project.json" 2>&1 | tail -1)" "Card Tall"
shot 07-kept
EOS
cat >"$seed/stacks.sh" <<'EOS'
ed="$XDG_RUNTIME_DIR/stillwater/stack-edits/$id"; n=0
ask() { "$app" $id videoedit --stack "$@" 2>/dev/null | tr '\t\n' ' ;'; }
# out STACK KEY FILE: a copy of FILE in $copy, the item out.
out() { n=$((n + 1)); mkdir -p "$ed/$n"; copy="$ed/$n/$(basename "$3")"; cp "$3" "$copy"; ask edit "$1" "$2" "$copy"; }
# back STACK KEY: done, and the last word on it.
back() { local r=$(ask done "$1" "$2"); local k=40; while [ "$r" = "2 ;" ] && [ $k -gt 0 ]; do sleep 0.25; k=$((k - 1)); r=$(ask done "$1" "$2"); done; echo "$r"; }
keyof() { stack "$1" key | tr '|' '\n' | sed -n "$2p" | tr -d '*'; }
new() { ffmpeg -nostdin -loglevel error -y -f lavfi -i "$1" "${@:3}" "$2.new.${2##*.}" && mv "$2.new.${2##*.}" "$2"; }
pj() { python3 -c 'import json,glob,sys; print(*("%s:%s:%.0f:%dx%d" % (s["name"], s["place"]["in"], s["duration"], s["width"], s["height"]) for s in json.load(open(sorted(glob.glob(sys.argv[1]))[0]))["sources"]))' "$STILLWATER_STORAGE_DIR/$id/projects/*/project.json" 2>&1 | tail -1; }
install_it
start --files "$t/Harbour.mp4" "$t/Fractal.mp4"
hears "two videos" "clips 2 on [0-9]+" 10
sleep 1
check "the videos' stack" "$(stack videos)" "Harbour|Fractal"
check "its files are the originals" "$(stack videos file)" "$t/Harbour.mp4|$t/Fractal.mp4"
check "no pictures yet" "$(stack images)" ""
[ "$(stack music | tr '|' '\n' | wc -l)" -gt 3 ] && [ "$(stack effects | tr '|' '\n' | wc -l)" -gt 3 ] && ok "music and effects" || no "music and effects" "$(stack music)"
check "a video offered" "$(offer videos "$t/Dusk.mp4" | tr '\t\n' ' ;')" "0 1 ;"
check "to the pictures: one taken, the rest not" "$(offer images "$t/Card.png" "$t/Broken.png" "$t/notes.txt" | cut -c1-3 | tr '\t\n' ' ;')" "0 1;1 0;2 0;"
check "to the music: one taken" "$(offer music "$t/Song.wav" "$t/Card.png" | cut -c1-3 | tr '\t\n' ' ;')" "0 1;1 0;"
check "the stacks have them" "$(stack videos)|$(stack images)|$(stack music | cut -d'|' -f1)" "Harbour|Fractal|Dusk|Card|Song"
sum=$(md5sum <"$t/Harbour.mp4")

k=$(keyof videos 1)
check "a video goes out" "$(out videos $k "$t/Harbour.mp4")" "1 ;"
n=1; copy="$ed/1/Harbour.mp4"   # counted in a subshell
check "marked" "$(stack videos)" "Harbour*|Fractal|Dusk"
check "not twice" "$(ask edit videos $k "$copy" | cut -c1)" 0
sleep 0.5; click 921 135; sleep 0.5; shot 01-out
new "testsrc=size=640x360:rate=25" "$copy" -t 3 -c:v libx264 -preset ultrafast -pix_fmt yuv420p
mark; check "it comes back" "$(back videos $k)" "1 ;"
check "the original as it was" "$(md5sum <"$t/Harbour.mp4")" "$sum"
sleep 1; check "the project uses the copy" "$(pj)" "Harbour:own:3:640x360 Fractal:file:5:640x480 Dusk:file:6:1280x720 Card:file:3600:1600x900"
check "the stack too" "$(stack videos path | cut -d'|' -f1)" "media/Harbour.mp4"
shot 02-back
if e=$(said "show error.*" 0); then no "it plays" "$e"; else ok "it plays"; fi

k=$(keyof images 1); out images $k "$t/Card.png" >/dev/null; copy="$ed/2/Card.png"
echo nonsense >"$copy"
r=$(back images $k); case "$r" in "0 "*) ok "nonsense turned down (${r:2})" ;; *) no "nonsense turned down" "$r" ;; esac
check "still out" "$(stack images)" "Card*"
check "discarded" "$(ask discard images $k)$(stack images)" "1 ;Card"

k=$(keyof music 1); out music "$k" "$t/Song.wav" >/dev/null; copy="$ed/3/Song.wav"
new "sine=frequency=200" "$copy" -t 22
check "a sound of one's own" "$(back music "$k")" "1 ;"
check "replaced" "$(stack music | cut -d'|' -f1) $(python3 -c 'import json,sys; print(round(json.load(open(sys.argv[1]))[0]["duration"]))' "$STILLWATER_STORAGE_DIR/$id/sounds/index.json")" "Song 22"
k=$(keyof effects 1); name=$(stack effects | cut -d'|' -f1); f=$(stack effects file | cut -d'|' -f1)
[ -r "$f" ] && ok "a sound of the package's is there to read" || no "a sound of the package's is there to read" "$f"
out effects "$k" "$f" >/dev/null; copy="$ed/4/$(basename "$f")"
new "sine=frequency=990" "$copy" -t 2
check "one of the package's comes back" "$(back effects "$k")" "1 ;"
check "as one's own, beside it" "$(stack effects | cut -d'|' -f1,2)" "$name (edited)|$name"

k=$(keyof images 1); out images $k "$t/Card.png" >/dev/null; copy="$ed/5/Card.png"
click 1199 31; sleep 1.5
check "the window closed" "$(win sw.$id)" none
check "it stays while a picture is out" "$(kill -0 $appid 2>/dev/null && echo runs || echo gone) $(stack images)" "runs Card*"
new "color=c=red:s=800x600" "$copy" -frames:v 1
check "taken in without a window" "$(back images $k)" "1 ;"
for _ in $(seq 30); do kill -0 $appid 2>/dev/null || break; sleep 0.1; done
check "then it ends, and its stacks" "$(kill -0 $appid 2>/dev/null && echo runs || echo gone) $(stack images)" "gone no stacks"
check "the project has it" "$(pj | tr ' ' '\n' | grep Card)" "Card:own:3600:800x600"
check "no copies left" "$(find "$ed" -type f 2>/dev/null | wc -l)" 0
check "offered to a closed app" "$(offer images "$t/Card.png" | cut -c1-3 | tr '\t' ' ')" "0 0"
start; sleep 1; mark; click 157 260; hears "the project opens again" "project open [^ ]+ clips 2"; sleep 1.5; shot 03-again
if e=$(said "(missing|show error).*" 0); then no "with everything there" "$e"; else ok "with everything there"; fi
EOS
cat >"$seed/page.sh" <<'EOS'
install_it
start --files "$t/Harbour.mp4" "$t/Fractal.mp4"
hears "two videos" "clips 2 on [0-9]+" 10
printf '#!/usr/bin/env bash\necho "$1" >%s/edited\nsleep 4; ffmpeg -nostdin -loglevel error -y -f lavfi -i testsrc=size=640x360:rate=25 -t 3 -c:v libx264 -preset ultrafast -pix_fmt yuv420p "$1.n.mp4" && mv "$1.n.mp4" "$1"\nsleep 0.5\n' "$run" >"$run/editor.sh"
chmod +x "$run/editor.sh"; mkdir -p "$HOME/.local/share/applications"
printf '[Desktop Entry]\nType=Application\nName=Stand-in editor\nExec=%s/editor.sh %%f\nMimeType=video/mp4;\n' "$run" >"$HOME/.local/share/applications/standin.desktop"
printf '[Default Applications]\nvideo/mp4=standin.desktop\n' | tee "$cfg/mimeapps.list" >"$HOME/.local/share/applications/mimeapps.list"
sum=$(md5sum <"$t/Fractal.mp4")   # the first by name
stillwater-files-neo stack://$id/videos >>$run/files.log 2>&1 &
window stillwater-files-neo; sleep 2; shot 01-page
click $((wx + 500)) $((wy + 500)); click $((wx + ww - 24)) $((wy + wh - 22)); sleep 0.5; shot 02-stacks-menu; key $ESC
click $((wx + 315)) $((wy + 180)) right; sleep 1; shot 03-item
click ${WITH:-$((wx + 1055)) $((wy + 235))}; shot 04-with; key 28; sleep 1.5
check "out" "$(stack videos)" "Harbour|Fractal*"
check "the editor has a copy" "$(grep -c "stack-edits/$id/" "$run/edited" 2>/dev/null)" 1
shot 05-out
for _ in $(seq 40); do [ "$(stack videos)" = "Harbour|Fractal" ] && break; sleep 0.25; done
check "back when the editor ends" "$(stack videos path | cut -d'|' -f2)" "media/Fractal.mp4"
check "the original as it was" "$(md5sum <"$t/Fractal.mp4")" "$sum"
sleep 1; shot 06-back
EOS

one() {
    rm -rf "/tmp/msc-ve-$1"
    STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS="/tmp/msc-ve-$1/shots" \
        "$root/scripts/headless-shell.sh" -t "${SECS:-100}" -s true -p "$plugin" -n "ve-$1" -- \
        "mkdir -p /tmp/msc-ve-$1/shots; (. $seed/common.sh; . $seed/$1.sh; echo finished) >/tmp/msc-ve-$1/answers.txt 2>&1; \$MSC_BIN msg quit" >"$seed/$1.out" 2>&1 || true
}
for g in $groups; do
    while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-2}" ]; do wait -n || true; done
    one "$g" &
done
wait
bad=0
for g in $groups; do
    a="/tmp/msc-ve-$g/answers.txt"
    sed "s/^/$g: /" "$a"
    grep -qx finished "$a" || { echo "$g: FAIL cut off"; bad=1; }
    if grep -q '^FAIL' "$a"; then bad=1; fi
    if grep -a -iE "panic|trap|asan|unreachable" "/tmp/msc-ve-$g/app.log"; then bad=1; fi
done
exit $bad
