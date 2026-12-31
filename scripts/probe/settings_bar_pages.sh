#!/usr/bin/env bash
# Settings > Desktop > Bar, headless: every bar in one list, and the settings of the one in use under it, drawn by the plugin
# (parts.settings; docs/plugins.md "Drawn settings"). PASS/FAIL lines, pictures in /tmp/msc-barpages-<part>/ (-dark/). The
# parts run side by side.
#   scripts/probe/settings_bar_pages.sh [PLUGIN.so]      DARK=1: the dark theme; ONLY="maclike tidebar nosy faults": which parts
#   maclike  the built-in's rows, Use, its page: size, magnification, hide, shrink; back to the built-in
#   tidebar  its page: the water's setting reaches the bar, height, shrink; the water comes to rest
#   nosy     a page that tries every way out, asked and not
#   faults   one that hangs; one that isn't a component: Settings' own rows
# Build first: packages/maclike/build.sh, packages/tidebar/build.sh, sdk/examples/bar-starter/build.sh build/plugin-pkg
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkgs="$root/build/plugin-pkg"
for p in maclike tidebar skiff; do [ -f "$pkgs/dev.example.$p/settings.wasm" ] || { echo "no $pkgs/dev.example.$p/settings.wasm" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
if [[ " ${ONLY:-faults} " =~ \ (nosy|faults)\  ]]; then
    cargo build -q --release --target wasm32-unknown-unknown --manifest-path "$root/scripts/probe/guests/bar-page/Cargo.toml" --target-dir "$root/build/probe/bar-page-target"
    "${SWR_WASM_TOOLS:-wasm-tools}" component new "$root/build/probe/bar-page-target/wasm32-unknown-unknown/release/bar_page_guest.wasm" -o "$seed/guest.wasm"
fi
mkdir -p "$seed/config/MyShell"; cp "$root/data/defaults/TelemetryService.conf" "$seed/config/MyShell/"
cat >"$seed/common.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
move() { "$MSC_BIN" msg pointer "$@" >/dev/null; }
click() { move $1 $2; sleep 0.15; move $1 $2 press; sleep 0.08; move $1 $2 release; sleep 0.9; }
shot() { sleep 0.4; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $(head -c 700 <<<"$3")"; fi; }
line() { cat "$XDG_CONFIG_HOME/stillwater/shell_layout.conf" 2>/dev/null; }
saved() { cat "$XDG_CONFIG_HOME/stillwater/plugins/$id.json" 2>/dev/null; }
now() { q barstyle | grep '^\*'; }
open() { $settings --page desktop#dock >>$run/settings.log 2>&1 & sp=$!; sleep 3; move 640 20; }
shut() { kill $sp 2>/dev/null; wait $sp 2>/dev/null; sleep 0.5; }
home="$HOME/.local/share/stillwater/plugins"; mkdir -p "$home"
add() { cp -r $pkgs/$1 "$home/"; for i in $(seq 60); do q pkg list 2>/dev/null | grep -q $1 && break; sleep 0.25; done; q pkg enable $1; }
swap() { rm -f "$home/$id/SIGNATURE"; cp "$1" "$home/$id/settings.wasm"; sed -i -E "s/\"settingsPage\": \"[a-z]+\"/\"settingsPage\": \"$2\"/" "$home/$id/manifest.json"; sleep 2; : >$run/settings.log; for i in $(seq 20); do now | grep -q $style && break; q barstyle $style >/dev/null; sleep 0.4; done; }
log() { grep -E "$1" $run/settings.log; }
[ -z "${DARK:-}" ] || q dark on >/dev/null
EOS
cat >"$seed/maclike.sh" <<'EOS'
id=dev.example.maclike style=ext-dev-example-maclike-dock
add $id; sleep 1; open; shot 1-builtin
click ${USE:-1060 250}; has "Use puts it in force" "$style" "$(now)"; sleep 1.5
"$MSC_BIN" msg key 0xff1b >/dev/null; sleep 0.8; shot 2-page  # its style is asked about, over everything: no
h() { line | grep -oE 'height=[0-9]+'; }
swell() { q pkg run $id/state | grep -oE 'swell=[0-9.]+'; }
click ${SIZE:-1040 707}; has "the size slider: the bar's height" 'height=[0-9]+' "$(h)"
click ${MAG0:-438 787}; sleep 0.8; has "magnification off" 'swell=0.0[01]' "$(swell)"
click ${MAG1:-1114 787}; sleep 0.8; has "and all of it" 'swell=(1.00|0.9[0-9])' "$(swell)"; has "kept" 'magnification' "$(saved)"; shot 3-large
click ${HIDE:-1090 907}; sleep 0.8; has "hide until needed" ' float' "$(line)"; shot 4-hidden
click ${SHRINK:-1090 971}; has "shrink to the icon" ' shrink' "$(line)"
click ${HIDE:-1090 907}; has "and out again" '^no$' "$(line | grep -q ' float' && echo yes || echo no)"
click ${BUILTIN:-1088 199}; has "back to the built-in, as it was" '^\* islands' "$(now)"; has "on its edge" ' islands right( shrink)?$' "$(line)"; shot 5-back
has "its page never failed" '^0$' "$(grep -c 'its settings page' $run/settings.log)"
EOS
cat >"$seed/tidebar.sh" <<'EOS'
id=dev.example.tidebar style=ext-dev-example-tidebar-tide
add $id; q barstyle $style; sleep 1; open; shot 1-page
water() { q pkg run $id/state | grep -oE 'water=[0-9.]+'; }
has "gentle to begin with" 'water=1.00' "$(water)"
click ${LIVELY:-1078 619}; sleep 0.8; has "Lively reaches the bar" 'water=1.70' "$(water)"; has "kept" 'lively' "$(saved)"; shot 2-lively
click ${CALM:-935 619}; sleep 0.8; has "Calm too" 'water=0.35' "$(water)"
click ${HEIGHT:-1040 705}; has "the height slider" 'height=[0-9]+' "$(line)"
click ${SHRINK:-1090 761}; has "shrink to the icon" ' shrink' "$(line)"; shot 3-after
sleep 4; a=$(awk '{print $14+$15}' /proc/$sp/stat); sleep 3; b=$(awk '{print $14+$15}' /proc/$sp/stat); has "at rest, Settings draws no frames ($((b - a)) ticks in 3 s)" '^yes$' "$([ $((b - a)) -lt 15 ] && echo yes)"
mkdir -p "$XDG_CONFIG_HOME/stillwater/plugins"; echo '{"water": "lively"}' >"$XDG_CONFIG_HOME/stillwater/plugins/$id.json"; sleep 1.6; shot 4-elsewhere
has "its page never failed" '^0$' "$(grep -c 'its settings page' $run/settings.log)"
EOS
cat >"$seed/nosy.sh" <<'EOS'
id=dev.example.skiff style=ext-dev-example-skiff-deck
add $id; q barstyle $style; sleep 1; open; shot 0-own; shut
swap $guest nosy; open; shot 1-nosy
for w in "url: a confined" "storage: " "notify: none" "height: only in answer" "float: only in answer"; do has "unasked $w" "unasked $w" "$(log unasked)"; done
has "nothing was kept" '^no$' "$(log 'unasked storage: ok' >/dev/null && echo yes || echo no)"
click ${ASK:-536 578}
has "asked, a URL is still refused" 'asked url: a confined' "$(log ' asked')"; has "the height is taken" 'asked height: ok' "$(log ' asked')"; has "and set" 'height=60' "$(line)"
has "it can't float: refused" "asked float: this bar can't" "$(log ' asked')"; shut
EOS
cat >"$seed/faults.sh" <<'EOS'
id=dev.example.skiff style=ext-dev-example-skiff-deck
add $id; q barstyle $style; sleep 1
swap $guest hang; t0=$(date +%s%N); open; shot 2-hang; has "a page that hangs is ended" 'its settings page: it stopped, or took too long' "$(cat $run/settings.log)"
has "and only once" '^1$' "$(log 'its settings page' | wc -l)"; click ${SLIDER:-800 591}; has "Settings' own rows work in its place" 'height=[0-9]+' "$(line)"; shut
echo junk >$run/junk.wasm; swap $run/junk.wasm look; open; shot 3-junk; has "one that is no component: said" 'its settings page' "$(cat $run/settings.log)"
click ${BUILTIN:-1088 169}; has "the way out is there" 'sidebar|topbar|bottombar|islands' "$(now)"; shut
EOS
one() {
    local run=/tmp/msc-barpages-$1${DARK:+-dark}; rm -rf "$run"; mkdir -p "$run/shots"; cp -r "$seed/config" "$seed/config-$1"
    { echo "run=$run pkgs=$pkgs guest=$seed/guest.wasm settings=$root/build/tools/settings/stillwater-settings DARK=${DARK:-}"; cat "$seed/common.sh" "$seed/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/run-$1.sh"
    MYSHELL_CORE_HEADLESS=1280x1080 MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 130 -s true -p "$plugin" -n "barpages-run-$1${DARK:+-dark}" -C "$seed/config-$1" -- \
        "timeout 120 bash $seed/run-$1.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-maclike tidebar nosy faults}; do one "$r" & done
wait
bad=0
for r in ${ONLY:-maclike tidebar nosy faults}; do
    a=/tmp/msc-barpages-$r${DARK:+-dark}/answers.txt; echo "--- $r"; cat "$a"
    grep -q '^FAIL' "$a" && bad=1; grep -q '^finished' "$a" || { echo "FAIL $r did not finish"; bad=1; }
done
exit $bad
