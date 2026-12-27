#!/usr/bin/env bash
# Tray icons of one colour, headless (shell_ui/bar/tray_icon.cpp): a white, a black and a coloured one on the built-in bars and on four
# plugins' (Mac-like's strip is on the wallpaper, dark in either theme; Tideline's and Driftdock's icons are drawn by the host), in the light theme, then the dark one as it runs.
# PASS/FAIL by the plate's pixels; pictures in /tmp/msc-tray-<bar>/{light,dark}.png.
#   scripts/probe/tray_icons.sh [PLUGIN.so]       ONLY="bottom top islands maclike tidebar tideline driftdock"
# Build the plugins first: packages/{maclike,tidebar}/build.sh, scripts/probe/plugin_pkg.sh sdk/examples/sealed-bar,
# sdk/examples/layout-bar/build.sh build/plugin-pkg
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/look.py" <<'EOF'
# look.py PICTURE THEME.json light|dark(the ground) GROUPS: how many of the tray's icons have a plate of that scheme's primary.
import json, sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
c = json.load(open(sys.argv[2]))["schemes"][sys.argv[3]]["primary"].lstrip("#")
want = tuple(int(c[i:i + 2], 16) for i in (0, 2, 4))
px, (w, h) = im.load(), im.size
hit = {(x, y) for y in range(h) for x in range(w) if max(abs(a - b) for a, b in zip(px[x, y], want)) <= 6}
found = []
while hit:  # each patch of that colour
    todo, patch = [hit.pop()], []
    while todo:
        x, y = todo.pop(); patch.append((x, y))
        for n in ((x + dx, y + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1)):
            if n in hit: hit.remove(n); todo.append(n)
    xs, ys = [p[0] for p in patch], [p[1] for p in patch]
    bw, bh = max(xs) - min(xs) + 1, max(ys) - min(ys) + 1
    if 14 <= bw <= 34 and abs(bw - bh) <= 2 and 40 < len(patch) < bw * bh * 0.8:
        inside = [px[x, y] for x in range(min(xs) + bw // 3, max(xs) - bw // 3) for y in range(min(ys) + bh // 5, max(ys) - bh // 5)]
        lum = lambda p: sum(p) / 3
        found.append("white" if any(lum(p) > 240 for p in inside) else "black" if any(lum(p) < 30 for p in inside) else "other")
print(" ".join(sorted(found)) or "none")
EOF
cat >"$seed/run.sh" <<'EOF'
q() { "$MSC_BIN" msg plugin "$@"; }
shot() { sleep 0.3; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
is() { if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: '$3', not '$2'"; fi; }
"$MSC_BIN" msg pointer 700 400 >/dev/null
for k in white black "teal NeedsAttention"; do python3 -u $scripts/sni_tray.py $k >"$run/tray-${k%% *}.log" 2>&1 & sleep 0.3; done
if [ -n "$pkg" ]; then
    home="$HOME/.local/share/stillwater/plugins"; mkdir -p "$home"; cp -r "$pkg" "$home/"; id=$(basename "$pkg")
    for i in $(seq 60); do q pkg list 2>/dev/null | grep -q $id && break; sleep 0.3; done
    q pkg enable $id; q barstyle $style; sleep 3
fi
theme="$XDG_CONFIG_HOME/stillwater/app_theme.json"
# (each picture with the palette it was drawn in: another wallpaper brings another)
q dark off >/dev/null; sleep 2.5; shot light; cp "$theme" $run/light.json
q dark on >/dev/null; sleep 2.5; shot dark; cp "$theme" $run/dark.json
# On a light ground the white one gets a plate, on a dark one the black one; the coloured one never.
if [ "$bar" = maclike ]; then is "light theme, on the wallpaper" black "$(python3 $look $run/light.png $run/light.json dark)"
else is "light theme" white "$(python3 $look $run/light.png $run/light.json light)"; fi
is "dark theme" black "$(python3 $look $run/dark.png $run/dark.json dark)"
if [ "$bar" = driftdock ]; then  # what the bar is told of them (bar-layout.tray-icons)
    s="$(q pkg run $id/slots)"
    is "the bar is told which are tray icons" 3 "$(grep -oE '\(tray:[^)]*\)<tray!?>' <<<"$s" | wc -l)"
    is "and no other" 3 "$(grep -oE '<tray!?>' <<<"$s" | wc -l)"
    is "and which asks for attention" 1 "$(grep -o '<tray!>' <<<"$s" | wc -l)"
fi
echo finished
EOF
part() {
    local p=$1 layout=$2 pkg=${3:-} style=${4:-}
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/shots"
    cp "$root/data/defaults/TelemetryService.conf" "$seed/$p/config/MyShell/"
    cp "$root/data/defaults/app_theme.json" "$seed/$p/config/stillwater/" 2>/dev/null || true
    echo "$(id -u) $layout" >"$seed/$p/config/stillwater/shell_layout.conf"
    MYSHELL_CORE_HEADLESS=1440x900 MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" \
        "$root/scripts/headless-shell.sh" -S -s true -t 60 -n "tray-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "run=/tmp/msc-tray-$p scripts=$root/scripts/probe look=$seed/look.py bar=$p pkg='$pkg' style='$style'; ln -s $seed/$p/shots \$run/shots; (. $seed/run.sh); \"\$MSC_BIN\" msg quit" >/dev/null || true
    sed "s/^/[$p] /" "/tmp/msc-tray-$p/extra.log" >"$seed/$p.out"
}
only=" ${ONLY:-bottom top islands maclike tidebar tideline driftdock} "
pk="$root/build/plugin-pkg" below="bottombar islands left shrink"
start() {  # three sessions at a time, the next as soon as one is done
    [[ $only == *" $1 "* ]] || return 0
    while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-3}" ]; do wait -n || true; done
    part "$@" &
}
start maclike "$below" "$pk/dev.example.maclike" ext-dev-example-maclike-dock
start tidebar "$below" "$pk/dev.example.tidebar" ext-dev-example-tidebar-tide
start tideline "$below" "$pk/dev.example.tideline" ext-dev-example-tideline-tide
start driftdock "$below" "$pk/dev.example.driftdock" ext-dev-example-driftdock-dock
start bottom "$below"
start top "topbar compact"
start islands "sidebar islands right shrink"
wait
cat "$seed"/*.out | grep -E 'PASS|FAIL|finished'
for f in "$seed"/*.out; do grep -q finished "$f" || { echo "FAIL $(basename "$f" .out): cut off"; exit 1; }; done
! grep -q FAIL "$seed"/*.out
