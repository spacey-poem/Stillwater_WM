#!/usr/bin/env bash
# Settings > Automation > App menus, headless: two open apps are listed (code, org.example.Notes) and one set in
# the file but not open; the corner switch, then Full, Off and Automatic for the first app, each checked in
# TelemetryService.conf. PASS/FAIL lines; pictures in /tmp/msc-app-menus/.
#   scripts/probe/settings_app_menus.sh [PLUGIN.so]
# Clicks go to fixed points (1280x800): SW="x y", ROW_Y, FULL_X, OFF_X, AUTO_X (the pictures show where).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
hosted="$root/build/probe/hosted_probe"
for f in "$settings" "$hosted" "$plugin"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
run=/tmp/msc-app-menus

seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u; mkdir -p /tmp/msc-app-menus/shots
m() { "\$MSC_BIN" msg "\$@"; }
conf="\${XDG_CONFIG_HOME:-\$HOME/.config}/MyShell/TelemetryService.conf"
nudge() { m pointer 5 300 >/dev/null; sleep 0.1; m pointer 6 301 >/dev/null; }
shot() { nudge; sleep 0.5; touch $run/shots/shot; sleep 0.2; nudge; sleep 0.8; mv $run/shots/*.png "$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.2; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; }
has() { for _ in \$(seq 20); do grep -qxF "\$2" "\$conf" && { echo "PASS \$1"; return; }; sleep 0.1; done; echo "FAIL \$1: no '\$2'"; }
hasnt() { for _ in \$(seq 20); do grep -q "\$2" "\$conf" || { echo "PASS \$1"; return; }; sleep 0.1; done; echo "FAIL \$1: '\$2' still there"; }
for _ in \$(seq 80); do m plugin ping >/dev/null 2>&1 && break; sleep 0.25; done
sleep 4
mkdir -p "\$(dirname "\$conf")"
printf '[TopBar]\nappMenuCorner=false\n\n[AppAutomation]\nfirefox=off\n' >"\$conf"
{
"$hosted" 48 code@0 org.example.Notes@0 >$run/hosted.log 2>&1 &
sleep 2
"$settings" --page app_menus >$run/settings.log 2>&1 & sp=\$!
sleep 5
shot page
click ${SW:-1068 181}; has "corner switched on" "appMenuCorner=true"
click ${FULL_X:-920} ${ROW_Y:-369}; has "code set to Full" "code=atspi"
sleep 0.6; shot full
click ${OFF_X:-1065} ${ROW_Y:-369}; has "code set to Off" "code=off"
click ${AUTO_X:-853} ${ROW_Y:-369}; hasnt "code back to Automatic" "^code="
has "the other app's choice kept" "firefox=off"
kill \$sp; "$settings" --page desktop >>$run/settings.log 2>&1 & sp=\$!
sleep 4; shot desktop
kill \$sp
} >$run/answers.txt 2>&1
EOS
MYSHELL_CORE_HEADLESS_SHOTS="$run/shots" "$root/scripts/headless-shell.sh" -t 50 -s true -p "$plugin" -n app-menus -- "bash $seed/drive.sh" >/dev/null 2>&1 || true
cat "$run/answers.txt"
grep -q PASS "$run/answers.txt" && ! grep -q FAIL "$run/answers.txt"
