#!/usr/bin/env bash
# An app's stack in Files (sdk/wit/stacks.wit; tools/app-host/stacks.cpp, tools/files-neo/stacks_ui.cpp),
# headless, with Image Edit (../imageedit-app) as the app:
# Three sessions side by side (ONLY=offer|edit|refuse), each with ImageEdit.swapp installed and Image Edit on
# Harbour.jpg, saved with Ctrl+S (the project "Harbour": its stack "current" in
# $XDG_RUNTIME_DIR/stillwater/app-stacks):
#   offer: Files on ~/Pictures/Trip, all selected and copied -> the stacks button: the app's stack in
#     its menu -> its page (the app's files, from its storage, by layer name) -> Ctrl+V: the copies
#     offered; Files turns the text file down itself, Image Edit takes the pictures as layers and turns
#     down a broken one. Then Image Edit is killed: the stack is gone.
#   edit: the stack's page; "Edit with…" on its picture and a stand-in editor: one that saves and ends
#     (the app takes it by itself), and one that hands the file on (Done).
#   refuse: one that saves nonsense (turned down, then discarded), and one still at it when Image Edit's
#     window closes (the app waits for it, then ends).
# Storage is STILLWATER_STORAGE_DIR (plain folders). Answers and screenshots in /tmp/msc-files-app-stacks-<part>/.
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

