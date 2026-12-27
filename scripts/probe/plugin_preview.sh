#!/usr/bin/env bash
# Packages' icons and square pictures (manifest `icon`, `preview`: docs/plugins.md "Icon and preview") in Settings,
# headless: the Plugins list, one plugin's page, the bar styles, the lock screens; then square corners in the dark, and
# round ones. A bad picture is left out shape by shape and said so. Pictures in /tmp/msc-preview-<part>/. The parts run side by side.
#   scripts/probe/plugin_preview.sh [PLUGIN.so]        ONLY="light square round": which parts
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
[ -x "$settings" ] || { echo "no $settings" >&2; exit 1; }
seed="$(mktemp -d)"; trap 'rm -rf "$seed"' EXIT
# The packages with this checkout's manifests (so unsigned): built ones, which their folder must have the parts of.
mkdir -p "$seed/pkgs"
for src in packages/{maclike,tidebar,music,scratchpad} sdk/examples/{bar-starter,sealed-bar,layout-bar,weathervane,wasm-hello} packages/backlit; do
    m="$root/$src/manifest.json"; id=$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["id"])' "$m")
    [ -d "$root/build/plugin-pkg/$id" ] || { echo "(no build/plugin-pkg/$id: left out)"; continue; }
    cp -r "$root/build/plugin-pkg/$id" "$seed/pkgs/"; rm -f "$seed/pkgs/$id/SIGNATURE"; cp "$m" "$seed/pkgs/$id/"
done
# One whose picture is half wrong, never turned on.
mkdir -p "$seed/pkgs/dev.example.crooked"; cp "$seed/pkgs/dev.example.tideline/shell.wasm" "$seed/pkgs/dev.example.crooked/"
cat >"$seed/pkgs/dev.example.crooked/manifest.json" <<'J'
{ "id": "dev.example.crooked", "name": "Crooked", "version": "1.0", "parts": { "shell": "shell.wasm" }, "icon": "/etc/passwd",
  "preview": [ { "box": [0, 0, 50, 100], "fill": "primary" }, { "box": [50, 0, 50, 100], "fill": "#ff0000" }, { "path": "M0 0 L9 9 <x>" } ] }
J
one() {
    local part=$1 run=/tmp/msc-preview-$1; rm -rf "$run"; mkdir -p "$run/shots" "$seed/config-$part/MyShell"
    cp "$root/data/defaults/TelemetryService.conf" "$seed/config-$part/MyShell/"
    [ $part != square ] || sed -i 's/^radiusPx=.*/radiusPx=0/' "$seed/config-$part/MyShell/TelemetryService.conf"
    [ $part != round ] || sed -i 's/^radiusPx=.*/radiusPx=28/' "$seed/config-$part/MyShell/TelemetryService.conf"
    cat >"$seed/run-$part.sh" <<EOF
q() { "\$MSC_BIN" msg plugin "\$@"; }
shot() { sleep 0.3; touch $run/shots/shot; for i in \$(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.4; mv $run/shots/*.png $run/\$1.png; }
page() { "$settings" --page "\$1" >>$run/settings.log 2>&1 & sp=\$!; sleep 4; shot \$2; kill \$sp; wait \$sp 2>/dev/null; sleep 0.6; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"; cp -r $seed/pkgs/* "\$HOME/.local/share/stillwater/plugins/"
for i in \$(seq 60); do q pkg list 2>/dev/null | grep -q maclike && break; sleep 0.3; done
[ $part != square ] || q dark on
q pkg enable dev.example.maclike; q pkg enable dev.example.tideline; sleep 2
page plugins list
page plugins/dev.example.maclike page
page "desktop#pluginbars" bars
[ $part != light ] || { page plugins/dev.example.tidebar tidebar; page plugins/dev.stillwater.music music; page plugins/dev.example.crooked crooked; page "lock#locklook" lock; }
echo finished; "\$MSC_BIN" msg quit >/dev/null
EOF
    MYSHELL_CORE_HEADLESS=1280x1000 MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n "preview-run-$part" -C "$seed/config-$part" -- "bash $seed/run-$part.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
parts=${ONLY:-light square round}
for p in $parts; do one $p & done; wait
rc=0
is() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: $2"; rc=1; fi; }
for p in $parts; do is "$p: finished" "$(tail -1 /tmp/msc-preview-$p/answers.txt)" finished; done
# The corners of the square on Mac-like's page (SQUARE: its left and top): cut by the theme's roundness.
read -r X Y <<<"${SQUARE:-393 113}"
corner() { python3 -I -c 'import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB"); x, y = int(sys.argv[2]), int(sys.argv[3]); page = im.getpixel((x - 3, y - 3))
print(next((i for i in range(48) if max(abs(a - b) for a, b in zip(im.getpixel((x + i, y + i)), page)) > 14), "none"))' /tmp/msc-preview-$1/page.png $X $Y; }
cut() { c=$(corner $1); is "$1: the corner is cut $2 to $3 px in ($c)" "$([ "$c" != none ] && [ $c -ge $2 ] && [ $c -le $3 ] && echo yes)" yes; }
for p in $parts; do case $p in light) cut light 5 8;; square) cut square 0 1;; round) cut round 8 11;; esac; done
exit $rc
