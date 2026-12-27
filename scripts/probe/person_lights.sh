#!/usr/bin/env bash
# The lights with several people signed in on one screen (data/kbd-backlight, data/screen-backlight under STILLWATER_PERSON;
# docs/split-plan.md, section 16): made-up devices and a stand-in for the core, no session (a few seconds).
#   scripts/probe/person_lights.sh
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
t="$(mktemp -d)"; trap 'rm -rf "$t"' EXIT
mkdir -p "$t"/{bin,run} "$t/leds/x::kbd_backlight" "$t/panel"
echo 100 >"$t/leds/x::kbd_backlight/max_brightness"; echo 1000 >"$t/panel/max_brightness"
kbd="$t/leds/x::kbd_backlight/brightness" panel="$t/panel/brightness"
# The core: writes what it's asked to, as logind would for it.
cat >"$t/bin/stillwater-core" <<S
#!/bin/sh
echo "\$*" >>$t/core.log
[ "\$1 \$2" = "msg backlight" ] || exit 1
case \$3 in leds) f=$kbd;; backlight) f=$panel;; *) exit 1;; esac
chmod 644 \$f; echo "\$5" >\$f; chmod 444 \$f
S
printf '#!/bin/sh\necho "$*" >>%s/busctl.log\n' "$t" >"$t/bin/busctl"; chmod +x "$t/bin/"*
light() { chmod 644 "$1" 2>/dev/null; echo "$2" >"$1"; chmod 444 "$1"; }  # nobody but the core may write
as() { local w=$1; shift; env HOME="$t/home-$w" XDG_RUNTIME_DIR="$t/run" STILLWATER_PERSON="${PERSON-1}" PATH="$t/bin:$PATH" MYSHELL_ON_SCREEN_FILE="$t/on" MYSHELL_KBD_BACKLIGHT_DIR="$t/leds/x::kbd_backlight" MYSHELL_BACKLIGHT_DIR="$t/panel" bash "$here/data/$1" "${@:2}"; }
rc=0; check() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1 (keyboard $(cat "$kbd"), panel $(cat "$panel"))"; rc=1; fi; }
mkdir -p "$t"/home-{a,b}/.config
light "$kbd" 40; light "$panel" 600; id -un >"$t/on"

as a kbd-backlight init; as a screen-backlight init
check "a new account signs in: the lights as they are" '[ "$(cat $kbd)" = 40 ] && [ "$(cat $panel)" = 600 ]'
as a kbd-backlight set 70%; as a screen-backlight set 50%
check "set by who is on screen, through the core" '[ "$(cat $kbd)" = 70 ] && [ "$(cat $panel)" = 500 ] && grep -q "backlight leds x::kbd_backlight 70" $t/core.log'
as a kbd-backlight roll-down
check "down for want of input" '[ "$(cat $kbd)" = 0 ]'
echo somebody-else >"$t/on"
as a kbd-backlight leave
check "up again as somebody else takes the screen" '[ "$(cat $kbd)" = 70 ]'
as a kbd-backlight roll-down; as a kbd-backlight set 0; as a screen-backlight dim 10%; as a screen-backlight set 5%
check "who is away changes nothing" '[ "$(cat $kbd)" = 70 ] && [ "$(cat $panel)" = 500 ]'
light "$kbd" 20; light "$panel" 300; id -un >"$t/on"
as a kbd-backlight sync; as a screen-backlight sync; as a kbd-backlight roll-down; as a kbd-backlight roll-up; as a screen-backlight dim 10%; as a screen-backlight roll-up
check "back: what the other left is the level" '[ "$(cat $kbd)" = 20 ] && [ "$(cat $panel)" = 300 ]'
light "$kbd" 0; rm -rf "$t/run"/*; as a kbd-backlight init
check "signing in to a dark keyboard: their own level" '[ "$(cat $kbd)" = 20 ]'
check "logind is never asked by them" '[ ! -e $t/busctl.log ]'
light "$kbd" 0; PERSON= as a kbd-backlight set 30%; check "with one person it is logind, as before" 'grep -q "ssu leds x::kbd_backlight 30" $t/busctl.log'
exit $rc
