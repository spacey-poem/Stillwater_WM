#!/usr/bin/env bash
# The volume and brightness OSD, headless (libs/shell_ui/shell_ui/prompts/builtin_display_osd.*): centred as shipped, one card at a time;
# above a Chromebook's keys with [Osd] alignToKeys, on the built-in panel only; Settings > Desktop > On-screen display's
# switches, its preview off until asked for. The two parts run side by side. PASS/FAIL lines, pictures in
# /tmp/msc-osd-<part>/. DARK=1: the dark theme.
#   scripts/probe/osd.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/config/MyShell"; cp "$root/data/defaults/TelemetryService.conf" "$seed/config/MyShell/"
cat >"$seed/common.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
click() { "$MSC_BIN" msg pointer $1 $2 >/dev/null; sleep 0.15; "$MSC_BIN" msg pointer $1 $2 press >/dev/null; sleep 0.08; "$MSC_BIN" msg pointer $1 $2 release >/dev/null; sleep 0.8; }
shot() { sleep 0.4; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $3"; fi; }
conf="$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
[ -z "${DARK:-}" ] || q dark on >/dev/null
EOS
cat >"$seed/keys.sh" <<'EOS'
has "centred as shipped" '^centred' "$(q osd)"
q osd brightness 60 >/dev/null; shot 1-brightness
q osd volume 40 >/dev/null; o="$(q osd)"; has "volume up" '^volume up value 40' "$o"; has "and brightness gave way" '^brightness down' "$o"
at() { sed -n "s/^$1 .* at //p" <<<"$o"; }
has "in the same place" '^same$' "$([ "$(at volume)" = "$(at brightness)" ] && echo same)"; shot 2-volume
sleep 1.8; has "gone by itself" '^volume down' "$(q osd)"
"$MSC_BIN" msg key 0x1008ff02 >/dev/null; sleep 0.6; has "the brightness key shows it" '^brightness up' "$(q osd)"
q osd preview on >/dev/null; sleep 1.9; has "no preview when centred" 'volume down' "$(q osd)"
q osd align on >/dev/null; o="$(q osd)"; has "above the keys: the preview has both up" 'volume up' "$o"; has "and brightness" 'brightness up' "$o"; has "by key" '^keys 60 px from -1 \(preview\)' "$o"; shot 3-keys
q osd align off >/dev/null; o="$(q osd)"; has "centred again, both down" 'brightness down' "$o"; has "volume too" 'volume down' "$o"
printf '\n[Osd]\nalignToKeys=true\n' >>"$conf"; sleep 3; has "read from the file" '^keys' "$(q osd)"
q reload >/dev/null; sleep 2; has "kept over a reload" '^keys' "$(q osd)"
EOS
cat >"$seed/settings.sh" <<'EOS'
$settings --page desktop#osd >$run/settings.log 2>&1 &
sleep 4; has "opening the page shows no popup" 'volume down' "$(q osd)"; shot 1-page
click ${ALIGN:-1069 170}; has "the switch lines it up" '^keys' "$(q osd)"; has "saved" 'alignToKeys=true' "$(grep alignToKeys "$conf")"; has "no preview yet" 'volume down' "$(q osd)"; shot 2-aligned
click ${PREVIEW:-1069 235}; has "the preview when asked" 'volume up' "$(q osd)"; shot 3-preview
click ${ALIGN:-1069 170}; has "switched off: centred" '^centred' "$(q osd)"; has "and down" 'volume down' "$(q osd)"; has "saved off" 'alignToKeys=false' "$(grep alignToKeys "$conf")"
EOS
part() {
    local p=$1
    mkdir -p "$seed/$p/shots" "$seed/$p/bl"; echo 1000 >"$seed/$p/bl/max_brightness"; echo 400 >"$seed/$p/bl/brightness"
    MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$seed/$p/bl" \
        "$root/scripts/headless-shell.sh" -s true -t 45 -n "osd-$p" -p "$plugin" -C "$seed/config" -- \
        "run=/tmp/msc-osd-$p; settings=$root/build/tools/settings/stillwater-settings; ln -s $seed/$p/shots \$run/shots; . $seed/common.sh; . $seed/$p.sh" >/dev/null
    sed "s/^/[$p] /" "/tmp/msc-osd-$p/extra.log" >"$seed/$p.out"
}
part keys & part settings & wait
cat "$seed"/*.out
! grep -q FAIL "$seed"/*.out
[ "$(cat "$seed"/*.out | grep -c PASS)" -ge 22 ] || { echo "FAIL not every check ran"; exit 1; }
