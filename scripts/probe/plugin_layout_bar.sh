#!/usr/bin/env bash
# A sealed bar that lays out the host's content itself, headless (docs/plugins.md "Laid-out bars"):
# Driftdock (sdk/examples/layout-bar, built by its build.sh) in the person's own folder, a dock on the
# LEFT edge. Opens nine windows on two workspaces, chooses the style, and checks: the host's targets
# sit where the plugin placed them (start on top, status/shortcuts/clock/bell at the bottom, the apps
# between); the plugin's `slots` report has kinds, handles, groups and flags, and (Driftdock asks for
# desktop.read only: a confined bar, docs/plugins.md "Confined bars") each app's id and title; its `exits` command
# tries open-url, notify, launch and the overview, each refused; the icon
# under the pointer swells (the plugin is told the pointer: it asks for no network); the wheel scrolls
# the apps (scroll-offset follows, targets move); a click on a placed app focuses its window.
# Answers and screenshots in /tmp/msc-layout-bar/.
#   scripts/probe/plugin_layout_bar.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
dock="$root/build/plugin-pkg/dev.example.driftdock"
[ -f "$dock/shell.wasm" ] || { echo "no $dock (sdk/examples/layout-bar/build.sh build/plugin-pkg)" >&2; exit 1; }
[ -x "$root/build/probe/window_probe" ] || { echo "no build/probe/window_probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
style=ext-dev-example-driftdock-dock

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-layout-bar
m() { echo "\\\$ msg plugin \$*"; "\$MSC_BIN" msg plugin "\$@"; echo; }
q() { "\$MSC_BIN" msg plugin "\$@"; }
shot() { sleep 0.6; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
centre() { q skiabar target "\$1" | { read -r x y w h && echo \$((x + w / 2)) \$((y + h / 2)); }; }
click() { "\$MSC_BIN" msg pointer \$1 \$2; sleep 0.3; "\$MSC_BIN" msg pointer \$1 \$2 press; sleep 0.1; "\$MSC_BIN" msg pointer \$1 \$2 release; sleep 0.8; }
appkeys() { q skiabar targets 2>/dev/null | grep -o 'win:[0-9]*' ; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$dock" "\$HOME/.local/share/stillwater/plugins/"
sleep 18
{
m pkg enable dev.example.driftdock
for i in 1 2 3 4 5; do PROBE_APP_ID=probe.app\$i PROBE_TITLE="Window \$i" $root/build/probe/window_probe 120 >>\$run/probe.log 2>&1 & sleep 0.6; done
"\$MSC_BIN" msg plugin workspace 2 >/dev/null 2>&1 || "\$MSC_BIN" msg key 0x32 0x40 >/dev/null
sleep 1
for i in 6 7 8 9; do PROBE_APP_ID=probe.app\$i $root/build/probe/window_probe 120 >>\$run/probe.log 2>&1 & sleep 0.6; done
sleep 3
m barstyle $style
sleep 2
m barstyle list
echo "--- the plugin's report"
m pkg run dev.example.driftdock/slots
echo "--- the host's targets where the plugin put them"
for k in start sc:notifications clock status:audio sc:settings; do echo "\$k: \$(q skiabar target \$k)"; done
q windows 2>/dev/null | head -0
} >\$run/answers.txt 2>&1
shot dock
{
echo "--- hover an app: it swells"
read -r ax ay < <(centre start)
ay=\$((ay + 90))
before=\$(q pkg run dev.example.driftdock/slots | grep -o 'pointer=[a-z]*')
"\$MSC_BIN" msg pointer \$ax \$ay; sleep 0.8
echo "pointer before: \$before, after: \$(q pkg run dev.example.driftdock/slots | grep -o 'pointer=[a-z]*')"
} >>\$run/answers.txt 2>&1
shot swell
{
echo "--- the wheel over the apps"
"\$MSC_BIN" msg axis 60 120 wheel; sleep 0.4; "\$MSC_BIN" msg axis 60 120 wheel; sleep 0.8
q pkg run dev.example.driftdock/slots | grep -o 'scroll=[0-9.]*'
} >>\$run/answers.txt 2>&1
shot scrolled
{
echo "--- a click on the app under the pointer"
"\$MSC_BIN" msg pointer \$ax \$ay press; sleep 0.1; "\$MSC_BIN" msg pointer \$ax \$ay release; sleep 1
q pkg run dev.example.driftdock/slots | grep -o 'app#[0-9]*g[0-9]*+[a-z]*f[a-z]*'
echo "--- confined: titles in, nothing out"
m pkg list | grep driftdock
q pkg run dev.example.driftdock/slots | grep -o 'app#[0-9]*[^ ]*\[probe.app[0-9]*|[^]]*\]' | head -3
m pkg run dev.example.driftdock/exits
m pkg log dev.example.driftdock
} >>\$run/answers.txt 2>&1
shot clicked
EOS
chmod +x "$seed/drive.sh"

STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-layout-bar/shots \
    "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n layout-bar -C "$seed" -- "mkdir -p /tmp/msc-layout-bar/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-layout-bar/answers.txt"
