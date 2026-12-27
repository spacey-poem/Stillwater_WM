#!/usr/bin/env bash
# Floating containers (plugin roles/float_containers.cpp), headless: the scratchpad (a PiP-layer
# app) gets a container icon of its own ("flt:<id>") past a divider, and no running cell; a click
# on a focused one hides it (minimized, not in the tray), another brings it back; a plain floating
# window goes in and out with `msg plugin containers in/out`; it isn't in Alt+Tab; it survives a
# reload; with input.conf float_containers=0 the bar is as before.
# Answers and screenshots in /tmp/msc-float-containers/.
#   scripts/probe/float_containers.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
pkg="$root/build/plugin-pkg/dev.stillwater.scratchpad"
[ -f "$pkg/app.wasm" ] || { echo "no $pkg (packages/scratchpad/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/preinstalled" "$seed/MyShell"
cp -r "$pkg" "$seed/preinstalled/"
printf '[TopBar]\nquickPins="[\\"settings\\",\\"clipboard\\",\\"scratchpad\\"]"\n' >"$seed/MyShell/TelemetryService.conf"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-float-containers
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 0.8; }
target() { m plugin skiabar target "\$1"; }
clickkey() { local t; t=\$(target "\$1"); case "\$t" in no*) echo "\$t"; return;; esac; read -r bx by bw bh <<<"\$t"; echo "click \$1 at \$t"; click \$((bx + bw / 2)) \$((by + bh / 2)); }
scratch() { m plugin containers | awk '/sw.dev.stillwater.scratchpad/ { print \$1 }'; }
sleep 15
{
echo "--- the scratchpad opens: a container"
clickkey "\$(m plugin skiabar shortcut-key ext:dev.stillwater.scratchpad/scratchpad)"
sleep 5
m plugin containers
id=\$(scratch)
echo "id=\$id"
echo "its icon:"; target "flt:\$id" || echo "(no flt target)"
echo "no running cell:"; target "win:\$id" || echo "(none: good)"
} >\$run/answers.txt 2>&1
shot shown
{
echo "--- a click on its icon (focused): hidden"
clickkey "flt:\$(scratch)"
m plugin containers
echo "in the tray?"; target "min:\$(scratch)" || echo "(not in the tray: good)"
} >>\$run/answers.txt 2>&1
shot hidden
{
echo "--- again: shown and focused"
clickkey "flt:\$(scratch)"
m plugin containers
echo "--- GET_WINDOWS still lists it among PiP windows (count)"
m plugin windows | grep -c "sw.dev.stillwater.scratchpad" || true
echo "--- reload"
m plugin reload
sleep 3
m plugin containers
echo "--- an app's container can't be taken out"
m plugin containers out \$(scratch)
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

STILLWATER_PREINSTALLED_PLUGINS="$seed/preinstalled" STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-float-containers/shots \
    "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n float-containers -C "$seed" -- "mkdir -p /tmp/msc-float-containers/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-float-containers/answers.txt"
