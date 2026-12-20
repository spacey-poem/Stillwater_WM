#!/usr/bin/env bash
# Image Edit's update, headless, as a person meets it:
#   1.0.0 installed by the installer (turned on, a folder grant, its storage), running;
#   ImageEdit-<new>.swapp opened from Downloads in Files: replaced at once ("Updated"), the grant,
#   the on state and the storage kept, the running app left alone, the next start on the new one;
#   the same version opened again: "is installed already", nothing replaced;
#   the old 1.0.0 opened: Files asks first ("The installed version is newer");
#   a newer one signed by someone else, then one not signed: refused, nothing replaced.
# The images are signed here with a throwaway key (docs/plugins.md "Signed packages").
# The new image is the built one (its manifest's version must be above 1.0.0); 1.0.0 is made here
# from its package folder. Answers and screenshots in /tmp/msc-plugin-imageedit-update/.
#   scripts/probe/plugin_imageedit_update.sh [PLUGIN.so] [ImageEdit.swapp]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
image="${2:-$root/../imageedit-app/out/ImageEdit.swapp}"
app="$root/build/tools/app-host/stillwater-app"
files="$root/build/tools/files-neo/stillwater-files-neo"
pkgtool="$root/build/libs/plugins/stillwater-pkg"
for f in "$app" "$image" "$files" "$pkgtool"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"

# The old version, from the new image's own contents.
"$pkgtool" info "$image" | head -1
mkdir -p "$seed/v1"
python3 - "$image" "$seed/v1" <<'EOF'
import json, struct, sys, zipfile
# .swapp is a stored (uncompressed) zip: read it as one.
with zipfile.ZipFile(sys.argv[1]) as z: z.extractall(sys.argv[2])
p = sys.argv[2] + "/manifest.json"
m = json.load(open(p))
print("new version:", m["version"])
m["version"] = "1.0.0"
json.dump(m, open(p, "w"), indent=2)
EOF
XDG_CONFIG_HOME="$seed/author" "$pkgtool" keygen >/dev/null
XDG_CONFIG_HOME="$seed/stranger" "$pkgtool" keygen >/dev/null
mkdir -p "$seed/v2" "$seed/v9"
python3 - "$image" "$seed/v2" "$seed/v9" <<'EOF'
import json, sys, zipfile
for d in sys.argv[2:]:
    with zipfile.ZipFile(sys.argv[1]) as z: z.extractall(d)
p = sys.argv[3] + "/manifest.json"
m = json.load(open(p)); m["version"] = "9.0.0"; json.dump(m, open(p, "w"), indent=2)
EOF
XDG_CONFIG_HOME="$seed/author" "$pkgtool" pack "$seed/v1" "$seed/ImageEdit-1.0.0.swapp" >/dev/null
XDG_CONFIG_HOME="$seed/author" "$pkgtool" pack "$seed/v2" "$seed/new.swapp" >/dev/null
XDG_CONFIG_HOME="$seed/stranger" "$pkgtool" pack "$seed/v9" "$seed/stranger.swapp" >/dev/null
"$pkgtool" pack --unsigned "$seed/v9" "$seed/unsigned.swapp" 2>/dev/null >&2
"$pkgtool" pack --unsigned "$seed/v1" "$seed/v1-unsigned.swapp" 2>/dev/null >&2
image="$seed/new.swapp"
new="$(python3 -c 'import json,zipfile,sys; print(json.loads(zipfile.ZipFile(sys.argv[1]).read("manifest.json"))["version"])' "$image")"

