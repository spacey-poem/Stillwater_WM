#!/usr/bin/env bash
# A third party's sealed bar, headless (docs/plugins.md "Sealed bars"): Tideline
# (sdk/examples/sealed-bar, built by scripts/probe/plugin_pkg.sh) installed in the person's own
# folder, the scratchpad as a preinstalled package with its shortcut pinned. Chooses the Tideline style
# (a 56 px bottom bar: start | apps | status, shortcuts, clock | notifications, drawn by the host
# over the plugin's look), opens a window, hovers and clicks the host's targets (start, the
# scratchpad's shortcut, the bell), and runs the plugin's `spy` command: what it was told and what it
# could read must be nothing of the person's (the reference palette, an empty bar-state, no windows).
# Answers and screenshots in /tmp/msc-sealed-bar/.
#   scripts/probe/plugin_sealed_bar.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
tide="$root/build/plugin-pkg/dev.example.tideline"
scratch="$root/build/plugin-pkg/dev.stillwater.scratchpad"
[ -f "$tide/shell.wasm" ] || { echo "no $tide (scripts/probe/plugin_pkg.sh sdk/examples/sealed-bar)" >&2; exit 1; }
[ -f "$scratch/app.wasm" ] || { echo "no $scratch (packages/scratchpad/build.sh)" >&2; exit 1; }
[ -x "$root/build/probe/window_probe" ] || { echo "no build/probe/window_probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/preinstalled" "$seed/MyShell"
cp -r "$scratch" "$seed/preinstalled/"
printf '[TopBar]\nquickPins="[\\"settings\\",\\"ext:dev.stillwater.scratchpad/scratchpad\\"]"\n' >"$seed/MyShell/TelemetryService.conf"
style=ext-dev-example-tideline-tide

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-sealed-bar
m() { echo "\\\$ msg plugin \$*"; "\$MSC_BIN" msg plugin "\$@"; echo; }
q() { "\$MSC_BIN" msg plugin "\$@"; }
nudge() { "\$MSC_BIN" msg pointer 5 5; sleep 0.1; "\$MSC_BIN" msg pointer 6 6; }
shot() { sleep 0.6; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
centre() { q skiabar target "\$1" | { read -r x y w h && echo \$((x + w / 2)) \$((y + h / 2)); }; }
click() { "\$MSC_BIN" msg pointer \$1 \$2; sleep 0.3; "\$MSC_BIN" msg pointer \$1 \$2 press; sleep 0.1; "\$MSC_BIN" msg pointer \$1 \$2 release; sleep 0.8; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$tide" "\$HOME/.local/share/stillwater/plugins/"
sleep 18
{
m pkg enable dev.example.tideline
m pkg list
PROBE_APP_ID=probe $root/build/probe/window_probe 90 >\$run/probe.log 2>&1 &
sleep 3
m barstyle $style
sleep 1.5
m barstyle list
echo "--- the host's targets on the plugin's bar"
for k in start sc:ext:dev.stillwater.scratchpad/scratchpad sc:settings sc:notifications clock status:audio; do echo "\$k: \$(q skiabar target \$k)"; done
} >\$run/answers.txt 2>&1
shot bar
{
read -r sx sy < <(centre start)
"\$MSC_BIN" msg pointer \$sx \$sy; sleep 0.6
} >>\$run/answers.txt 2>&1
shot hover-start
{
click \$sx \$sy
echo "start panel: \$(q skiabar target start)"
} >>\$run/answers.txt 2>&1
shot start-open
{
click \$sx \$sy
echo "--- the scratchpad's shortcut opens its app out of its cell"
read -r kx ky < <(centre sc:ext:dev.stillwater.scratchpad/scratchpad)
click \$kx \$ky
sleep 3
pgrep -f "stillwater-app dev.stillwater.scratchpad" >/dev/null && echo "scratchpad: running" || echo "scratchpad: not running"
} >>\$run/answers.txt 2>&1
shot scratchpad
{
click \$kx \$ky
sleep 1
echo "--- what the plugin sees"
m pkg run dev.example.tideline/spy
m pkg log dev.example.tideline
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_PREINSTALLED_PLUGINS="$seed/preinstalled" STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-sealed-bar/shots \
    "$root/scripts/headless-shell.sh" -t 75 -s true -p "$plugin" -n sealed-bar -C "$seed" -- "mkdir -p /tmp/msc-sealed-bar/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-sealed-bar/answers.txt"
