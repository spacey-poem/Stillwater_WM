#!/usr/bin/env bash
# Folder grants (docs/plugins.md "Access"), headless: the runtime test's app as dev.stillwater.apptest
# with the files permission and two folders: "music" (read only, suggest MUSIC) and "notes" (read
# and write, suggest DOCUMENTS). Each start with "files <op> <folder> [path] [more]" is handed to the
# running app, which logs the answer (app.log). It checks: nothing before a grant; the picker
# (screenshot) granting ~/Music with Enter; listing, reading; paths that try to leave the folder
# ("..", absolute, a symlink out, a hidden name) refused, hidden names unlisted; writing a read-only folder refused; the read-write folder's
# write, read, mkdir, rename, remove; Escape cancels and keeps the grant; a grant taken back in
# plugins.json (as Settings' Remove does) is told to the app and stops working; Settings' Folders
# section (screenshot). Answers in /tmp/msc-plugin-folders/.
#   scripts/probe/plugin_folders.sh [PLUGIN.so]
# Needs build/plugin-runtime-test/app.wasm (crates/plugin-runtime/tests/run.sh),
# build/tools/app-host/stillwater-app, build/tools/settings/stillwater-settings.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
settings="$root/build/tools/settings/stillwater-settings"
wasm="$root/build/plugin-runtime-test/app.wasm"
[ -x "$app" ] || { echo "no $app (ninja -C build stillwater-app)" >&2; exit 1; }
[ -f "$wasm" ] || { echo "no $wasm (crates/plugin-runtime/tests/run.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
pkg="$seed/dev.stillwater.apptest"
mkdir -p "$pkg"
cp "$wasm" "$pkg/app.wasm"
cat >"$pkg/manifest.json" <<'EOF'
{
  "id": "dev.stillwater.apptest",
  "name": "App test",
  "version": "0.1.0",
  "sdk": "1",
  "parts": { "app": "app.wasm" },
  "permissions": ["files"],
  "folders": [
    { "id": "music", "title": "Your music library", "access": "read", "suggest": "MUSIC" },
    { "id": "notes", "title": "A folder for its notes", "access": "read-write", "suggest": "DOCUMENTS" }
  ],
  "contributes": {
    "apps": [
      { "id": "notes", "title": "Notes", "icon": "edit_note",
        "windows": [ { "id": "main", "kind": "popout", "size": [420, 520], "minSize": [300, 220] } ] }
    ]
  }
}
EOF

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-folders
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
key() { m testkey "\$@" >/dev/null; sleep 0.15; }
f() { "$app" dev.stillwater.apptest notes files "\$@" >>\$run/app.log 2>&1; sleep 0.6; }
said() { grep -a "files \$1\|folder " \$run/app.log | sed 's/^.*apptest[^ ]* //' | tail -\${2:-1}; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
# The person's files: a music folder (a symlink in it pointing out), a notes folder, a secret beside them.
mkdir -p "\$HOME/Music/Albums" "\$HOME/Notes" "\$cfg/stillwater" "\$HOME/.local/share/stillwater/plugins"
printf 'ID3 not really' >"\$HOME/Music/song.mp3"
printf 'secret' >"\$HOME/secret.txt"
ln -sfn "\$HOME/secret.txt" "\$HOME/Music/out"
mkdir -p "\$HOME/Music/.config"; printf 'token' >"\$HOME/Music/.config/key"; printf 'h' >"\$HOME/Music/.hidden"
printf 'XDG_MUSIC_DIR="\$HOME/Music"\nXDG_DOCUMENTS_DIR="\$HOME/Notes"\n' >"\$cfg/user-dirs.dirs"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
printf '{"enabled": {"dev.stillwater.apptest": {"permissions": ["files"]}}}\n' >"\$cfg/stillwater/plugins.json"
sleep 15
: >\$run/app.log
"$app" dev.stillwater.apptest notes >>\$run/app.log 2>&1 &
sleep 4
{
echo "--- before a grant: nothing"
f status music; said status
f list music ""; said list
echo "--- request: the host's picker opens on ~/Music"
f request music; said request
} >\$run/answers.txt 2>&1
shot picker
{
echo "--- Enter: ~/Music chosen; the app is told and lists it"
key 28; sleep 1.5
said "" 2
echo "--- reading, and paths that try to leave it"
f read music song.mp3; said read
f stat music Albums; said stat
f read music ../secret.txt; said read
f read music /etc/passwd; said read
f read music out; said read
echo "--- hidden names: not listed, not read (an offline bar's storage, ~/.ssh)"
f list music ""; said list
f read music .hidden; said read
f read music .config/key; said read
f read music Albums/../.hidden; said read
echo "--- writing into the read-only folder"
f write music new.txt hi; said write
ls "\$HOME/Music"
echo "--- the read-write folder: request, Enter (~/Notes), write, read, mkdir, rename, remove"
f request notes; sleep 1; key 28; sleep 1.5
said "" 2
f write notes n.txt hello; said write
f read notes n.txt; said read
f mkdir notes sub; said mkdir
f rename notes n.txt sub/m.txt; said rename
f list notes sub; said list
find "\$HOME/Notes" | sort
f rename notes sub/m.txt ../escaped.txt; said rename
f remove notes sub/m.txt; said remove
f remove notes sub; said remove
echo "--- request again, Escape: cancelled, the grant kept"
f request music; sleep 1; key 1; sleep 1
said "" 2
echo "--- taken back in plugins.json (Settings' Remove): told, and refused"
python3 - "\$cfg/stillwater/plugins.json" <<'PY'
import json, sys
p = sys.argv[1]; d = json.load(open(p))
print("before:", json.dumps(d["enabled"]["dev.stillwater.apptest"].get("folders")))
del d["enabled"]["dev.stillwater.apptest"]["folders"]["music"]
json.dump(d, open(p, "w"))
PY
sleep 2.5
said "" 1
f list music ""; said list
f status notes; said status
"$settings" --page plugins/dev.stillwater.apptest >>\$run/settings.log 2>&1 & sp=\$!
sleep 4
} >>\$run/answers.txt 2>&1
shot settings
{
kill \$sp 2>/dev/null
echo "--- the app's lines"
grep -a "folder\|files" \$run/app.log | sed 's/^.*apptest[^ ]* //'
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-folders/shots \
    "$root/scripts/headless-shell.sh" -t 110 -s true -p "$plugin" -n plugin-folders -C "$seed" -- "mkdir -p /tmp/msc-plugin-folders/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-folders/answers.txt"
