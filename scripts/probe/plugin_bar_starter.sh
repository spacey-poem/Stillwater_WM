#!/usr/bin/env bash
# The bar to start your own from (sdk/examples/bar-starter, "Skiff"; sdk/skills/stillwater-bar/SKILL.md), headless:
# PASS/FAIL lines, and pictures in /tmp/msc-barstart/ (-dark/). Everything the skill promises of it: the bar drawn by the
# plugin, its two popouts and its widget's, a window folding in and out, no frames at rest, desktop.read taken back.
#   scripts/probe/plugin_bar_starter.sh [PLUGIN.so]        DARK=1: the dark theme
# PKG=DIR: another build of it (default build/plugin-pkg/dev.example.skiff: sdk/examples/bar-starter/build.sh build/plugin-pkg).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkg="${PKG:-$root/build/plugin-pkg/dev.example.skiff}"
[ -f "$pkg/shell.wasm" ] || { echo "no $pkg (sdk/examples/bar-starter/build.sh build/plugin-pkg)" >&2; exit 1; }
read -r id style < <(python3 -I -c 'import json, sys
m = json.load(open(sys.argv[1])); print(m["id"], "ext-" + m["id"].replace(".", "-") + "-" + m["contributes"]["barStyles"][0]["id"])' "$pkg/manifest.json")
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/config/MyShell" "$seed/bl"; cp "$root/data/defaults/TelemetryService.conf" "$seed/config/MyShell/"
echo 1000 >"$seed/bl/max_brightness"; echo 400 >"$seed/bl/brightness"
run=/tmp/msc-barstart${DARK:+-dark}; rm -rf "$run"; mkdir -p "$run/shots"
cat >"$seed/drive.sh" <<EOF
run=$run pkg=$pkg id=$id style=$style
EOF
cat >>"$seed/drive.sh" <<'EOF'
q() { "$MSC_BIN" msg plugin "$@"; }
t() { q pkg run $id/state; }
key() { "$MSC_BIN" msg key "$@" >/dev/null; }
move() { "$MSC_BIN" msg pointer "$@" >/dev/null; }
click() { move $1 $2; sleep 0.12; move $1 $2 press; sleep 0.06; move $1 $2 release; }
at() { q skiabar target "$1" | { read -r x y w h && echo $((x + w / 2)) $((y + h / 2)); }; }
spot() {
    local b s; b=$(q pkg popout | sed -E 's/.* at ([0-9-]+)[0-9.]*,([0-9-]+).*/\1 \2/'); s=$(t | grep -oE "(^| )$1=[0-9-]+,[0-9-]+" | tail -1 | sed 's/.*=//')
    read -r px py <<<"$b"; echo $((px + ${s%,*})) $((py + ${s#*,}))
}
shot() { sleep 0.2; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $(head -c 700 <<<"$3")"; fi; }
ask() { python3 -I -c 'import os, socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall((" ".join(sys.argv[1:]) + "\n").encode()); s.settimeout(0.3)
try: s.recv(4096)
except TimeoutError: pass' "$@"; }
home="$HOME/.local/share/stillwater/plugins"; mkdir -p "$home"; cp -r $pkg "$home/"
# At half the pace, for the pictures of the way. (A signed package that was changed would be refused: SIGNATURE goes.)
rm -f "$home/$id/SIGNATURE"; sed -i -E 's/("(minimize|restore|open|close)": )[0-9]+/\1700/g' "$home/$id/manifest.json"
for i in $(seq 60); do q pkg list 2>/dev/null | grep -q $id && break; sleep 0.5; done
[ -z "${DARK:-}" ] || q dark on >/dev/null
q pkg enable $id; q barstyle $style
for i in $(seq 20); do t | grep -q 'draws=true' && break; sleep 0.5; done; sleep 1
has "it draws the bar" 'draws=true.* Start=.*Clock=' "$(t)"
seq 1 60 | sed 's/.*/&  The ferry leaves the harbour at a quarter past, wind and tide allowing./' >$run/text.txt
zenity --text-info --title="Harbour times" --filename=$run/text.txt --width=700 --height=480 >/dev/null 2>&1 & sleep 2
has "a window has its place" ' App=' "$(t)"; shot bar
move 640 300; sleep 1.2; t >/dev/null; for i in 1 2 3; do sleep 1; s=$(t); grep -q '^paints=0 ' <<<"$s" && break; done; has "at rest it asks for no frame" '^paints=0 ' "$s"

click $(at clock); sleep 0.15; shot calendar-on-its-way; sleep 0.8; s=$(t)
has "the calendar is its own" '^popout bar:calendar' "$s"; has "and travels out of its button" 'open=[1-9]' "$s"; shot calendar
key 0xff1b; sleep 1.1; s=$(t); has "Escape closes it" '^popout closed' "$s"; has "and it goes back" 'close=[1-9]' "$s"
b=$(at status:audio); [ "$b" != "" ] || b=$(at status:wifi)
click $b; sleep 1.1; has "a status icon opens the control panel" '^popout bar:control' "$(t)"
was=$(cat $run/bl/brightness); click $(spot brightness); sleep 0.8; now=$(cat $run/bl/brightness)
has "its slider does what it says ($was, now $now)" '^yes' "$([ "$now" != "$was" ] && echo yes || t)"; shot control
click $(spot power); sleep 1.1; has "the power button opens the system's menu" '^popout closed' "$(t)"; shot power; key 0xff1b; sleep 0.6

click $(at status:ext:$id/tally); sleep 1.1; has "its own widget's popout" '^popout tally' "$(t)"
click $(spot More); sleep 0.2; click $(spot More); sleep 0.3; shot tally
has "which keeps its number, encrypted" '^SWKV1' "$(head -c 5 "$HOME/.local/share/stillwater/plugin-data/$id/storage/"*; q pkg log $id | grep 'not kept')"; key 0xff1b; sleep 0.6
win=$(q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2 | head -1); t >/dev/null
ask MINIMIZE_WINDOW $win; sleep 0.15; shot window-on-its-way; sleep 0.8; has "a window folds into its place" 'minimize=[1-9]' "$(t)"
click $(at min:$win); sleep 1.2; s=$(t); has "and comes back" 'restore=[1-9]' "$s"; echo "$s" | head -1

python3 -I - "$XDG_CONFIG_HOME/stillwater/plugins.json" $id <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); e = j["enabled"][sys.argv[2]]
e["permissions"] = [p for p in e["permissions"] if p != "desktop.read"]; json.dump(j, open(sys.argv[1], "w"))
PY
sleep 2.5; has "with desktop.read taken back the host draws the slots" 'draws=false' "$(t)"; shot taken-back
echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null
EOF
cp -r "$seed/bl" "$run/bl"
STILLWATER_STORAGE_DIR="$seed/app-storage" MYSHELL_KBD_BACKLIGHT_DIR="$run/bl" MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$run/bl" MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n "barstart${DARK:+-dark}-run" -C "$seed/config" -- "bash $seed/drive.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
cat "$run/answers.txt"
grep -qx finished "$run/answers.txt" || { echo "FAIL the run was cut off (a busy machine?)"; exit 1; }
! grep -q '^FAIL' "$run/answers.txt"
