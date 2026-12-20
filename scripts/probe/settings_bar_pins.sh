#!/usr/bin/env bash
# Settings > Desktop > Bar shortcuts and a plugin's details page pin its shortcut to the bar,
# headless: the scratchpad package seeded as a preinstalled package (enabled the first time it is seen),
# the default pins (Settings, Clipboard). Settings opens on the section; its Scratchpad switch pins
# it ([TopBar] quickPins, and the bar's key appears); the plugin's details page shows the same
# switch on and unpins it; disabled, the plugin's row leaves the section.
# Answers and screenshots in /tmp/msc-bar-pins/.
#   scripts/probe/settings_bar_pins.sh [PLUGIN.so]
# Clicks go to fixed points (1280x800, Settings tiled full): override with QA_X/QA_Y, PIN_X/PIN_Y
# if the layout moves (the screenshots show where).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
app="$root/build/tools/app-host/stillwater-app"
for f in "$plugin" "$app"; do
    [ ! -f "$f" ] || grep -q STILLWATER_PREINSTALLED_PLUGINS "$f" ||
        { echo "$f ignores STILLWATER_PREINSTALLED_PLUGINS: cmake -S . -B build -DMYSHELL_DEV_OVERRIDES=ON, then build" >&2; exit 1; }
done
pkg="$root/build/plugin-pkg/dev.stillwater.scratchpad"
[ -x "$settings" ] || { echo "no $settings (ninja -C build stillwater-settings)" >&2; exit 1; }
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (packages/scratchpad/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/preinstalled"
cp -r "$pkg" "$seed/preinstalled/"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-bar-pins
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 0.8; }
settings() { "$settings" --page "\$1" >>\$run/settings.log 2>&1 & sp=\$!; sleep 4; }
done_settings() { kill \$sp 2>/dev/null; wait \$sp 2>/dev/null; sleep 1; }
conf="\${XDG_CONFIG_HOME:-\$HOME/.config}/MyShell/TelemetryService.conf"
pins() { echo "quickPins: \$(grep '^quickPins=' "\$conf" 2>/dev/null | tail -1)"; echo "scratch-key '\$(m plugin skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad)'"; }
sleep 18
{
echo "--- the defaults: not pinned"
pins
settings 'desktop#shortcuts'
} >\$run/answers.txt 2>&1
shot section
{
echo "--- its switch in the section: pinned"
click \${QA_X:-1069} \${QA_Y:-695}
sleep 1.5
pins
} >>\$run/answers.txt 2>&1
shot pinned
{
done_settings
settings plugins/dev.stillwater.scratchpad
} >>\$run/answers.txt 2>&1
shot details
{
echo "--- its switch on the details page: unpinned"
click \${PIN_X:-1069} \${PIN_Y:-289}
sleep 1.5
pins
} >>\$run/answers.txt 2>&1
shot unpinned
{
done_settings
echo "--- disabled: its row leaves the section"
m plugin pkg disable dev.stillwater.scratchpad
sleep 1
settings 'desktop#shortcuts'
} >>\$run/answers.txt 2>&1
shot disabled
{
done_settings
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_PREINSTALLED_PLUGINS="$seed/preinstalled" STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-bar-pins/shots \
    "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n bar-pins -C "$seed" -- "mkdir -p /tmp/msc-bar-pins/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-bar-pins/answers.txt"
