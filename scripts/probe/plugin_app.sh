#!/usr/bin/env bash
# stillwater-app, headless (docs/plugins.md, "Apps"): packs the runtime test's app
# (crates/plugin-runtime/tests/app-guest: one window, a text area kept in storage, close refused
# while the text is "keep") as dev.stillwater.apptest, enables it, starts it, types into it, hands a
# second start over, and closes it with Escape (refused, then accepted: the process ends).
# Answers and screenshots in /tmp/msc-plugin-app/.
#   scripts/probe/plugin_app.sh [PLUGIN.so]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so,
# build/plugin-runtime-test/app.wasm (crates/plugin-runtime/tests/run.sh),
# build/tools/app-host/stillwater-app.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
wasm="$root/build/plugin-runtime-test/app.wasm"
[ -x "$app" ] || { echo "no $app (ninja -C build stillwater-app)" >&2; exit 1; }
[ -f "$wasm" ] || { echo "no $wasm (crates/plugin-runtime/tests/run.sh)" >&2; exit 1; }
pkg="$root/build/plugin-pkg/dev.stillwater.apptest"
mkdir -p "$pkg"
cp "$wasm" "$pkg/app.wasm"
cat >"$pkg/manifest.json" <<'EOF'
{
  "id": "dev.stillwater.apptest",
  "name": "App test",
  "version": "0.1.0",
  "sdk": "1",
  "parts": { "app": "app.wasm" },
  "contributes": {
    "apps": [
      { "id": "notes", "title": "Notes", "icon": "edit_note",
        "windows": [ { "id": "main", "kind": "popout", "size": [420, 520], "minSize": [300, 220] } ] }
    ],
    "barWidgets": [ { "id": "notes", "title": "Notes", "icon": "edit_note", "opens": "notes" } ]
  }
}
EOF
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-app
nudge() { "\$MSC_BIN" msg pointer 5 5; sleep 0.1; "\$MSC_BIN" msg pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { "\$MSC_BIN" msg pointer \$1 \$2; sleep 0.3; "\$MSC_BIN" msg pointer \$1 \$2 press; sleep 0.1; "\$MSC_BIN" msg pointer \$1 \$2 release; sleep 0.6; }
key() { "\$MSC_BIN" msg testkey "\$@" >/dev/null; sleep 0.12; }   # evdev codes: to the focused client
alive() { pgrep -f "stillwater-app dev.stillwater.apptest notes\\\$" >/dev/null && echo "app: running" || echo "app: ended"; }
win() { "\$MSC_BIN" msg plugin windows | python3 -c 'import json,sys
def walk(o):
    if isinstance(o, dict):
        if o.get("app_id") == "sw.dev.stillwater.apptest.notes": yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height", "focused")) if w else ["none"])'; "\$MSC_BIN" msg plugin glass | grep apptest; }
button() { read -r bx by bw bh < <("\$MSC_BIN" msg plugin skiabar target status:ext:dev.stillwater.apptest/notes); echo "button \$bx \$by \$bw \$bh"; click \$((bx + bw / 2)) \$((by + bh / 2)); }
inside() { read -r wx wy ww wh _rest < <(win); click \$((wx + ww / 2)) \$((wy + wh / 2)); }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
data="\${XDG_DATA_HOME:-\$HOME/.local/share}"
mkdir -p "\$data/stillwater/plugins" "\$cfg/stillwater"
cp -r "$pkg" "\$data/stillwater/plugins/"
sleep 15
{
echo "--- not enabled: refused"
"$app" dev.stillwater.apptest notes; echo "exit \$?"
echo "--- enable"
"\$MSC_BIN" msg plugin pkg enable dev.stillwater.apptest
sleep 1
"\$MSC_BIN" msg plugin pkg list
echo "--- its bar button starts it (floating 420x520 beside the button)"
button
sleep 5
alive
win
} >\$run/answers.txt 2>&1
shot opened
{
echo "--- type into the text area"
inside
key 37; key 18; key 18; key 25   # "keep"
sleep 0.5
echo "--- a second start hands over"
"$app" dev.stillwater.apptest notes again two; echo "exit \$?"
sleep 1
echo "--- Escape lets the area go; Escape asks to close: refused (keep)"
key 1; key 1; sleep 1
alive
echo "--- the button with the window focused asks to close: refused (keep)"
button
sleep 1
alive
win
} >>\$run/answers.txt 2>&1
shot typed
{
echo "--- erase, type bye; the button closes it, the process ends"
inside
key 14; key 14; key 14; key 14   # BackSpace x4
key 48; key 21; key 18           # "bye"
sleep 0.5
button
sleep 1.5
alive
win
echo "--- the button again: started anew, its note kept"
button
sleep 5
alive
win
} >>\$run/answers.txt 2>&1
shot reopened
{
echo "--- Escape twice: closed"
key 1; key 1; sleep 1.5
alive
echo "--- the app's lines"
grep -h "stillwater-app" \$run/*.log | grep -v "^\\\$" | head -60
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-app/shots "$root/scripts/headless-shell.sh" -t 100 -s true -p "$plugin" -n plugin-app -C "$seed" -- "mkdir -p /tmp/msc-plugin-app/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-app/answers.txt"
