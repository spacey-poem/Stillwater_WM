#!/usr/bin/env bash
# Plugins in Settings, headless (docs/plugins.md, phase 5): installs the Hello example
# (scripts/probe/plugin_pkg.sh), opens Settings on the Plugins page, turns Hello on through its
# consent card, opens its details and its schema page, changes a setting of each kind there, and
# checks that the interface layer passed each one on (setting-changed in the plugin's log).
# Answers and screenshots in /tmp/msc-plugin-settings/.
#   scripts/probe/plugin_settings.sh [PLUGIN.so] [PACKAGE_DIR]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so (or
# STILLWATER_WASM_LIB), build/tools/settings/stillwater-settings.
#
# Clicks go to fixed points of the headless output (1280x800, Settings tiled full): if Settings'
# layout moves, the screenshots show where; MSC_SETTINGS_XY=1 prints the hit ids under each.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg="${2:-$root/build/plugin-pkg/dev.stillwater.hello}"
settings="$root/build/tools/settings/stillwater-settings"
[ -f "$pkg/shell.wasm" ] || { echo "no package at $pkg (scripts/probe/plugin_pkg.sh)" >&2; exit 1; }
[ -x "$settings" ] || { echo "no $settings (ninja -C build stillwater-settings)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/stillwater"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-settings
m() { echo "\\\$ msg plugin \$*"; "\$MSC_BIN" msg plugin "\$@"; echo; }
nudge() { "\$MSC_BIN" msg pointer 5 5; sleep 0.1; "\$MSC_BIN" msg pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { "\$MSC_BIN" msg pointer \$1 \$2; sleep 0.3; "\$MSC_BIN" msg pointer \$1 \$2 press; sleep 0.1; "\$MSC_BIN" msg pointer \$1 \$2 release; sleep 0.8; }
drag() { "\$MSC_BIN" msg pointer \$1 \$2; sleep 0.2; "\$MSC_BIN" msg pointer \$1 \$2 press; sleep 0.1; "\$MSC_BIN" msg pointer \$3 \$2; sleep 0.2; "\$MSC_BIN" msg pointer \$3 \$2 release; sleep 0.8; }
key() { "\$MSC_BIN" msg testkey "\$@"; sleep 0.15; }
settings() { "$settings" --page "\$1" >>\$run/settings.log 2>&1 & sp=\$!; sleep 4; }
done_settings() { kill \$sp 2>/dev/null; wait \$sp 2>/dev/null; sleep 1; }
status() { echo "--- plugin-status.json"; cat "\$XDG_STATE_HOME/stillwater/plugin-status.json" 2>/dev/null || cat "\$HOME/.local/state/stillwater/plugin-status.json"; echo; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
sleep 18
{
settings plugins
} >\$run/answers.txt 2>&1
shot list-off
{
echo "--- the switch: the consent card"
click \${SW_X:-1069} \${SW_Y:-145}
} >>\$run/answers.txt 2>&1
shot consent
{
echo "--- Allow and turn on"
click \${OK_X:-1000} \${OK_Y:-434}
sleep 3
cat "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins.json"; echo
m pkg list
status
} >>\$run/answers.txt 2>&1
shot list-on
{
done_settings
settings plugins/dev.stillwater.hello
} >>\$run/answers.txt 2>&1
shot details
{
done_settings
settings pkg-dev-stillwater-hello-main
} >>\$run/answers.txt 2>&1
shot schema
{
echo "--- Glow on hover off; Clock 12-hour; accent Tertiary; Glow fade dragged; Count step +1; greeting typed"
click \${GLOW_X:-1069} \${GLOW_Y:-242}
click \${CLOCK_X:-955} \${CLOCK_Y:-302}
click \${ACCENT_X:-500} \${ACCENT_Y:-496}
drag \${FADE_X0:-500} \${FADE_Y:-685} \${FADE_X1:-800}
click \${STEP_X:-1073} \${STEP_Y:-750}
click \${TEXT_X:-600} \${TEXT_Y:-176}
key 14; key 14; key 14; key 14; key 14; key 35; key 18; key 21   # "hey"
sleep 2.5
echo "--- the plugin's settings file"
cat "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins/dev.stillwater.hello.json"; echo
m pkg log dev.stillwater.hello
} >>\$run/answers.txt 2>&1
shot schema-changed
{
echo "--- Reset to defaults (Escape leaves the field, Page Down shows the footer)"
key 1; key 109; sleep 1
click \${RESET_X:-860} \${RESET_Y:-760}
sleep 2
cat "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins/dev.stillwater.hello.json"; echo
} >>\$run/answers.txt 2>&1
shot schema-reset
{
done_settings
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-settings/shots "$root/scripts/headless-shell.sh" -t 95 -s true -p "$plugin" -n plugin-settings -C "$seed" -- "mkdir -p /tmp/msc-plugin-settings/shots; bash $seed/drive.sh" || true
cp "$seed/drive.sh" /tmp/msc-plugin-settings/ 2>/dev/null || true
echo "answers: /tmp/msc-plugin-settings/answers.txt"
