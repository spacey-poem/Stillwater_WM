#!/usr/bin/env bash
# Settings > Desktop > Status icons, headless: each icon's Always / When needed / Hidden goes to TelemetryService.conf and the bar
# follows. PASS/FAIL lines, pictures in /tmp/msc-status-icons/. DARK=1: the dark theme.
# Clicks go to fixed points (1280x800): HIDE_X, ALWAYS_X and SOUND_Y, BT_Y move them if the layout does (section.png shows where).
#   scripts/probe/settings_status_icons.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
[ -x "$settings" ] || { echo "no $settings (cmake --build build --target stillwater-settings)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/config/MyShell" "$seed/shots"
cp "$root/data/defaults/TelemetryService.conf" "$seed/config/MyShell/"
cat >"$seed/run.sh" <<EOS
settings=$settings shots=$seed/shots
EOS
cat >>"$seed/run.sh" <<'EOS'
m() { "$MSC_BIN" msg "$@" >/dev/null; }
shot() { sleep 0.5; touch $shots/shot; for i in $(seq 60); do [ -e $shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $shots/*.png; do mv "$g" "$run/$1.png"; done; }
click() { m pointer $1 $2; sleep 0.2; m pointer $1 $2 press; sleep 0.08; m pointer $1 $2 release; sleep 2.6; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $3"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: $3"; else echo "PASS $1"; fi; }
icons() { "$MSC_BIN" msg plugin skiabar state | grep '^icons'; }
conf="$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
[ -z "${DARK:-}" ] || m plugin dark on
sleep 1.5
"$settings" --page desktop --section statusicons >$run/settings.log 2>&1 & sp=$!
sleep 5; shot section
has "Sound to begin with" audio "$(icons)"
click ${HIDE_X:-1053} ${SOUND_Y:-163}; has "Hidden is kept" '^statusIcon_audio=hidden' "$(cat "$conf")"; hasnt "and the icon goes" audio "$(icons)"
click ${ALWAYS_X:-867} ${BT_Y:-291}; has "Always is kept" '^statusIcon_bluetooth=always' "$(cat "$conf")"; has "and the icon comes" bluetooth "$(icons)"; shot changed
kill $sp
echo finished
EOS
MYSHELL_CORE_HEADLESS_SHOTS="$seed/shots" "$root/scripts/headless-shell.sh" -S -s true -t 32 -n status-icons -p "$plugin" -C "$seed/config" -- "run=/tmp/msc-status-icons; . $seed/run.sh" >/dev/null || true
grep -E 'PASS|FAIL' /tmp/msc-status-icons/extra.log
grep -qx finished /tmp/msc-status-icons/extra.log || { echo "FAIL cut off"; exit 1; }
