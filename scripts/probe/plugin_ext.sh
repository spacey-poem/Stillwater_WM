#!/usr/bin/env bash
# The interface layer's plugin host, headless (docs/plugins.md, phase 3): installs the Hello
# example (scripts/probe/plugin_pkg.sh) into a fresh run, enables it, opens a window its rule
# floats, drives its commands and its desktop card, reloads the interface layer (the plugin's
# stash), and leaves the answers and screenshots in /tmp/msc-plugin-ext/.
#   scripts/probe/plugin_ext.sh [PLUGIN.so] [PACKAGE_DIR]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so (or
# STILLWATER_WASM_LIB), build/probe/window_probe (scripts/probe/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg="${2:-$root/build/plugin-pkg/dev.stillwater.hello}"
[ -f "$pkg/shell.wasm" ] || { echo "no package at $pkg (scripts/probe/plugin_pkg.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/stillwater"
# The card's place on the desktop (cells), as the Add Widget menu would save it.
printf '{\n  "w:ext.dev.stillwater.hello.counter": {"x": 0, "y": 0, "w": 3, "h": 2}\n}\n' >"$seed/stillwater/desktop_layout.json"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-ext
m() { echo "\\\$ msg plugin \$*"; "\$MSC_BIN" msg plugin "\$@"; echo; }
shot() { "\$MSC_BIN" msg pointer 900 700; "\$MSC_BIN" msg pointer 901 701; sleep 0.5; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
sleep 18
{
m pkg list
m pkg enable dev.stillwater.hello
m pkg info dev.stillwater.hello
PROBE_APP_ID=probe-float $root/build/probe/window_probe 60 >\$run/probe-float.log 2>&1 &
floater=\$!
sleep 1
PROBE_APP_ID=probe $root/build/probe/window_probe 60 >\$run/probe.log 2>&1 &
sleep 4
m glass
m pkg rules
m pkg run dev.stillwater.hello/status
m pkg run dev.stillwater.hello/count
m pkg run dev.stillwater.hello/count
m pkg run dev.stillwater.hello/float
sleep 1
m glass
m pkg run dev.stillwater.hello/notify
m notify
m desktop status
} >\$run/answers.txt 2>&1
# Super+Alt+H, the float command's default keys: the focused window (2, tiled) floats.
{
"\$MSC_BIN" msg key 0x68 12
sleep 1
m glass
} >>\$run/answers.txt 2>&1
"\$MSC_BIN" msg workspace 1   # the home workspace: the desktop and its card
sleep 2
shot card
kill \$floater   # it floats over the card's toggle
sleep 1
# The card is at cells 0,0 3x2 (96 x 104 px each; the grid starts at 40,40 here): its Count
# button at its top-left + (16, h - 40), its toggle at the right of that row (sdk/examples/wasm-hello).
{
m desktop status
for xy in "100 202" "280 202"; do
    "\$MSC_BIN" msg pointer \$xy; sleep 0.3
    "\$MSC_BIN" msg pointer \$xy press; sleep 0.1; "\$MSC_BIN" msg pointer \$xy release; sleep 0.5
done
m pkg run dev.stillwater.hello/status
} >>\$run/answers.txt 2>&1
shot card-clicked
# The bar widget: its button on the bar (status:ext:...), a click opens the popout; its Count
# button (16,164 110x36 in a 320x220 popout) and its text field (16,120, full width, 40 tall).
{
m skiabar target status:ext:dev.stillwater.hello/hello
read -r bx by bw bh < <("\$MSC_BIN" msg plugin skiabar target status:ext:dev.stillwater.hello/hello)
if [ -n "\${bh:-}" ] && [ "\$bx" != "no" ]; then
    cx=\$((bx + bw / 2)); cy=\$((by + bh / 2))
    "\$MSC_BIN" msg pointer \$cx \$cy; sleep 0.3
    "\$MSC_BIN" msg pointer \$cx \$cy press; sleep 0.1; "\$MSC_BIN" msg pointer \$cx \$cy release; sleep 0.8
    m pkg popout
    read -r _k _o _a pxy _wh < <("\$MSC_BIN" msg plugin pkg popout)
    px=\${pxy%,*}; py=\${pxy#*,}
    if [ "\${_o:-}" = open ]; then
        "\$MSC_BIN" msg pointer \$((px + 71)) \$((py + 182)); sleep 0.3
        "\$MSC_BIN" msg pointer \$((px + 71)) \$((py + 182)) press; sleep 0.1; "\$MSC_BIN" msg pointer \$((px + 71)) \$((py + 182)) release; sleep 0.4
        "\$MSC_BIN" msg pointer \$((px + 160)) \$((py + 140)); sleep 0.3
        "\$MSC_BIN" msg pointer \$((px + 160)) \$((py + 140)) press; sleep 0.1; "\$MSC_BIN" msg pointer \$((px + 160)) \$((py + 140)) release; sleep 0.4
        for k in 0x68 0x69; do "\$MSC_BIN" msg key \$k 0; sleep 0.1; done   # "hi"
        "\$MSC_BIN" msg key 0xff0d 0; sleep 0.4                               # Return: submitted
        m pkg run dev.stillwater.hello/status
    fi
fi
} >>\$run/answers.txt 2>&1
"\$MSC_BIN" msg pointer \$((px + 160)) \$((py + 60)); sleep 0.5
touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/popout.png" 2>/dev/null
{
"\$MSC_BIN" msg key 0xff1b 0; sleep 0.2   # Escape: the field lets go
"\$MSC_BIN" msg key 0xff1b 0; sleep 0.6   # Escape: the popout closes
m pkg popout
m pkg log dev.stillwater.hello
m reload
} >>\$run/answers.txt 2>&1
sleep 4
{
m pkg run dev.stillwater.hello/status
m pkg log dev.stillwater.hello
m pkg run dev.stillwater.hello/nope
m pkg disable dev.stillwater.hello
m pkg list
m desktop status
} >>\$run/answers.txt 2>&1
shot after-disable
EOS
chmod +x "$seed/drive.sh"

MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-ext/shots "$root/scripts/headless-shell.sh" -t 75 -s true -p "$plugin" -n plugin-ext -C "$seed" -- "mkdir -p /tmp/msc-plugin-ext/shots; bash $seed/drive.sh" || true
cp "$seed/drive.sh" /tmp/msc-plugin-ext/ 2>/dev/null || true
echo "answers: /tmp/msc-plugin-ext/answers.txt"
