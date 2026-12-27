#!/usr/bin/env bash
# Installing a bar package and turning it on, headless: Tideline (sdk/examples/sealed-bar, built into
# build/plugin-pkg/dev.example.tideline) packed as Tideline.swplugin in ~/Downloads -> stillwater-app
# --install (what Files runs on a double-click). Checks: the review names the bar style, Install
# turns it on, the done state's "Use this bar" puts it in force as soon as the plugin is running
# (SET_BAR_STYLE before the package is loaded: the interface layer waits for it, 30 s).
#   scripts/probe/plugin_install_bar.sh [PLUGIN.so]    answers and screenshots in /tmp/msc-install-bar/
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
pkgtool="$root/build/libs/plugins/stillwater-pkg"
tide="$root/build/plugin-pkg/dev.example.tideline"
for f in "$app" "$pkgtool" "$tide/shell.wasm"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"
# Under an id of its own: Tideline comes preinstalled, and only its author's update may take its id.
cp -r "$tide" "$seed/pkg" && rm -f "$seed/pkg/SIGNATURE"
python3 - "$seed/pkg/manifest.json" <<'EOF'
import json, sys
m = json.load(open(sys.argv[1])); m["id"] = "dev.probe.tideline"; m["enabledByDefault"] = False
json.dump(m, open(sys.argv[1], "w"), indent=2)
EOF
"$pkgtool" pack --unsigned "$seed/pkg" "$seed/Tideline.swplugin" >/dev/null
cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-install-bar
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5 >/dev/null; sleep 0.1; m pointer 6 6 >/dev/null; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if o.get("app_id") == os.environ["APPID"]: yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads"
cp "$seed/Tideline.swplugin" "\$HOME/Downloads/"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
sleep 15
{
echo "in force before: \$(m plugin barstyle list | grep "^\*")"
"$app" --install "\$HOME/Downloads/Tideline.swplugin" >\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer window: \$ix \$iy \$iw \$ih"
} >>\$run/answers.txt 2>&1
shot review
{
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Install
sleep 2
} >>\$run/answers.txt 2>&1
shot done
{
python3 -c 'import json,sys; print("turned on:", "dev.probe.tideline" in json.load(open(sys.argv[1]))["enabled"])' "\$cfg/stillwater/plugins.json"
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && click \$((ix + iw - 80)) \$((iy + ih - 38))   # Use this bar
sleep 6
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer after Use: \$ix"
echo "in force after: \$(m plugin barstyle list | grep "^\*")"
} >>\$run/answers.txt 2>&1
shot in-force
EOS
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-install-bar/shots \
    "$root/scripts/headless-shell.sh" -t 70 -s true -p "$plugin" -n install-bar -C "$seed/cfg" -- "mkdir -p /tmp/msc-install-bar/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-install-bar/answers.txt"
