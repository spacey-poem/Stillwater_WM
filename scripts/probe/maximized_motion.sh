#!/usr/bin/env bash
# Over a maximized window, frame by frame (the core records them: MYSHELL_CORE_HEADLESS_RECORD), headless on 1280x800:
#   bottom top side           Super+A twice: the Control menu comes with the bar, as one piece, never a gap between them, and
#                             nothing of it is left when the bar starts to go (five times slower)
#   islands tidebar maclike   the same, but there the bar is all there before anything of the menu shows
#                             (maclike: its strip is always there, and its dock stays away)
#   flight    a tile maximized, restored, and turned round half-way: always seen whole, over its neighbour, straight there
#             (sflight: with the interface in a process of its own, needs build/split)
#   closing   the Control menu's levels are in it for as long as it is seen, closing six times slower
# The parts run side by side (~30 s). PASS/FAIL lines; frames and tables in /tmp/msc-maxmo-<part>/rec/.
# tidebar and maclike need their packages built (packages/<name>/build.sh), else they are left out.
#   [ONLY="top flight"] scripts/probe/maximized_motion.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="$(realpath "${1:-$root/build/plugin/stillwater/libstillwater-interface.so}")"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/run.sh" <<'EOS'
R="$MYSHELL_CORE_HEADLESS_RECORD"
q() { "$MSC_BIN" msg plugin "$@"; }
ask() { python3 "$root/scripts/probe/sock.py" 0.05 "$@" >/dev/null 2>&1; }
keys() { "$MSC_BIN" msg realkey 125 press >/dev/null; "$MSC_BIN" msg realkey 30 press >/dev/null; "$MSC_BIN" msg realkey 30 release >/dev/null; "$MSC_BIN" msg realkey 125 release >/dev/null; }
rec() { mkdir -p "$R/$1"; touch "$R/on"; sleep 0.05; }
cut() { rm -f "$R/on"; sleep 0.2; mv "$R"/*.rgb "$R/$1/"; }
win() { q windows | python3 -I -c 'import json, sys
print(next((w["id"] for s in json.load(sys.stdin)["workspaces"] for w in s["windows"] if w["app_id"] == sys.argv[1]), ""))' "$1"; }
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done
"$MSC_BIN" msg pointer 500 400 >/dev/null
if [ -n "${PKG:-}" ]; then
    mkdir -p "$HOME/.local/share/stillwater/plugins"; cp -r "$root/build/plugin-pkg/$PKG" "$HOME/.local/share/stillwater/plugins/"
    for i in $(seq 60); do q pkg list 2>/dev/null | grep -q "$PKG" && break; sleep 0.3; done
    q pkg enable $PKG; q barstyle $STYLE
    for i in $(seq 40); do q pkg run $PKG/state | grep -q 'draws=true' && break; sleep 0.25; done; sleep 1
fi
PROBE_APP_ID=left PROBE_COLOR=ffcc3333 "$root/build/probe/key_probe" 60 >/dev/null 2>&1 & sleep 1
PROBE_APP_ID=seen PROBE_COLOR=ff33aa33 "$root/build/probe/key_probe" 60 >/dev/null 2>&1 & sleep 1.2
id=$(win seen)
case $part in
*flight)
    rec max; ask "MAXIMIZE_WINDOW $id"; sleep 1.2; cut max; sleep 0.4
    rec back; ask "UNMAXIMIZE_WINDOW $id"; sleep 1.2; cut back; sleep 0.4
    rec round; ask "MAXIMIZE_WINDOW $id"; sleep 0.12; ask "UNMAXIMIZE_WINDOW $id"; sleep 1.4; cut round ;;
closing)
    rec bare; keys; sleep 1.8; cut bare; rec shut; keys; sleep 2.5; cut shut ;;
*)
    ask "MAXIMIZE_WINDOW $id"; sleep 1.8
    rec bare; q skiabar >/dev/null; keys; sleep $long; cut bare
    rec shut; keys; sleep $((long + 1)); cut shut ;;
esac
echo finished
EOS
part() {
    local p=$1 layout=$2 pkg=${3:-} style=${4:-} split=
    [ $p = sflight ] && split=1
    local slow=; case $p in closing) slow=6 ;; bottom | top | side) slow=5 ;; esac
    mkdir -p "$seed/$p/bl"; echo 1000 >"$seed/$p/bl/max_brightness"; echo 400 >"$seed/$p/bl/brightness"
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/rec"
    cp "$root/data/defaults/TelemetryService.conf" "$seed/$p/config/MyShell/"
    [ -z "$layout" ] || echo "$(id -u) $layout" >"$seed/$p/config/stillwater/shell_layout.conf"
    env ${split:+SPLIT=1} ${slow:+STILLWATER_SHEET_SLOW=$slow} MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$seed/$p/bl" MYSHELL_CORE_HEADLESS=1280x800 MYSHELL_CORE_HEADLESS_RECORD="$seed/$p/rec" \
        "$root/scripts/headless-shell.sh" -S -s true -t 60 -n "maxmo-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "export root=$root part=$p long=$([ -n "$slow" ] && echo 5 || echo 2) PKG=$pkg STYLE=$style; bash $seed/run.sh; \"\$MSC_BIN\" msg quit" >/dev/null 2>&1 || true
    grep -qx finished "/tmp/msc-maxmo-$p/extra.log" || echo "FAIL cut off: /tmp/msc-maxmo-$p/extra.log"
    rm -rf "/tmp/msc-maxmo-$p/rec"; mv "$seed/$p/rec" "/tmp/msc-maxmo-$p/rec"
    python3 -I "$root/scripts/probe/maximized_motion.py" "/tmp/msc-maxmo-$p/rec" $p
}
i=0
for p in ${ONLY:-bottom top side islands tidebar maclike flight sflight closing}; do
    case $p in
    closing | bottom) part $p "bottombar islands left shrink" >"$seed/$p.out" 2>&1 & ;;
    top) part $p "topbar compact" >"$seed/$p.out" 2>&1 & ;;
    side) part $p "sidebar bar left shrink" >"$seed/$p.out" 2>&1 & ;;
    islands) part $p "sidebar islands right shrink" >"$seed/$p.out" 2>&1 & ;;
    tidebar) [ -f "$root/build/plugin-pkg/dev.example.tidebar/shell.wasm" ] || { echo "[$p] left out: not built"; continue; }
        part $p "" dev.example.tidebar ext-dev-example-tidebar-tide >"$seed/$p.out" 2>&1 & ;;
    maclike) [ -f "$root/build/plugin-pkg/dev.example.maclike/shell.wasm" ] || { echo "[$p] left out: not built"; continue; }
        part $p "" dev.example.maclike ext-dev-example-maclike-dock >"$seed/$p.out" 2>&1 & ;;
    *flight) part $p "" >"$seed/$p.out" 2>&1 & ;;
    esac
    [ $((++i % 4)) != 0 ] || wait
done
wait
for f in "$seed"/*.out; do sed "s/^/[$(basename "$f" .out)] /" "$f"; done
! grep -q FAIL "$seed"/*.out
