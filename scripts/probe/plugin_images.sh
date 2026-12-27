#!/usr/bin/env bash
# Package images, headless (docs/plugins.md "Package images", libs/plugins/plugins/image.hpp): the
# frames example as Frames.swapp, kept in ~/Applications. Checks: stillwater-pkg pack/info/install,
# the session listing its apps (zmyshell_apps_v1) once it is enabled, an app started from it, a newer
# image replacing it live (the list changes, the view is new), a broken image listed but not loaded,
# the image removed (its apps go), and no .desktop file anywhere. Answers in /tmp/msc-plugin-images/.
#   scripts/probe/plugin_images.sh [PLUGIN.so]
# Needs target/release/stillwater-core, target/release/libstillwater_wasm.so, build/tools/app-host/stillwater-app,
# build/libs/plugins/stillwater-pkg, build/probe/apps_probe and the example built (sdk/examples/app-frames/build.sh).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
pkgtool="$root/build/libs/plugins/stillwater-pkg"
pkg="$root/build/plugin-pkg/dev.stillwater.frames"
for f in "$app" "$pkgtool" "$root/build/probe/apps_probe"; do [ -x "$f" ] || { echo "no $f" >&2; exit 1; }; done
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (sdk/examples/app-frames/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

# Two versions and a broken one, made here: 0.1.0, then 0.2.0 whose player is titled "Player 2".
"$pkgtool" pack "$pkg" "$seed/Frames.swapp" >/dev/null
cp -r "$pkg" "$seed/v2"
python3 - "$seed/v2/manifest.json" <<'EOF'
import json, sys
p = sys.argv[1]; m = json.load(open(p))
m["version"] = "0.2.0"
for a in m["contributes"]["apps"]:
    if a["id"] == "player": a["title"] = "Player 2"
json.dump(m, open(p, "w"))
EOF
mkdir -p "$seed/dl"
"$pkgtool" pack "$seed/v2" "$seed/dl/frames-0.2.0.swapp" >/dev/null
(cd "$pkg" && zip -q -r "$seed/Broken.swapp" .)   # deflated: refused

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-plugin-images
m() { "\$MSC_BIN" msg "\$@"; }
probe="$root/build/probe/apps_probe"
pk="$pkgtool"
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater"
printf '{"enabled": {"dev.stillwater.frames": {"permissions": []}}}\n' >"\$cfg/stillwater/plugins.json"
sleep 15
{
echo "--- info (aligned, stored)"
"\$pk" info "$seed/Frames.swapp"
echo "--- nothing installed yet"
"\$pk" list | grep frames || echo "(no frames package)"
"\$probe" list | grep -c '^app sw.dev.stillwater.frames' || true
} >>\$run/answers.txt 2>&1
"\$probe" watch 40 >\$run/watch.txt 2>&1 &
sleep 1.5
{
echo "--- installed (copied into ~/Applications)"
"\$pk" install "$seed/Frames.swapp"
ls "\$HOME/Applications"
sleep 3
"\$pk" list | grep frames
echo "view: \$(ls "\${XDG_CACHE_HOME:-\$HOME/.cache}/stillwater/packages" | grep frames)"
echo "--- its player, started through the protocol"
"\$probe" launch sw.dev.stillwater.frames.player
sleep 5
m plugin windows | grep -o '"app_id": *"sw.dev.stillwater.frames.player"' | head -1 || echo "no player window"
pkill -f "stillwater-app dev.stillwater.frames" || true
sleep 1
echo "--- a newer image from Downloads (moved), replacing it live"
"\$pk" install "$seed/dl/frames-0.2.0.swapp" --move
ls "\$HOME/Applications" "$seed/dl"
sleep 3
"\$pk" list | grep frames
echo "views: \$(ls "\${XDG_CACHE_HOME:-\$HOME/.cache}/stillwater/packages" | grep -c frames)"
echo "--- a broken image: listed, not loaded"
cp "$seed/Broken.swapp" "\$HOME/Applications/"
sleep 2
"\$pk" list | grep -i broken
rm "\$HOME/Applications/Broken.swapp"
echo "--- removed: its apps go"
rm "\$HOME/Applications/Frames.swapp"
sleep 3
"\$pk" list | grep frames || echo "(no frames package)"
echo "no .desktop file written anywhere: \$(find "\$HOME" /usr/share/applications -name 'sw.dev.stillwater.frames*' 2>/dev/null | grep -c . )"
} >>\$run/answers.txt 2>&1
sleep 25
{
echo "--- what a client watching saw"
sed 's/ | \(.*\) | .* | .*$/ | \1/' \$run/watch.txt
echo "--- the interface layer's log"
grep -a -E "package image" \$run/core.log | tail -5 || echo "(none)"
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-plugin-images
mkdir -p /tmp/msc-plugin-images
STILLWATER_APP_BIN="$app" \
    "$root/scripts/headless-shell.sh" -t 150 -s true -p "$plugin" -n plugin-images -C "$seed" -- "bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-images/answers.txt"
