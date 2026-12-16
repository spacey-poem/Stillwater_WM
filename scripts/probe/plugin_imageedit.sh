#!/usr/bin/env bash
# Image Edit (~/Workspace/Stillwater_WM/imageedit-app, dev.stillwater.imageedit), headless, as a
# person meets it:
#   ImageEdit.swapp in ~/Downloads -> the installer (its review names the Files entry it adds) ->
#   Install. Files on three pictures, all selected, the selection's page (Ctrl+Menu): a click on
#   "Edit 3 pictures" (stillwater-app <pkg> imageedit --files A B C) opens them in one
#   document: the first fills the canvas, the others layers on it. Then real input: the rectangle
#   marquee dragged on the canvas, Ctrl+J (the selection to a new layer), Ctrl+S (the project, in
#   the app's own storage), Ctrl+E (exported to Pictures/Edits through the folder grant). Then one
#   picture alone and Ctrl+Shift+S: "<name> (edited).jpg" beside it, the original untouched.
# Storage is STILLWATER_STORAGE_DIR (plain folders). Answers and screenshots in /tmp/msc-plugin-imageedit/.
#   scripts/probe/plugin_imageedit.sh [PLUGIN.so] [ImageEdit.swapp]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
image="${2:-$root/../imageedit-app/out/ImageEdit.swapp}"
app="$root/build/tools/app-host/stillwater-app"
files="$root/build/tools/files-neo/stillwater-files-neo"
for f in "$app" "$image" "$files"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
command -v ffmpeg >/dev/null || { echo "no ffmpeg" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg" "$seed/pics"
ff() { ffmpeg -nostdin -loglevel error -y "$@"; }
ff -f lavfi -i "testsrc2=size=1600x1000" -frames:v 1 -q:v 3 "$seed/pics/Harbour.jpg"
ff -f lavfi -i "color=c=0x3080ff@0.6:s=640x480,format=rgba,drawbox=x=120:y=90:w=400:h=300:color=0xffd000@1:t=fill" -frames:v 1 "$seed/pics/Badge.png"
ff -f lavfi -i "mandelbrot=size=900x700" -frames:v 1 "$seed/pics/Fractal.webp"

mkdir -p "$seed/bin" && ln -s "$app" "$seed/bin/stillwater-app" && ln -s "$files" "$seed/bin/stillwater-files-neo"
cat >"$seed/drive.sh" <<EOS
set -u
export PATH="$seed/bin:\$PATH"
run=/tmp/msc-plugin-imageedit
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5 >/dev/null; sleep 0.1; m pointer 6 6 >/dev/null; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
drag() { m pointer \$1 \$2 >/dev/null; sleep 0.2; m pointer \$1 \$2 press >/dev/null; sleep 0.1
    for k in 1 2 3 4 5 6; do m pointer \$(( \$1 + (\$3 - \$1) * k / 6 )) \$(( \$2 + (\$4 - \$2) * k / 6 )) >/dev/null; sleep 0.05; done
    m pointer \$3 \$4 release >/dev/null; sleep 0.8; }
# Real keys (evdev codes): key CODE, or chord MOD... CODE.
key() { m testkey \$1 >/dev/null; sleep 0.3; }
chord() { local last=\${@: -1}; local mods=("\${@:1:\$#-1}"); for k in "\${mods[@]}"; do m testkey \$k press >/dev/null; done; sleep 0.1
    m testkey \$last >/dev/null; sleep 0.1; for k in "\${mods[@]}"; do m testkey \$k release >/dev/null; done; sleep 1.2; }
CTRL=29; SHIFT=42
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
said() { grep -a "\$1" \$run/app.log | sed 's/^.*imageedit[^ ]* info: //' | tail -\${2:-1}; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads" "\$HOME/Pictures/Trip"
cp "$seed/pics/"* "\$HOME/Pictures/Trip/"
cp "$image" "\$HOME/Downloads/ImageEdit.swapp"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
sleep 15
: >\$run/app.log
{
echo "--- the installer: ImageEdit.swapp from Downloads"
"$app" --install "\$HOME/Downloads/ImageEdit.swapp" --move >>\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer window: \$ix \$iy \$iw \$ih"
} >>\$run/answers.txt 2>&1
shot 01-install-review
{
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Install
sleep 2
echo "in Applications: \$(ls "\$HOME/Applications" 2>/dev/null | tr '\n' ' ')"
python3 -c 'import json,sys; e=json.load(open(sys.argv[1]))["enabled"].get("dev.stillwater.imageedit"); print("turned on:", e)' "\$cfg/stillwater/plugins.json"
echo "its storage: \$(ls -d "\$STILLWATER_STORAGE_DIR"/* 2>/dev/null | xargs -n1 basename | tr '\n' ' ')"
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && chord 1   # Escape closes the installer
# Exports go to Pictures, as the folder picker would grant it.
python3 - "\$cfg/stillwater/plugins.json" "\$HOME/Pictures" <<'PY'
import json, sys
p, pics = sys.argv[1], sys.argv[2]
d = json.load(open(p))
d["enabled"].setdefault("dev.stillwater.imageedit", {})["folders"] = {"exports": {"path": pics, "access": "read-write"}}
json.dump(d, open(p, "w"))
PY
echo "--- Files: three pictures selected, the selection's menu"
t="\$HOME/Pictures/Trip"
stillwater-files-neo --select "\$t/Harbour.jpg" --select "\$t/Badge.png" --select "\$t/Fractal.webp" >>\$run/files.log 2>&1 &
sleep 6
click 120 31        # the header: the keyboard to Files, the selection kept
chord \$CTRL 127   # Ctrl+Menu: the selection's page, with the plugins' entries
} >>\$run/answers.txt 2>&1
shot 02-files-menu
{
echo "--- a click on 'Edit 3 pictures' (the first entry of the selection's page)"
click 861 268
sleep 14   # the app's log goes where Files sends it (nowhere): the files on disk tell
ps -eo pid,args | grep -a "[s]tillwater-app" | sed "s/^/  /"
said "opened " 1; said "layers " 1
read -r wx wy ww wh < <(win sw.dev.stillwater.imageedit)
echo "image edit window: \$wx \$wy \$ww \$wh"
[ "\$wx" = none ] && { echo "no Image Edit window: see app.log"; tail -3 \$run/app.log; exit 0; }
nudge
} >>\$run/answers.txt 2>&1
shot 03-opened-three
{
echo "--- the rectangle marquee dragged on the canvas, Ctrl+J"
cx=\$((wx + 52 + (ww - 52 - 316) / 2)); cy=\$((wy + wh / 2))
click \$cx \$cy                     # focus
key 50                             # M: the marquee
drag \$((cx - 120)) \$((cy - 80)) \$((cx + 60)) \$((cy + 70))
said "selection " 1
} >>\$run/answers.txt 2>&1
shot 04-marquee
{
echo "--- the tool strip's tooltip (the brush, hovered), the cursors"
m pointer \$((wx + 26)) \$((wy + 316)) >/dev/null; sleep 0.1; m pointer \$((wx + 27)) \$((wy + 317)) >/dev/null
sleep 1.2
} >>\$run/answers.txt 2>&1
shot 04a-tool-tip
{
m pointer \$((cx + 150)) \$((cy - 150)) >/dev/null; sleep 0.1; m pointer \$((cx + 151)) \$((cy - 150)) >/dev/null   # the marquee: a crosshair
sleep 0.4
} >>\$run/answers.txt 2>&1
shot 04b-cursor-crosshair
{
chord \$CTRL 36                    # Ctrl+J: the selection to a new layer
key 47                             # V: the move tool
m pointer \$((cx - 30)) \$((cy - 5)) >/dev/null; sleep 0.1; m pointer \$((cx - 30)) \$((cy - 4)) >/dev/null   # on the new layer: move
} >>\$run/answers.txt 2>&1
shot 04c-cursor-move
{
# The new layer's bottom-right handle (the marquee's corner): a resize arrow.
m pointer \$((cx + 60)) \$((cy + 70)) >/dev/null; sleep 0.1; m pointer \$((cx + 60)) \$((cy + 70)) >/dev/null
} >>\$run/answers.txt 2>&1
shot 04d-cursor-resize
{
echo "--- Ctrl+S: the project in the app's own storage"
chord \$CTRL 31
sleep 2
said "project saved" 1
pj=\$(ls -d "\$STILLWATER_STORAGE_DIR/dev.stillwater.imageedit/projects/"* 2>/dev/null | head -1)
echo "project files: \$(cd "\$pj" 2>/dev/null && find . -type f | sort | tr '\n' ' ')"
python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); print("project layers:", [l.get("kind") for l in d["layers"]], "canvas", d["w"], d["h"])' "\$pj/project.json" 2>&1
echo "--- Ctrl+E: exported to Pictures/Edits"
chord \$CTRL 18
sleep 2
said "exported" 1
echo "in Edits: \$(ls "\$HOME/Pictures/Edits" 2>&1 | tr '\n' '|')"
} >>\$run/answers.txt 2>&1
shot 05-saved
{
echo "--- one picture alone, Ctrl+Shift+S: a copy beside it"
# Close the three-picture window first: a running Image Edit takes more files into its open document.
click \$((wx + ww - 22)) \$((wy + 26))
sleep 3
echo "still running after close: \$(ps -eo args | grep -a -c "[s]tillwater-app dev.stillwater.imageedit")"
before=\$(md5sum "\$t/Harbour.jpg" | cut -d' ' -f1)
"$app" dev.stillwater.imageedit imageedit --files "\$t/Harbour.jpg" >>\$run/app.log 2>&1 &
sleep 5
said "opened " 1; said "layers " 1
click \$cx \$cy
key 20                             # T: the text tool
click \$cx \$((cy - 100))          # a text there, typed into
chord 1                            # Escape: done typing
chord \$CTRL \$SHIFT 31
sleep 2
said "saved beside" 1
echo "in Trip: \$(ls "\$t" | tr '\n' '|')"
after=\$(md5sum "\$t/Harbour.jpg" | cut -d' ' -f1)
[ "\$before" = "\$after" ] && echo "original unchanged" || echo "ORIGINAL CHANGED"
python3 -c 'import struct,sys; b=open(sys.argv[1],"rb").read(); print("copy:", len(b), "bytes, jpeg" if b[:2]==b"\xff\xd8" else "not a jpeg")' "\$t/Harbour (edited).jpg" 2>&1
} >>\$run/answers.txt 2>&1
shot 06-beside
{
echo "--- warnings"
grep -a -i -E "warn|error|panic|trap" \$run/app.log | grep -v "took [0-9]* ms" | tail -10
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-plugin-imageedit
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-imageedit/shots \
    "$root/scripts/headless-shell.sh" -t 170 -s true -p "$plugin" -n plugin-imageedit -C "$seed/cfg" -- "mkdir -p /tmp/msc-plugin-imageedit/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-imageedit/answers.txt"
