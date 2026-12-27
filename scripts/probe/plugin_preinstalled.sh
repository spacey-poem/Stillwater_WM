#!/usr/bin/env bash
# Preinstalled packages (docs/plugins.md "Preinstalled packages"), headless: Tideline 0.1.0 shipped signed in
# a preinstalled folder (STILLWATER_PREINSTALLED_PLUGINS). Checks: it is on by default and listed as
# preinstalled, not in use; sealed (a third party's); its author's signed 0.2.0 through the installer goes over
# it ("preinstalled, updated"); a stranger's 0.3.0 is refused by the installer; Settings' page shows
# "Uninstall updates" (clicked twice: back to 0.1.0, the grants kept).
#   scripts/probe/plugin_preinstalled.sh [PLUGIN.so]    answers and screenshots in /tmp/msc-preinstalled/
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
settings="$root/build/tools/settings/stillwater-settings"
pkgtool="$root/build/libs/plugins/stillwater-pkg"
tide="$root/build/plugin-pkg/dev.example.tideline"
for f in "$app" "$settings" "$pkgtool" "$tide/shell.wasm"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg" "$seed/pre" "$seed/author" "$seed/stranger"
version() {  # DIR VERSION: the Tideline folder at that version
    rm -rf "$1" && cp -r "$tide" "$1"
    python3 - "$1/manifest.json" "$2" <<'EOF'
import json, sys
m = json.load(open(sys.argv[1])); m["version"] = sys.argv[2]
json.dump(m, open(sys.argv[1], "w"), indent=2)
EOF
}
XDG_CONFIG_HOME="$seed/author" "$pkgtool" keygen >/dev/null
XDG_CONFIG_HOME="$seed/stranger" "$pkgtool" keygen >/dev/null
version "$seed/pre/dev.example.tideline" 0.1.0
XDG_CONFIG_HOME="$seed/author" "$pkgtool" sign "$seed/pre/dev.example.tideline" >/dev/null
version "$seed/v2" 0.2.0
XDG_CONFIG_HOME="$seed/author" "$pkgtool" pack "$seed/v2" "$seed/Tideline-0.2.0.swplugin" >/dev/null
version "$seed/v3" 0.3.0
XDG_CONFIG_HOME="$seed/stranger" "$pkgtool" pack "$seed/v3" "$seed/Tideline-0.3.0.swplugin" >/dev/null
cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-preinstalled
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
tide() { m plugin pkg list | grep tideline; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$HOME/Downloads"
cp "$seed"/Tideline-*.swplugin "\$HOME/Downloads/"
sleep 15
{
echo "--- shipped"
tide
m plugin barstyle list | grep -E "^\*|tide"
echo "--- its author's 0.2.0 through the installer"
"$app" --install "\$HOME/Downloads/Tideline-0.2.0.swplugin" >>\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
} >>\$run/answers.txt 2>&1
shot update-review
{
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Update
sleep 2
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && click \$((ix + iw - 50)) \$((iy + ih - 38))   # Close
sleep 3
tide
echo "--- a stranger's 0.3.0"
"$app" --install "\$HOME/Downloads/Tideline-0.3.0.swplugin" >>\$run/app.log 2>&1 &
sleep 4
} >>\$run/answers.txt 2>&1
shot stranger
{
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Close (no Install)
sleep 1
tide
echo "in Plugins: \$(ls "\$HOME/Plugins" 2>/dev/null | tr '\n' ' ')"
echo "--- Settings: its page"
"$settings" --page plugins/dev.example.tideline >\$run/settings.log 2>&1 &
sleep 6
} >>\$run/answers.txt 2>&1
shot settings-updated
{
echo "--- Uninstall updates (asked, then done)"
click 514 716; click 514 716
sleep 3
tide
echo "in Plugins: \$(ls "\$HOME/Plugins" 2>/dev/null | tr '\n' ' ')"
python3 -c 'import json,sys; print("still on:", "dev.example.tideline" in json.load(open(sys.argv[1]))["enabled"])' "\$cfg/stillwater/plugins.json"
} >>\$run/answers.txt 2>&1
shot settings-shipped
EOS
STILLWATER_PREINSTALLED_PLUGINS="$seed/pre" STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-preinstalled/shots \
    "$root/scripts/headless-shell.sh" -t 90 -s true -p "$plugin" -n preinstalled -C "$seed/cfg" -- "mkdir -p /tmp/msc-preinstalled/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-preinstalled/answers.txt"
