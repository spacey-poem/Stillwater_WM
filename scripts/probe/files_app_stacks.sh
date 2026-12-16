#!/usr/bin/env bash
# An app's stack in Files (sdk/wit/stacks.wit; tools/app-host/stacks.cpp, tools/files-neo/stacks_ui.cpp),
# headless, with Image Edit (../imageedit-app) as the app:
#   ImageEdit.swapp installed -> Image Edit on Harbour.jpg, Ctrl+S (the project "Harbour": its stack
#   "current" published to $XDG_RUNTIME_DIR/stillwater/app-stacks) -> Files on ~/Pictures/Trip, all
#   selected and copied -> the stacks button: the app's stack in its menu -> its page (the app's
#   files, from its storage, by layer name) -> Ctrl+V: the copies offered; Files turns the text file
#   down itself, Image Edit takes the pictures as layers and turns down a broken one -> the answers'
#   toast, the stack's new items. Then Image Edit quit and Ctrl+V again: it starts for the offer,
#   opens the project, takes them.
# Storage is STILLWATER_STORAGE_DIR (plain folders). Answers and screenshots in /tmp/msc-files-app-stacks/.
#   scripts/probe/files_app_stacks.sh [PLUGIN.so] [ImageEdit.swapp]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
image="${2:-$root/../imageedit-app/out/ImageEdit.swapp}"
app="$root/build/tools/app-host/stillwater-app"
files="$root/build/tools/files-neo/stillwater-files-neo"
for f in "$plugin" "$app" "$image" "$files"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
command -v ffmpeg >/dev/null || { echo "no ffmpeg" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg" "$seed/pics"
ff() { ffmpeg -nostdin -loglevel error -y "$@"; }
ff -f lavfi -i "testsrc2=size=1600x1000" -frames:v 1 -q:v 3 "$seed/pics/Harbour.jpg"
ff -f lavfi -i "color=c=0x3080ff@0.6:s=640x480,format=rgba,drawbox=x=120:y=90:w=400:h=300:color=0xffd000@1:t=fill" -frames:v 1 "$seed/pics/Badge.png"
ff -f lavfi -i "mandelbrot=size=900x700" -frames:v 1 "$seed/pics/Fractal.webp"
printf 'not a picture at all' >"$seed/pics/Broken.png"
printf 'a list\n' >"$seed/pics/notes.txt"

mkdir -p "$seed/bin" && ln -s "$app" "$seed/bin/stillwater-app" && ln -s "$files" "$seed/bin/stillwater-files-neo"
cat >"$seed/drive.sh" <<EOS
set -u
export PATH="$seed/bin:\$PATH"
run=/tmp/msc-files-app-stacks
m() { "\$MSC_BIN" msg "\$@"; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
key() { m testkey \$1 >/dev/null; sleep 0.3; }
chord() { local last=\${@: -1}; local mods=("\${@:1:\$#-1}"); for k in "\${mods[@]}"; do m testkey \$k press >/dev/null; done; sleep 0.1
    m testkey \$last >/dev/null; sleep 0.1; for k in "\${mods[@]}"; do m testkey \$k release >/dev/null; done; sleep 1.2; }
CTRL=29
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
reg="\$XDG_RUNTIME_DIR/stillwater/app-stacks/dev.stillwater.imageedit.json"
show() { python3 -c 'import json,sys
try: d = json.load(open(sys.argv[1]))
except Exception as e: print("  (no app stacks:", e, ")"); sys.exit()
for s in d["stacks"]: print("  app stack", d["name"], repr(s["title"]), "stack://" + d["package"] + "/" + s["id"], s["accepts"], [i["name"] for i in s["items"]])' "\$reg"; }
procs() { ps -eo pid,args | grep -a "[s]tillwater-app dev.stillwater.imageedit" | sed "s/^ *\([0-9]*\) .*imageedit\(.*\)/  pid \1:\2/"; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads" "\$HOME/Pictures/Trip"
cp "$seed/pics/"* "\$HOME/Pictures/Trip/"
cp "$image" "\$HOME/Downloads/ImageEdit.swapp"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
t="\$HOME/Pictures/Trip"
sleep 15
: >\$run/app.log
{
echo "--- the installer"
"$app" --install "\$HOME/Downloads/ImageEdit.swapp" --move >>\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Install
sleep 2
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && chord 1
echo "--- Image Edit on Harbour.jpg, Ctrl+S: the project, its stack"
"$app" dev.stillwater.imageedit imageedit --files "\$t/Harbour.jpg" >>\$run/app.log 2>&1 &
sleep 7
read -r ex ey ew eh < <(win sw.dev.stillwater.imageedit)
echo "image edit window: \$ex \$ey \$ew \$eh"
click \$((ex + ew / 2)) \$((ey + 16))
chord \$CTRL 31   # Ctrl+S
sleep 2
show
} >>\$run/answers.txt 2>&1
shot 01-imageedit
{
echo "--- Files on Trip: all selected, copied"
stillwater-files-neo "\$t" >>\$run/files.log 2>&1 &
sleep 6
read -r wx wy ww wh < <(win stillwater-files-neo)
echo "files window: \$wx \$wy \$ww \$wh"
click \$((wx + 400)) \$((wy + 600))   # the folder's background: the keyboard to Files
chord \$CTRL 30   # Ctrl+A
chord \$CTRL 46   # Ctrl+C
bx=\$((wx + ww - 24)); by=\$((wy + wh - 22))
click \$bx \$by   # the stacks button
} >>\$run/answers.txt 2>&1
shot 02-stacks-menu
{
echo "--- the app's stack: its page"
click \$((bx - 100)) \$((by - ${ROW:-43}))
} >>\$run/answers.txt 2>&1
shot 03-app-stack-page
{
echo "--- Ctrl+V: the copies offered to Image Edit (running)"
procs
click \$((wx + 600)) \$((wy + wh - 120))   # the page's background
chord \$CTRL 47
} >>\$run/answers.txt 2>&1
shot 04-offering
sleep 0.5
shot 05-answered
{
sleep 2
show
grep -a -i "offer" \$run/app.log | sed 's/^.*info: /  app: /' | tail -2
} >>\$run/answers.txt 2>&1
{
echo "--- Image Edit quit; Ctrl+V again: it starts for the offer"
pkill -TERM -f "stillwater-app dev.stillwater.imageedit" || true
sleep 2
procs; echo "  (none running above)"
click \$((wx + 600)) \$((wy + wh - 120))
chord \$CTRL 47
} >>\$run/answers.txt 2>&1
for k in 1 2 3; do sleep 1; shot 06-started-for-offer-\$k; done
{
sleep 3
procs
show
} >>\$run/answers.txt 2>&1
shot 07-after
{
echo "--- warnings"
grep -a -i -E "error|warn|abort|segv" \$run/files.log | tail -5
grep -a -i -E "error|warn|abort|segv|trap" \$run/app.log | tail -5
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-files-app-stacks
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-files-app-stacks/shots \
    "$root/scripts/headless-shell.sh" -t 150 -s true -p "$plugin" -n files-app-stacks -C "$seed/cfg" -- "mkdir -p /tmp/msc-files-app-stacks/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-files-app-stacks/answers.txt"
cat /tmp/msc-files-app-stacks/answers.txt 2>/dev/null
