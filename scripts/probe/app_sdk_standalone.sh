#!/usr/bin/env bash
# The app SDK on its own: what an author with no Stillwater checkout gets.
#   1. `make -C sdk app-sdk`, the tarball unpacked in an empty folder;
#   2. the starter copied out of it and built as the guide says (its build.sh pointed at the SDK);
#   3. Image Edit's sources (../imageedit-app, copied without the checkout beside them) built with
#      STILLWATER_SDK = the unpacked SDK; stillwater-pkg from PATH (the installed one), never the checkout's;
#   4. headless: Starter.swapp through the installer, started, + twice, its sketch page with the crosshair.
# Then run scripts/probe/plugin_imageedit.sh with the image built here (printed at the end).
#   scripts/probe/app_sdk_standalone.sh [PLUGIN.so]
# Answers and screenshots in /tmp/msc-app-sdk/; the built images in /tmp/msc-app-sdk-out/.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
command -v stillwater-pkg >/dev/null || { echo "no stillwater-pkg on PATH (install the WM)" >&2; exit 1; }
t="$(mktemp -d)"
trap 'rm -rf "$t"' EXIT
res=/tmp/msc-app-sdk-out
rm -rf "$res" && mkdir -p "$res"

echo "--- the app SDK tarball"
make -s -C "$root/sdk" app-sdk BUILD_DIR="$t/sdkbuild" >/dev/null
tar -C "$t" -xzf "$t/sdkbuild/dist/stillwater-app-sdk.tar.gz"
rm -rf "$t/sdkbuild"
sdk="$t/stillwater-app-sdk"
(cd "$sdk" && find . -maxdepth 2 | sort | sed 's/^/  /')
cat "$sdk/VERSION"

# Nothing from the checkout is reachable by path below: the SDK and the sources are copies in $t.
echo "--- the starter, copied out of the SDK as the guide says"
cp -r "$sdk/examples/app-starter" "$t/my-app"
sed -i "s|^exec .*build-app.sh.*|exec \"$sdk/scripts/build-app.sh\" \"\$here\" \"\${1:-\$here/out}\"|" "$t/my-app/build.sh"
(cd "$t/my-app" && ./build.sh) 2>&1 | grep -v '^ *Compiling' | sed 's/^/  /'
rm -rf "$t/my-app/out/target"
echo "  wit -> $(readlink "$t/my-app/wit")"
cp "$t/my-app/out/Starter.swapp" "$res/"

echo "--- the bar starter, copied out as skills/stillwater-bar says, and Tidebar where it is"
cp -r "$sdk/examples/bar-starter" "$t/my-bar"
sed -i "s|^exec .*build-app.sh.*|exec \"$sdk/scripts/build-app.sh\" \"\$here\" \"\${1:-\$here/out}\"|" "$t/my-bar/build.sh"
sed -i "s|path = \".*stillwater-egui\"|path = \"$sdk/rust/stillwater-egui\"|" "$t/my-bar/Cargo.toml"
for b in "$t/my-bar" "$sdk/examples/tidebar" "$sdk/examples/backlit"; do
    (cd "$b" && CARGO_PROFILE_RELEASE_LTO=off CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16 ./build.sh) 2>&1 | grep -v '^ *Compiling' | sed 's/^/  /'
    rm -rf "$b/out/target"  # /tmp has a quota
done

echo "--- Image Edit from its sources alone"
mkdir -p "$t/imageedit/app"
src="$root/../imageedit-app"
cp "$src/manifest.json" "$src/build.sh" "$t/imageedit/"
cp -r "$src/app/src" "$src/app/Cargo.toml" "$t/imageedit/app/"
[ -f "$src/app/Cargo.lock" ] && cp "$src/app/Cargo.lock" "$t/imageedit/app/"
(cd "$t/imageedit" && STILLWATER_SDK="$sdk" ./build.sh) 2>&1 | grep -v '^ *Compiling' | sed 's/^/  /'
echo "  wit -> $(readlink "$t/imageedit/app/wit")"
cp "$t/imageedit/out/ImageEdit.swapp" "$res/"
stillwater-pkg info "$res/ImageEdit.swapp" | head -3 | sed 's/^/  /'

echo "--- headless: the starter installed and used"
mkdir -p "$t/cfg"
cat >"$t/drive.sh" <<EOS
set -u
run=/tmp/msc-app-sdk
m() { "\$MSC_BIN" msg "\$@"; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/Downloads"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
sleep 15
{
cp "$res/Starter.swapp" "\$HOME/Downloads/"
"$app" --install "\$HOME/Downloads/Starter.swapp" --move >>\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer: \$ix \$iy \$iw \$ih"
} >>\$run/answers.txt 2>&1
shot 01-install
{
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))
sleep 2
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && { m testkey 1 >/dev/null; sleep 1; }
echo "installed: \$(stillwater-pkg list 2>/dev/null | grep starter)"
"$app" dev.example.starter starter >>\$run/app.log 2>&1 &
sleep 5
read -r wx wy ww wh < <(win sw.dev.example.starter)
echo "starter window: \$wx \$wy \$ww \$wh"
cx=\$((wx + 52 + (ww - 52) / 2)); cy=\$((wy + 44 + (wh - 44) / 2))
click \$((cx + 40)) \$((cy + 34))   # + (content centre + 16..64, + 10..58)
click \$((cx + 40)) \$((cy + 34))
sleep 1
} >>\$run/answers.txt 2>&1
shot 02-counter
{
echo "count kept: \$(ls "\$HOME/.local/share/stillwater/plugin-data/dev.example.starter" 2>/dev/null | tr '\n' ' ')"
click \$((wx + 26)) \$((wy + 44 + 8 + 44 + 20))   # the second page in the strip (Sketch)
m pointer \$cx \$cy >/dev/null; sleep 0.1; m pointer \$((cx + 1)) \$cy >/dev/null
click \$cx \$cy
m pointer \$((cx + 1)) \$((cy + 1)) >/dev/null
} >>\$run/answers.txt 2>&1
shot 03-sketch
{
echo "--- the app's log"
grep -a "starter" \$run/app.log | tail -8
} >>\$run/answers.txt 2>&1
EOS
rm -rf /tmp/msc-app-sdk
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-app-sdk/shots \
    "$root/scripts/headless-shell.sh" -t 110 -s true -p "$plugin" -n app-sdk -C "$t/cfg" -- "mkdir -p /tmp/msc-app-sdk/shots; bash $t/drive.sh" || true
echo "answers: /tmp/msc-app-sdk/answers.txt"
echo "next: scripts/probe/plugin_imageedit.sh '' $res/ImageEdit.swapp"
