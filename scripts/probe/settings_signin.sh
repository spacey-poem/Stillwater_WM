#!/usr/bin/env bash
# Settings > Privacy & security > Login screen, headless, with a stand-in for stillwater-system-setup that answers `display state`
# as told: how it is now, each button's command typed but not run, run by Enter, and the page says what changed.
# PASS/FAIL lines; pictures in /tmp/msc-settings-signin/.
#   scripts/probe/settings_signin.sh [PLUGIN.so]
# Needs build/ with -DMYSHELL_DEV_OVERRIDES=ON (STILLWATER_SETTINGS_SETUP).
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" settings-signin 60 true "$@"
run=/tmp/msc-settings-signin; w="$run/w"; mkdir -p "$w/bin"
m() { "$core" msg "$@"; }
printf 'manager=gdm\nmissing=\nrunning=no\nboots=no\n' >"$w/state"; : >"$w/ran"
cat >"$w/setup" <<S
#!/bin/bash
display_state() { cat "$w/state"; }
echo "\$*" >>"$w/ran"
case "\$2" in state) display_state ;; on) sed -i s/boots=no/boots=yes/ "$w/state" ;; off) sed -i s/boots=yes/boots=no/ "$w/state" ;; esac
S
printf '#!/bin/sh\nexec "$@"\n' >"$w/bin/sudo"; chmod +x "$w/setup" "$w/bin/sudo"
nudge() { m pointer 5 300 >/dev/null; sleep 0.1; m pointer 6 301 >/dev/null; }
shot() { nudge; sleep 0.4; grim "$run/$1.png"; }
click() { m pointer "$1" "$2" >/dev/null; sleep 0.2; m pointer "$1" "$2" press >/dev/null; sleep 0.1; m pointer "$1" "$2" release >/dev/null; }
open() { [ -n "${sp:-}" ] && kill "$sp" && wait "$sp" 2>/dev/null
    HOME="$w" SHELL=/bin/bash PATH="$w/bin:$PATH" STILLWATER_SETTINGS_SETUP="$w/setup" "$here/build/tools/settings/stillwater-settings" --page "signin${1:+#$1}" >>"$run/settings.log" 2>&1 & sp=$!; sleep 4; }
ran() { grep -v 'display state' "$w/ran" | tail -1; }
soon() { for _ in $(seq 20); do [[ $(ran) == "$2" ]] && { echo "PASS $1"; return; }; sleep 0.1; done; echo "FAIL $1: $(ran)"; }
for _ in $(seq 80); do m plugin ping >/dev/null 2>&1 && break; sleep 0.25; done
sleep 1

open; shot now
open signin_do; shot buttons
click ${ON:-1055 665}; sleep 1.5; shot typed
[ -z "$(ran)" ] && echo "PASS typed, not run" || echo "FAIL ran by itself: $(ran)"
m testkey 28 >/dev/null; soon "Enter runs it" "display on"
sleep 1; shot on
sed -i 's/^missing=.*/missing=\/usr\/local\/bin\/stillwater-core/' "$w/state"; open signin_do; shot missing
printf 'manager=lightdm\nmissing=\nrunning=try\nboots=no\n' >"$w/state"; open; shot trying
kill "$sp"
echo finished