mkdir -p "$seed/bin" && ln -s "$app" "$seed/bin/stillwater-app" && ln -s "$files" "$seed/bin/stillwater-files-neo" && ln -s "$pkgtool" "$seed/bin/stillwater-pkg"
cat >"$seed/drive.sh" <<EOS
set -u
export PATH="$seed/bin:\$PATH"
run=/tmp/msc-plugin-imageedit-update
m() { "\$MSC_BIN" msg "\$@"; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
key() { m testkey \$1 >/dev/null; sleep 0.3; }
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
state() {
    echo "  installed: \$(stillwater-pkg list 2>/dev/null | awk '\$1 == "dev.stillwater.imageedit" { print \$2, \$3 }')"
    echo "  Applications: \$(ls "\$HOME/Applications" 2>/dev/null | tr '\n' '|')  Downloads: \$(ls "\$HOME/Downloads" 2>/dev/null | tr '\n' '|')"
    python3 -c 'import json,sys; e=json.load(open(sys.argv[1]))["enabled"].get("dev.stillwater.imageedit"); print("  its entry:", json.dumps(e, sort_keys=True))' "\$cfg/stillwater/plugins.json"
    echo "  its storage: \$(ls "\$STILLWATER_STORAGE_DIR/dev.stillwater.imageedit" 2>/dev/null | tr '\n' ' ')"
}
# Files on one image in Downloads, Enter: what a double-click does.
open_in_files() {
    stillwater-files-neo --select "\$HOME/Downloads/\$1" >>\$run/files.log 2>&1 &
    fpid=\$!
    sleep 6
    read -r fx fy fw fh < <(win stillwater-files-neo)
    [ "\$fx" = none ] && { echo "  NO FILES WINDOW"; return; }
    click \$((fx + fw * 47 / 100)) \$((fy + 26))   # its header: the keyboard to Files, the selection kept
    key 28         # Enter
    sleep 2
}
close_files() { kill \$fpid 2>/dev/null; sleep 1; }
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads" "\$HOME/Pictures"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
sleep 15
: >\$run/app.log
{
echo "--- 1.0.0 through the installer"
cp "$seed/ImageEdit-1.0.0.swapp" "\$HOME/Downloads/ImageEdit.swapp"
stillwater-app --install "\$HOME/Downloads/ImageEdit.swapp" --move >>\$run/app.log 2>&1 &
sleep 4
touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/00-installer.png"
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Install
sleep 2
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && key 1   # Escape
python3 - "\$cfg/stillwater/plugins.json" "\$HOME/Pictures" <<'PY'
import json, sys
p, pics = sys.argv[1], sys.argv[2]
d = json.load(open(p))
d["enabled"].setdefault("dev.stillwater.imageedit", {})["folders"] = {"exports": {"path": pics, "access": "read-write"}}
json.dump(d, open(p, "w"))
PY
mkdir -p "\$STILLWATER_STORAGE_DIR/dev.stillwater.imageedit/projects/kept" && echo '{}' >"\$STILLWATER_STORAGE_DIR/dev.stillwater.imageedit/projects/kept/project.json"
state
echo "--- 1.0.0 running"
stillwater-app dev.stillwater.imageedit imageedit >>\$run/app.log 2>&1 &
apid=\$!
sleep 5
echo "  window: \$(win sw.dev.stillwater.imageedit)"
echo "--- $new from Downloads, opened in Files"
cp "$image" "\$HOME/Downloads/ImageEdit-$new.swapp"
open_in_files "ImageEdit-$new.swapp"
} >>\$run/answers.txt 2>&1
shot 01-updated
{
state
echo "  the running 1.0.0: \$(kill -0 \$apid 2>/dev/null && echo still running || echo gone)"
close_files
echo "--- $new again: the same version"
cp "$image" "\$HOME/Downloads/ImageEdit-$new.swapp"
before=\$(stat -c '%i %Y' "\$HOME/Applications/"*.swapp)
open_in_files "ImageEdit-$new.swapp"
} >>\$run/answers.txt 2>&1
shot 02-same-version
{
after=\$(stat -c '%i %Y' "\$HOME/Applications/"*.swapp)
[ "\$before" = "\$after" ] && echo "  installed image untouched" || echo "  INSTALLED IMAGE REPLACED"
state
close_files
echo "--- 1.0.0 from Downloads: older, asks"
cp "$seed/ImageEdit-1.0.0.swapp" "\$HOME/Downloads/ImageEdit-1.0.0.swapp"
open_in_files "ImageEdit-1.0.0.swapp"
} >>\$run/answers.txt 2>&1
shot 03-older-asks
{
key 1   # Escape: keep $new
sleep 1
state
close_files
for who in stranger unsigned; do
    echo "--- 9.0.0, \$who"
    cp "$seed/\$who.swapp" "\$HOME/Downloads/ImageEdit-9-\$who.swapp"
    open_in_files "ImageEdit-9-\$who.swapp"
    touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/05-\$who.png"
    key 1
    state
    close_files
    stillwater-pkg install "\$HOME/Downloads/ImageEdit-9-\$who.swapp" 2>&1 | sed 's/^/  /'
done
echo "--- the next start runs $new"
kill \$apid 2>/dev/null; sleep 2
# Any program of the person's can write to the unpacked copy: the signed code must run all the same.
for v in "\${XDG_CACHE_HOME:-\$HOME/.cache}/stillwater/packages/"dev.stillwater.imageedit-*/app.wasm; do echo garbage >"\$v"; done
stillwater-app dev.stillwater.imageedit imageedit >>\$run/app.log 2>&1 &
sleep 5
echo "  window, its unpacked copy damaged: \$(win sw.dev.stillwater.imageedit)"
echo "  views: \$(ls "\${XDG_CACHE_HOME:-\$HOME/.cache}/stillwater/packages" | grep imageedit | tr '\n' ' ')"
} >>\$run/answers.txt 2>&1
shot 04-new-running
{
echo "--- one nobody can vouch for: installed unsigned, then a newer one opened"
pkill -P \$\$ stillwater-app 2>/dev/null
stillwater-pkg list >/dev/null
python3 - "\$cfg/stillwater/plugins.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1])); d.pop("publishers", None); json.dump(d, open(sys.argv[1], "w"))
PY
rm -f "\$HOME/Applications/"*.swapp; cp "$seed/v1-unsigned.swapp" "\$HOME/Applications/Image Edit.swapp"
sleep 2
open_in_files "ImageEdit-9-unsigned.swapp"
sleep 3
echo "  the installer asks: \$(win myshell-dialog:stillwater-installer)"
state
} >>\$run/answers.txt 2>&1
shot 06-unconfirmed
{
echo "--- warnings"
grep -a -i -E "warn|error|panic|trap" \$run/app.log | grep -v "took [0-9]* ms" | tail -10
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-plugin-imageedit-update
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-imageedit-update/shots \
    "$root/scripts/headless-shell.sh" -t 225 -s true -p "$plugin" -n plugin-imageedit-update -C "$seed/cfg" -- "mkdir -p /tmp/msc-plugin-imageedit-update/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-imageedit-update/answers.txt"