cat >"$seed/editor.sh" <<EOE
#!/usr/bin/env bash
# The stand-in editor: what it does is in the file "mode".
echo "\$1" >$seed/\$PART.file
new() { ffmpeg -nostdin -loglevel error -y -f lavfi -i "color=c=\$1:s=\$2" -frames:v 1 "\$f.new.png" && mv "\$f.new.png" "\$f"; }
f="\$1"
case "\$(cat $seed/\$PART.mode)" in
save) sleep 6; new red 640x400; sleep 0.5 ;;
handon) ;;
nonsense) echo "not a picture" >"\$f" ;;
slow) sleep 14; new blue 500x500 ;;
esac
EOE
chmod +x "$seed/editor.sh"
mkdir -p "$seed/bin" && ln -s "$app" "$seed/bin/stillwater-app" && ln -s "$files" "$seed/bin/stillwater-files-neo"
cat >"$seed/drive.sh" <<EOS
set -u
export PATH="$seed/bin:\$PATH"
run=/tmp/msc-files-app-stacks-\$PART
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
for s in d["stacks"]: print("  app stack", d["name"], repr(s["title"]), "stack://" + d["package"] + "/" + s["id"], s["accepts"], [i["name"] + (" (out" + (": " + i["why"] if i["why"] else "") + ")" if i.get("editing") else "") for i in s["items"]])' "\$reg"; }
procs() { ps -eo pid,args | grep -a "[s]tillwater-app dev.stillwater.imageedit.*msc-files-app-stacks-\$PART/" | sed "s/^ *\([0-9]*\) .*imageedit\(.*\)/  pid \1:\2/"; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads" "\$HOME/Pictures/Trip"
cp "$seed/pics/"* "\$HOME/Pictures/Trip/"
cp "$image" "\$HOME/Downloads/ImageEdit.swapp"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
t="\$HOME/Pictures/Trip"
sleep 10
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
if [ "\$PART" = offer ]; then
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
echo "--- Image Edit killed: its stack is gone"
pkill -TERM -f "stillwater-app dev.stillwater.imageedit.*/files-app-stacks-\$PART/|stillwater-app dev.stillwater.imageedit.*msc-files-app-stacks-\$PART" || true
sleep 3
procs; echo "  (none running above)"
"$app" dev.stillwater.imageedit imageedit --offer current --files "\$t/Badge.png"
} >>\$run/answers.txt 2>&1
shot 06-gone
fi
if [ "\$PART" != offer ]; then
edits() { find "\$XDG_RUNTIME_DIR/stillwater/stack-edits" "\$HOME/.cache/stillwater/stack-edits" "\${XDG_CACHE_HOME:-/nonexistent}/stillwater/stack-edits" -type f 2>/dev/null | sort -u | sed 's/^.*stack-edits/  copy: .../'; }
asset() { find "\$STILLWATER_STORAGE_DIR" -path '*assets*' -name '*.png' -exec ffprobe -v error -show_entries stream=width,height -of csv=p=0 {} \; | sort | tr '\n' ' ' | sed 's/^/  pictures: /'; echo; }
mkdir -p "\$HOME/.local/share/applications"
printf '[Desktop Entry]\nType=Application\nName=Stand-in editor\nExec=$seed/editor.sh %%f\nMimeType=image/png;\n' >"\$HOME/.local/share/applications/standin.desktop"
printf '[Default Applications]\nimage/png=standin.desktop\n' | tee "\$cfg/mimeapps.list" >"\$HOME/.local/share/applications/mimeapps.list"
# The item's page (a right click), its "Edit with…", the dialog's default app, back to the stack.
edit() { m pointer \$ix \$iy >/dev/null; sleep 0.2; m pointer \$ix \$iy press right >/dev/null; m pointer \$ix \$iy release right >/dev/null; sleep 1; [ -n "\${1:-}" ] && shot \$1
    click \$((wx + 1055)) \$((wy + 235)); [ -n "\${1:-}" ] && shot \$1-with; key 28; sleep 1; click \$((wx + 268)) \$((wy + 80)); sleep 0.5; }
{
echo "--- Files on the stack"
stillwater-files-neo stack://dev.stillwater.imageedit/current >>\$run/files.log 2>&1 &
sleep 5
read -r wx wy ww wh < <(win stillwater-files-neo)
echo "files window: \$wx \$wy \$ww \$wh"
ix=\$((wx + 315)); iy=\$((wy + 180))
asset
} >>\$run/answers.txt 2>&1
if [ "\$PART" = edit ]; then
echo "--- Edit with an editor that saves (640x400) and ends" >>\$run/answers.txt
echo save >$seed/\$PART.mode
edit 02-menu
{ show; edits; } >>\$run/answers.txt 2>&1
shot 03-out
{
sleep 5
show; edits; asset
echo "--- one that hands the file on and ends at once; then it is saved (320x200), and Done"
echo handon >$seed/\$PART.mode
edit
sleep 1
show; edits
ffmpeg -nostdin -loglevel error -y -f lavfi -i color=c=green:s=320x200 -frames:v 1 "\$(cat $seed/\$PART.file)"
click \$((wx + 812)) \$((wy + 83))   # Done editing
sleep 2
show; edits; asset
} >>\$run/answers.txt 2>&1
shot 04-done
else
{
echo "--- one that saves nonsense: turned down, still out; discarded"
echo nonsense >$seed/\$PART.mode
edit
sleep 2
show; edits
} >>\$run/answers.txt 2>&1
shot 05-turned-down
{
click \$((wx + 906)) \$((wy + 83))   # Discard the changes
} >>\$run/answers.txt 2>&1
shot 06-discard
{
key 28
sleep 2
show; edits; asset
echo "--- Image Edit's window closed while one is out: it stays until that is back"
echo slow >$seed/\$PART.mode
edit
m plugin windows >/dev/null
"$app" dev.stillwater.imageedit imageedit >>\$run/app.log 2>&1   # its window to the front
sleep 1; click \$((ex + ew - 22)) \$((ey + 26))   # Files, in front, closed: who asked needn't stay
sleep 1; click \$((ex + ew - 22)) \$((ey + 26))   # and Image Edit
sleep 1.5
echo "  its window: \$(win sw.dev.stillwater.imageedit)"; procs; show
sleep 9
asset; edits; procs; show
} >>\$run/answers.txt 2>&1
shot 07-closed
fi
fi
{
echo "--- warnings"
grep -a -i -E "error|warn|abort|segv" \$run/files.log | tail -5
grep -a -i -E "error|warn|abort|segv|trap" \$run/app.log | tail -5
} >>\$run/answers.txt 2>&1
m quit >/dev/null
EOS
chmod +x "$seed/drive.sh"

for part in ${ONLY:-offer edit refuse}; do
    out=/tmp/msc-files-app-stacks-$part
    rm -rf "$out"
    STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=$out/shots \
        "$root/scripts/headless-shell.sh" -t 105 -s true -p "$plugin" -n files-app-stacks-$part -C "$seed/cfg" -- "export PART=$part; mkdir -p $out/shots; bash $seed/drive.sh" >"$seed/$part.log" 2>&1 &
done
wait
for part in ${ONLY:-offer edit refuse}; do
    echo "answers: /tmp/msc-files-app-stacks-$part/answers.txt"
    cat /tmp/msc-files-app-stacks-$part/answers.txt 2>/dev/null
done
