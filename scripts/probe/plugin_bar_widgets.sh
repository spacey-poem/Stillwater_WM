#!/usr/bin/env bash
# Bar widgets in a confined bar, headless (docs/plugins.md "Bar widgets in a confined bar"):
# Driftdock (sdk/examples/layout-bar: a confined laid-out bar) and Tidegauge (sdk/examples/bar-feed: a bar
# widget with the network permission that publishes a reading each second, "shareWithBars": true), both
# in the person's own folder. Checks:
#   - the confined bar finds the widget's slot with its snapshot, and the snapshot moves on;
#   - Driftdock's frames (the launcher's backdrop, the popout's outline) are painted with the bar, never on
#     opening (its frames counts don't move when the launcher or a popout opens);
#   - the widget slot keeps the host's size however the bar places it (Driftdock asks for 36 px);
#   - a click on the slot (the host's routing) opens the widget's popout and reaches it;
#   - the widget's publish without "shareWithBars" is dropped (a manifest flipped to false);
#   - a bar that isn't confined (Driftdock given "net") is told only "widget", no snapshot.
# Answers and screenshots in /tmp/msc-bar-widgets/.
#   scripts/probe/plugin_bar_widgets.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
dock="$root/build/plugin-pkg/dev.example.driftdock"
gauge="$root/build/plugin-pkg/dev.example.tidegauge"
for d in "$dock" "$gauge"; do
    [ -f "$d/shell.wasm" ] || { echo "no $d (sdk/examples/{layout-bar,bar-feed}/build.sh build/plugin-pkg)" >&2; exit 1; }
done
[ -x "$root/build/probe/window_probe" ] || { echo "no build/probe/window_probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
style=ext-dev-example-driftdock-dock

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-bar-widgets
m() { echo "\\\$ msg plugin \$*"; "\$MSC_BIN" msg plugin "\$@"; echo; }
q() { "\$MSC_BIN" msg plugin "\$@"; }
shot() { sleep 0.6; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
widget() { q pkg run dev.example.driftdock/slots | grep -o 'status#[0-9]*g[0-9]*([^)]*)[^ ]*' | grep -v 'audio\|wifi\|battery\|tailscale\|bluetooth\|privacy\|health'; }
plugins="\$HOME/.local/share/stillwater/plugins"
mkdir -p "\$plugins"
cp -r "$dock" "$gauge" "\$plugins/"
sleep 18
{
m pkg enable dev.example.tidegauge
m pkg enable dev.example.driftdock
PROBE_APP_ID=probe.app1 PROBE_TITLE="Window 1" $root/build/probe/window_probe 120 >>\$run/probe.log 2>&1 &
sleep 2
m barstyle $style
sleep 3
m pkg list
echo "--- the confined bar's widget slot, twice 2.5 s apart"
widget; sleep 2.5; widget
echo "--- its size: the host's, wherever the bar put it"
echo "status:ext:dev.example.tidegauge/gauge: \$(q skiabar target status:ext:dev.example.tidegauge/gauge)"
echo "start: \$(q skiabar target start)"
echo "--- frames: painted with the bar, not on opening"
q pkg run dev.example.driftdock/frames
} >\$run/answers.txt 2>&1
shot dock
{
read -r x y w h < <(q skiabar target start)
sx=\$((x + w / 2)); sy=\$((y + h / 2))
"\$MSC_BIN" msg pointer \$sx \$sy; sleep 0.3; "\$MSC_BIN" msg pointer \$sx \$sy press; sleep 0.1; "\$MSC_BIN" msg pointer \$sx \$sy release; sleep 2
echo "launcher open: \$(q pkg run dev.example.driftdock/frames)"
} >>\$run/answers.txt 2>&1
shot launcher
{
"\$MSC_BIN" msg pointer \$sx \$sy press; sleep 0.1; "\$MSC_BIN" msg pointer \$sx \$sy release; sleep 1.5
} >>\$run/answers.txt 2>&1
{
echo "--- a click on the slot: the host opens the widget's popout"
read -r x y w h < <(q skiabar target status:ext:dev.example.tidegauge/gauge)
cx=\$((x + w / 2)); cy=\$((y + h / 2))
"\$MSC_BIN" msg pointer \$cx \$cy; sleep 0.3; "\$MSC_BIN" msg pointer \$cx \$cy press; sleep 0.1; "\$MSC_BIN" msg pointer \$cx \$cy release; sleep 1.5
m pkg popout
m pkg run dev.example.tidegauge/status
m pkg run dev.example.tidegauge/notify
m notify
echo "popout open: \$(q pkg run dev.example.driftdock/frames)"
} >>\$run/answers.txt 2>&1
shot popout
{
m pkg popout close
echo "--- shareWithBars off: the widget's publish is dropped"
sed -i 's/"shareWithBars": true/"shareWithBars": false/' "\$plugins/dev.example.tidegauge/manifest.json"
rm -f "\$plugins/dev.example.tidegauge/SIGNATURE"  # an edited manifest: unsigned now
q pkg disable dev.example.tidegauge >/dev/null; sleep 1; m pkg enable dev.example.tidegauge
sleep 3
widget
m pkg log dev.example.tidegauge
echo "--- Driftdock asks for the network: not confined, told only \"widget\""
sed -i 's/"shareWithBars": false/"shareWithBars": true/' "\$plugins/dev.example.tidegauge/manifest.json"
q pkg disable dev.example.tidegauge >/dev/null; sleep 1; q pkg enable dev.example.tidegauge >/dev/null
python3 - "\$plugins/dev.example.driftdock/manifest.json" <<'PY'
import json, sys
p = sys.argv[1]; m = json.load(open(p)); m["permissions"] = ["net"]; m["net"] = ["api.example.com"]
json.dump(m, open(p, "w"))
PY
rm -f "\$plugins/dev.example.driftdock/SIGNATURE"
q pkg disable dev.example.driftdock >/dev/null; sleep 1
m pkg enable dev.example.driftdock
sleep 3
m barstyle $style
sleep 2
m pkg list
widget
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-bar-widgets
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-bar-widgets/shots \
    "$root/scripts/headless-shell.sh" -t 75 -s true -p "$plugin" -n bar-widgets -C "$seed" -- "mkdir -p /tmp/msc-bar-widgets/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-bar-widgets/answers.txt"
