#!/usr/bin/env bash
# A third-party package's bar shortcut, headless: nothing in the interface layer names it. Two
# preinstalled packages: the scratchpad (pinned under its old built-in id "scratchpad") and a stranger,
# dev.example.jotter (the scratchpad's app under another id), whose shortcut's icon is a picture in
# its package (assets/jotter.svg). A third, dev.example.sneaky, points its icon at a symlink out of
# the package: refused, drawn as "extension". Checks: the icons the bar draws, each pinned
# shortcut's bar key, a click on the jotter's button opening its app, the control centre's tiles.
# Answers and screenshots in /tmp/msc-shortcut-icon/.
#   scripts/probe/plugin_shortcut_icon.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
for f in "$plugin" "$app"; do
    [ ! -f "$f" ] || grep -q STILLWATER_PREINSTALLED_PLUGINS "$f" ||
        { echo "$f ignores STILLWATER_PREINSTALLED_PLUGINS: cmake -S . -B build -DMYSHELL_DEV_OVERRIDES=ON, then build" >&2; exit 1; }
done
pkg="$root/build/plugin-pkg/dev.stillwater.scratchpad"
[ -x "$app" ] || { echo "no $app (cmake --build build --target stillwater-app)" >&2; exit 1; }
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (packages/scratchpad/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/preinstalled" "$seed/MyShell"
cp -r "$pkg" "$seed/preinstalled/"
stranger() {  # id, icon
    local d="$seed/preinstalled/$1"
    mkdir -p "$d/assets"
    cp "$pkg/app.wasm" "$d/"
    cat >"$d/manifest.json" <<EOF
{ "id": "$1", "name": "Jotter", "version": "0.1.0", "sdk": "^1.0", "author": "Example",
  "description": "A third party's notes", "enabledByDefault": true,
  "parts": { "app": "app.wasm" },
  "contributes": {
    "apps": [ { "id": "notes", "title": "Jotter", "icon": "$2",
                "windows": [ { "id": "main", "kind": "popout", "layer": "pip", "size": [400, 480] } ] } ],
    "barWidgets": [ { "id": "notes", "title": "Jotter", "icon": "$2", "opens": "notes", "slot": "shortcut" } ] } }
EOF
}
stranger dev.example.jotter assets/jotter.svg
cat >"$seed/preinstalled/dev.example.jotter/assets/jotter.svg" <<'EOF'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24"><rect x="3" y="2" width="18" height="20" rx="3" fill="#e8a33d"/><path d="M7 8h10M7 12h10M7 16h6" stroke="#5a3200" stroke-width="2" stroke-linecap="round"/></svg>
EOF
stranger dev.example.sneaky assets/out.svg
ln -s /etc/hostname "$seed/preinstalled/dev.example.sneaky/assets/out.svg"
printf '[TopBar]\nquickPins="[\\"settings\\",\\"scratchpad\\",\\"ext:dev.example.jotter/notes\\",\\"ext:dev.example.sneaky/notes\\"]"\n' >"$seed/MyShell/TelemetryService.conf"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-shortcut-icon
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 0.6; }
sleep 18
{
for id in scratchpad ext:dev.stillwater.scratchpad/scratchpad ext:dev.example.jotter/notes ext:dev.example.sneaky/notes; do
    echo "\$id: icon '\$(m plugin skiabar shortcut-icon \$id)' key '\$(m plugin skiabar shortcut-key \$id)'"
done
} >\$run/answers.txt 2>&1
shot bar
{
echo "--- a click on the jotter's button"
k=\$(m plugin skiabar shortcut-key ext:dev.example.jotter/notes)
read -r bx by bw bh < <(m plugin skiabar target "\$k")
click \$((bx + bw / 2)) \$((by + bh / 2))
sleep 3
pgrep -f "stillwater-app dev.example.jotter notes" >/dev/null && echo "jotter app: running" || echo "jotter app: not running"
} >>\$run/answers.txt 2>&1
shot opened
{
echo "--- again: closes"
click \$((bx + bw / 2)) \$((by + bh / 2))
sleep 2
echo "--- the control centre (screenshot control.png)"
m plugin skiabar control
sleep 1
} >>\$run/answers.txt 2>&1
shot control
{
m plugin skiabar control close
echo "--- jotter disabled: no icon, no key"
m plugin pkg disable dev.example.jotter
sleep 1
echo "icon '\$(m plugin skiabar shortcut-icon ext:dev.example.jotter/notes)' key '\$(m plugin skiabar shortcut-key ext:dev.example.jotter/notes)'"
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_PREINSTALLED_PLUGINS="$seed/preinstalled" STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-shortcut-icon/shots \
    "$root/scripts/headless-shell.sh" -t 70 -s true -p "$plugin" -n shortcut-icon -C "$seed" -- "mkdir -p /tmp/msc-shortcut-icon/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-shortcut-icon/answers.txt"
