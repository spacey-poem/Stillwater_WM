#!/usr/bin/env bash
# Settings > Desktop > Bar's list, headless: Tideline (sdk/examples/sealed-bar) enabled
# and Hello (sdk/examples/wasm-hello) installed but turned off. Shows the card before a plugin bar
# is chosen (Use, Turn on), clicks Tideline's Use (the Layout card above goes dim and inert; its
# height slider and Back to built-in appear), sets the height (SET_BAR_STYLE_HEIGHT, kept in
# shell_layout.conf as height=), checks a dimmed Layout click is ignored, and goes back to built-in.
# Answers and screenshots in /tmp/msc-plugin-bars/.
#   scripts/probe/settings_plugin_bars.sh [PLUGIN.so]
# Clicks go to fixed points (1280x800): USE_X/USE_Y, LAYOUT_X/LAYOUT_Y, BACK_X/BACK_Y move them.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
tide="$root/build/plugin-pkg/dev.example.tideline"
hello="$root/build/plugin-pkg/dev.stillwater.hello"
for p in "$tide" "$hello" "$root/build/plugin-pkg/dev.example.tidebar"; do [ -f "$p/shell.wasm" ] || { echo "no $p (scripts/probe/plugin_pkg.sh ...)" >&2; exit 1; }; done
[ -x "$settings" ] || { echo "no $settings" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
style=ext-dev-example-tideline-tide

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-plugin-bars
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 1.2; }
settings() { "$settings" --page "desktop#\$1" >>\$run/settings.log 2>&1 & sp=\$!; sleep 5; }
done_settings() { kill \$sp 2>/dev/null; wait \$sp 2>/dev/null; sleep 1; }
conf() { cat "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/shell_layout.conf" 2>/dev/null; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$tide" "$hello" "\$HOME/.local/share/stillwater/plugins/"
for i in \$(seq 40); do m plugin pkg list 2>/dev/null | grep -q tideline && break; sleep 0.5; done; sleep 3
{
m plugin pkg enable dev.example.tideline
m plugin pkg disable dev.stillwater.hello
m plugin pkg disable dev.example.tidebar  # the machine's own, if installed: its row goes last
sleep 1
echo "--- before: the built-in"
m plugin barstyle list | head -8
settings pluginbars
} >\$run/answers.txt 2>&1
shot before
{
echo "--- Use (Tideline)"
click \${USE_X:-1060} \${USE_Y:-250}
m plugin barstyle list | grep '^\*'
} >>\$run/answers.txt 2>&1
shot in-use
{
echo "--- a click on its row's words changes nothing"
click \${LAYOUT_X:-640} \${LAYOUT_Y:-250}
m plugin barstyle list | grep '^\*'
echo "--- height 62"
m plugin barstyle height 62
conf
m plugin skiabar target start
done_settings
settings pluginbars
} >>\$run/answers.txt 2>&1
shot height
{
echo "--- Back to built-in"
click \${BACK_X:-1088} \${BACK_Y:-169}
m plugin barstyle list | grep '^\*'
conf
} >>\$run/answers.txt 2>&1
shot back
{
echo "--- Tidebar, on without what it asks for: Allow... opens what it asks"
cp -r "$root/build/plugin-pkg/dev.example.tidebar" "\$HOME/.local/share/stillwater/plugins/"
m plugin pkg enable dev.example.tidebar
python3 - "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); j["enabled"]["dev.example.tidebar"]["permissions"] = []
json.dump(j, open(sys.argv[1], "w"))
PY
sleep 2
done_settings
settings pluginbars
} >>\$run/answers.txt 2>&1
shot ask
click \${ASK_X:-1057} \${ASK_Y:-339}
shot consent
EOS
chmod +x "$seed/drive.sh"
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-bars/shots "$root/scripts/headless-shell.sh" -t 90 -s true -p "$plugin" -n plugin-bars -- "mkdir -p /tmp/msc-plugin-bars/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-bars/answers.txt"
