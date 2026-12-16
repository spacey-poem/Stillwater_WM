#!/usr/bin/env bash
# File stacks in Files (tools/files-neo: stacks.cpp, stacks_ui.cpp), headless, as a person meets them:
#   two files selected in ~/Documents/Tax -> the status bar's stacks button: its menu -> "New stack of
#   2 items" -> the stack's page (its toolbar above its files) with its name asked -> "tax" + Enter ->
#   the address follows the name. A third file added from its own menu (Add to stack…), one file
#   deleted on disk (shown not found, kept), the list view (its Folder column), the toolbar's name
#   (the menu of stacks), Remove for the selection, then Remove the stack and its Undo.
# Answers and screenshots in /tmp/msc-files-stacks/.
#   scripts/probe/files_stacks.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
files="$root/build/tools/files-neo/stillwater-files-neo"
for f in "$plugin" "$files"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-files-stacks
m() { "\$MSC_BIN" msg "\$@"; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
key() { m testkey \$1 >/dev/null; sleep 0.25; }
chord() { local last=\${@: -1}; local mods=("\${@:1:\$#-1}"); for k in "\${mods[@]}"; do m testkey \$k press >/dev/null; done; sleep 0.1
    m testkey \$last >/dev/null; sleep 0.1; for k in "\${mods[@]}"; do m testkey \$k release >/dev/null; done; sleep 1.0; }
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
stacks="\${XDG_DATA_HOME:-\$HOME/.local/share}/myshell/stacks.json"
show() { python3 -c 'import json,sys
try: d = json.load(open(sys.argv[1]))
except Exception as e: print("  (no stacks.json:", e, ")"); sys.exit()
for s in d["stacks"]: print("  stack", s["name"], "stack://" + s["slug"], [i["path"].rsplit("/", 1)[1] for i in s["items"]])
if not d["stacks"]: print("  (no stacks)")' "\$stacks"; }
t="\$HOME/Documents/Tax"
mkdir -p "\$t" "\$HOME/Pictures"
for n in receipts.txt summary.txt notes.md; do echo "\$n" >"\$t/\$n"; done
python3 -c 'import zlib,struct,sys
w,h=64,48; raw=b"".join(b"\x00"+b"".join(bytes([(x*4)%256,(y*5)%256,160]) for x in range(w)) for y in range(h))
c=lambda t,d: struct.pack(">I",len(d))+t+d+struct.pack(">I",zlib.crc32(t+d)&0xffffffff)
open(sys.argv[1],"wb").write(b"\x89PNG\r\n\x1a\n"+c(b"IHDR",struct.pack(">IIBBBBB",w,h,8,2,0,0,0))+c(b"IDAT",zlib.compress(raw))+c(b"IEND",b""))' "\$HOME/Pictures/Scan.png"
sleep 8
{
echo "--- Files on ~/Documents/Tax, two files selected"
"$files" --select "\$t/receipts.txt" --select "\$t/summary.txt" >>\$run/files.log 2>&1 &
sleep 6
read -r wx wy ww wh < <(win stillwater-files-neo)
echo "files window: \$wx \$wy \$ww \$wh"
bx=\$((wx + ww - 24)); by=\$((wy + wh - 22))   # the status bar's stacks button
click \$bx \$by
} >>\$run/answers.txt 2>&1
shot 01-stacks-menu
{
echo "--- New stack of 2 items: its page, its name asked"
click \$((bx - 100)) \$((by - 84))
} >>\$run/answers.txt 2>&1
shot 02-name-asked
{
for k in 20 30 45; do key \$k; done   # t a x (the suggestion selected: replaced)
} >>\$run/answers.txt 2>&1
shot 03-name-typed
{
key 28   # Enter
show
} >>\$run/answers.txt 2>&1
shot 04-stack-page
{
echo "--- the toolbar's name: the menu of stacks"
click \$((wx + 330)) \$((wy + 74))
} >>\$run/answers.txt 2>&1
shot 05-toolbar-menu
{
chord 1   # Escape
echo "--- back to the folder: notes.md alone, More, Add to stack…"
chord 56 105   # Alt+Left: back
sleep 1
click \$((wx + 460)) \$((wy + 110))   # receipts.txt: copied (Ctrl+C), for a paste into the stack later
chord \$CTRL 46
click \$((wx + 460)) \$((wy + 110))   # and unselected
click \$((wx + 327)) \$((wy + 110))   # notes.md (the selection was cleared by the navigation)
click \$((wx + ww - 66)) \$by         # More (left of the stacks button)
} >>\$run/answers.txt 2>&1
shot 06-more-menu
{
echo "--- Add to stack…: where to"
click \$((wx + ww - 140)) \$((wy + 501))
} >>\$run/answers.txt 2>&1
shot 07-add-to-menu
{
click \$((wx + ww - 120)) \$((wy + 563))   # tax
show
} >>\$run/answers.txt 2>&1
shot 08-added-toast
{
echo "--- the stacks button: tax"
click \$bx \$by
} >>\$run/answers.txt 2>&1
shot 09-menu-with-stack
{
click \$((bx - 100)) \$((by - 43))
} >>\$run/answers.txt 2>&1
shot 10-three-items
{
echo "--- summary.txt deleted on disk: not found, kept"
rm "\$t/summary.txt"
sleep 3
show
} >>\$run/answers.txt 2>&1
shot 11-missing
{
echo "--- the list view: the Folder column"
chord \$CTRL 3   # Ctrl+2
} >>\$run/answers.txt 2>&1
shot 12-list
{
echo "--- receipts selected: Remove in the toolbar"
click \$((wx + 330)) \$((wy + 210))   # the second row: receipts.txt (sorted by name)
} >>\$run/answers.txt 2>&1
shot 13-selected
{
echo "--- Remove 1 item (the toolbar's pill)"
click \$((wx + 728)) \$((wy + 83))
show
} >>\$run/answers.txt 2>&1
shot 13b-removed-one
{
echo "--- Remove the stack"
click \$((wx + 906)) \$((wy + 84))
show
} >>\$run/answers.txt 2>&1
shot 14-stack-removed
{
echo "--- Undo: the stack and its page back"
click \$((wx + ww - 91)) \$((wy + wh - 81))
show
} >>\$run/answers.txt 2>&1
shot 15-undone
{
echo "--- Ctrl+V on its page: the copied receipts.txt added"
click \$((wx + 600)) \$((wy + 500))   # the page's background: the keyboard to the view
chord \$CTRL 47
show
} >>\$run/answers.txt 2>&1
shot 16-pasted
{
echo "--- warnings"
grep -a -i -E "error|warn|abort|segv" \$run/files.log | tail -5
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-files-stacks
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-files-stacks/shots \
    "$root/scripts/headless-shell.sh" -t 150 -s true -p "$plugin" -n files-stacks -C "$seed/cfg" -- "mkdir -p /tmp/msc-files-stacks/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-files-stacks/answers.txt"
cat /tmp/msc-files-stacks/answers.txt 2>/dev/null
