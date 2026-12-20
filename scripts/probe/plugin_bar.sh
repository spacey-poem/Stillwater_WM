#!/usr/bin/env bash
# A plugin's bar style, headless (docs/plugins.md, phase 4; Hello is a third party's, so sealed): installs the Hello example
# (scripts/probe/plugin_pkg.sh), enables it, chooses its "Hello bar", hovers and clicks it, reloads
# the interface layer (the bar's stash and canvas carry over), traps the plugin (the built-in
# stands in), reloads the plugin (its bar comes back), and leaves the answers and screenshots in
# /tmp/msc-plugin-bar/.
#   scripts/probe/plugin_bar.sh [PLUGIN.so] [PACKAGE_DIR]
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
style=ext-dev-stillwater-hello-hello-bar

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-bar
m() { echo "\\\$ msg plugin \$*"; "\$MSC_BIN" msg plugin "\$@"; echo; }
shot() { sleep 0.5; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
# The centre of a target the style list reports ("start X,Y WxH").
centre() { "\$MSC_BIN" msg plugin barstyle list | sed -n "s/.* \$1 \\([0-9-]*\\),\\([0-9-]*\\) \\([0-9]*\\)x\\([0-9]*\\).*/\\1 \\2 \\3 \\4/p" | { read -r x y w h && echo \$((x + w / 2)) \$((y + h / 2)); }; }
click() { "\$MSC_BIN" msg pointer \$1 \$2; sleep 0.3; "\$MSC_BIN" msg pointer \$1 \$2 press; sleep 0.1; "\$MSC_BIN" msg pointer \$1 \$2 release; sleep 0.6; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
sleep 18
{
m pkg enable dev.stillwater.hello
PROBE_APP_ID=probe $root/build/probe/window_probe 90 >\$run/probe.log 2>&1 &
sleep 3
m barstyle list
m barstyle $style
sleep 1
m barstyle list
grep -h . "\$HOME/.config/myshell/shell_layout.conf" "\$HOME/.config/stillwater/shell_layout.conf" 2>/dev/null
} >\$run/answers.txt 2>&1
shot bar
{
read -r sx sy < <(centre start)
echo "start at \$sx,\$sy"
"\$MSC_BIN" msg pointer \$sx \$sy; sleep 0.6
} >>\$run/answers.txt 2>&1
shot bar-hover
{
click \$sx \$sy        # the start panel opens out of the plugin's start button
m skiabar target start
} >>\$run/answers.txt 2>&1
shot bar-start
{
click \$sx \$sy        # and closes
read -r cx cy < <(centre clock)
click \$cx \$cy        # the calendar
} >>\$run/answers.txt 2>&1
shot bar-clock
{
click \$cx \$cy
m pkg log dev.stillwater.hello
m reload
} >>\$run/answers.txt 2>&1
sleep 4
{
m barstyle list
m pkg log dev.stillwater.hello
m pkg run dev.stillwater.hello/trap
sleep 1
m barstyle list
m pkg list
} >>\$run/answers.txt 2>&1
shot fallback
{
m pkg reload dev.stillwater.hello
sleep 1
m barstyle list
m pkg log dev.stillwater.hello
m barstyle topbar
m barstyle list
} >>\$run/answers.txt 2>&1
shot topbar-again
EOS
chmod +x "$seed/drive.sh"

MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-bar/shots "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n plugin-bar -C "$seed" -- "mkdir -p /tmp/msc-plugin-bar/shots; bash $seed/drive.sh" || true
cp "$seed/drive.sh" /tmp/msc-plugin-bar/ 2>/dev/null || true
echo "answers: /tmp/msc-plugin-bar/answers.txt"
