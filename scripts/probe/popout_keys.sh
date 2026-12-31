#!/usr/bin/env bash
# The bar's popouts by keyboard alone, headless: Super+A the Control menu, Super+N the notifications, Super+X the shortcuts: the first control has the
# keyboard, Tab, arrows, Enter, sliders, tabs, a long list, Delete, pins, the Menu key; Escape; opened by the pointer typing is still the window's.
# PASS/FAIL lines, pictures in /tmp/msc-popkeys-<part>/. DARK=1: the dark theme. SPLIT=1. ONLY="control notes shortcuts"
#   scripts/probe/popout_keys.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/run.sh" <<'EOS'
part=$1
q() { "$MSC_BIN" msg plugin "$@"; }
key() { local k i; for k in "$@"; do "$MSC_BIN" msg realkey $k press >/dev/null; done; for ((i = $#; i > 0; i--)); do "$MSC_BIN" msg realkey ${!i} release >/dev/null; done; sleep 0.12; }
at() { set -- $(q skiabar target "$1"); echo "$(($1 + $3 / 2)) $(($2 + $4 / 2))"; }
clickat() { "$MSC_BIN" msg pointer $1 $2 >/dev/null; sleep 0.12; "$MSC_BIN" msg pointer $1 $2 press >/dev/null; sleep 0.06; "$MSC_BIN" msg pointer $1 $2 release >/dev/null; sleep 0.6; }
shot() { sleep 0.3; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: no '$2' in: $(tr '\n' '|' <<<"$3")"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: '$2' in: $(tr '\n' '|' <<<"$3")"; else echo "PASS $1"; fi; }
state() { q skiabar state; }
held() { state | sed -n 's/^held //p'; }
typed() { wc -l <"$run/keys"; }
TAB=15 ENTER=28 SPACE=57 ESC=1 SUPER=125 SHIFT=42 CTRL=29 UP=103 DOWN=108 LEFT=105 RIGHT=106 DEL=111 MENU=127 END=107 A=30 N=49 X=45 B=48
conf="$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
[ -z "${DARK:-}" ] || q dark on >/dev/null
PROBE_APP_ID=probe-notes "$ROOT/build/probe/key_probe" 70 >"$run/keys" 2>&1 &
sleep 2; "$MSC_BIN" msg pointer 700 300 >/dev/null
k=$(typed); key $B; has "the window hears typing" yes "$([ "$(typed)" -gt $k ] && echo yes)"
case $part in
control)
    key $SUPER $A; sleep 0.7; s="$(state)"; has "Super+A: Control" '^control overview' "$s"; first="$(held)"; hasnt "its first control has the keyboard" '^none' "$first"; shot 1-control
    k=$(typed); key $RIGHT; hasnt "right: another one" "^$first\$" "$(held)"
    key $B; has "a letter isn't the window's" same "$([ "$(typed)" = $k ] && echo same)"
    seen=""; for i in $(seq 24); do key $TAB; seen+="$(held)"$'\n'; done
    has "Tab: a level by name" '^(Volume|Brightness|Microphone|Keyboard backlight)' "$seen"; has "the tabs" ', tab, selected' "$seen"; has "the last row" '^(Lock|Settings|Power)' "$seen"
    for i in $(seq 24); do grep -q 'percent' <<<"$(held)" && break; key $TAB; done
    v="$(held)"; n=$(sed 's/.*, \([0-9]*\) percent.*/\1/' <<<"$v"); if [ "${n:-0}" -ge 50 ]; then key $LEFT; else key $RIGHT; fi; sleep 0.4
    has "an arrow on a level: a step of five" '^5$' "$(m=$(held | sed 's/.*, \([0-9]*\) percent.*/\1/'); d=$((m - n)); echo ${d#-})"; shot 2-level
    key $CTRL $TAB; sleep 0.5; s="$(state)"; hasnt "Ctrl+Tab: the next tab" '^control overview' "$s"; hasnt "with the keyboard in it" '^held none' "$s"; shot 3-tab
    key $CTRL $SHIFT $TAB; sleep 0.5; has "and back" '^control overview' "$(state)"
    for i in $(seq 30); do grep -q ', tab' <<<"$(held)" && break; key $TAB; done
    key $RIGHT; key $ENTER; sleep 0.5; hasnt "Enter on a tab goes there" '^control overview' "$(state)"
    key $ESC; sleep 0.6; has "Escape shuts it" '^control shut' "$(state)"; k=$(typed); key $B; has "typing is the window's again" yes "$([ "$(typed)" -gt $k ] && echo yes)"
    clickat $(at square); has "opened by the pointer" '^control overview' "$(state)"; has "nothing has the keyboard" '^none' "$(held)"
    k=$(typed); key $B; has "typing goes on to the window" yes "$([ "$(typed)" -gt $k ] && echo yes)"
    key $TAB; sleep 0.3; hasnt "Tab goes in" '^none' "$(held)"
    set -- $(state | sed -n 's/^control [a-z]* \([0-9-]*\),\([0-9-]*\) .*/\1 \2/p'); clickat $(($1 + 60)) $(($2 + 24)); has "a click takes the ring away" '^none' "$(held)"
    key $SUPER $A; sleep 0.6; has "its key shuts it" '^control shut' "$(state)"
    key $SUPER $A; sleep 0.5; for i in $(seq 30); do grep -q '^Power' <<<"$(held)" && break; key $TAB; done; has "Power is reached" '^Power' "$(held)"; key $ENTER; sleep 0.8; has "and pressed" '^control shut' "$(state)"; key $ESC; sleep 0.4
    key $SUPER $A; sleep 0.4; q reload >/dev/null; sleep 2.5; key $SUPER $A; sleep 0.6; hasnt "after a reload" '^none' "$(held)" ;;
notes)
    for i in 1 2 3 4 5 6 7 8 9; do q notify test >/dev/null; sleep 0.1; done; sleep 0.6
    key $SUPER $N; sleep 0.7; s="$(state)"; has "Super+N: the notifications" 'bell open' "$s"; first="$(held)"; hasnt "the first has the keyboard" '^none' "$first"; shot 1-notes
    has "it says all of itself" '^A test notification, Test, [0-9:]*, Sent by' "$first"
    for i in $(seq 7); do key $DOWN; done; has "down, past what was in view" '^A test' "$(held)"; shot 2-down
    key $RIGHT; has "right: its button" '^Okay' "$(held)"; key $RIGHT; has "and on" '^Dismiss' "$(held)"; key $LEFT; key $LEFT; has "back on the card" '^A test' "$(held)"
    for i in 1 2 3 4 5 6 7 8 9 10; do key $UP; done; shot 3-up
    key $END; key $END; has "End" '^A test' "$(held)"; shot 3-end
    c="$(q notify)"; key $DEL; sleep 0.6; hasnt "Delete takes one away" "^$(head -1 <<<"$c")\$" "$(q notify | head -1)"; hasnt "the one beside it has the keyboard" '^none' "$(held)"; shot 4-deleted
    for i in $(seq 40); do grep -q '^Do not disturb' <<<"$(held)" && break; key $TAB; done; has "Do not disturb, by Tab" '^Do not disturb, off' "$(held)"; shot 5-dnd
    key $SPACE; sleep 0.4; has "Space turns it on" '^Do not disturb, on' "$(held)"; key $SPACE
    key $ESC; sleep 0.5; hasnt "Escape shuts them" 'bell.* open' "$(state)"
    key $SUPER $N; sleep 0.5; key $SUPER $A; sleep 0.6; s="$(state)"; has "Super+A over them: Control" '^control overview' "$s"; hasnt "they gave way" 'bell.* open' "$s"
    key $SUPER $N; sleep 0.6; s="$(state)"; has "and the other way" '^control shut' "$s"; has "open" 'bell.* open' "$s"; key $ESC; sleep 0.4 ;;
shortcuts)
    key $SUPER $X; sleep 0.7; s="$(state)"; has "Super+X: the shortcuts" '^shortcuts [0-9]' "$s"; first="$(held)"; hasnt "the first has the keyboard" '^none' "$first"; shot 1-shortcuts
    key $RIGHT; hasnt "right" "^$first\$" "$(held)"; key $DOWN; a="$(held)"; hasnt "down" '^none' "$a"; key $UP; key $LEFT; has "back" "^$first\$" "$(held)"
    key $TAB; has "Tab: the pins" 'on the bar, (on|off)' "$(held)"; b="$(held)"; key $SPACE; sleep 0.7; hasnt "a pin turned over" "^$b\$" "$(held)"; has "the popout stays" '^shortcuts [0-9]' "$(state)"; shot 2-pin; key $SPACE; sleep 0.5; has "and back" "^$b\$" "$(held)"
    key $SHIFT $TAB; for i in 1 2 3 4 5 6; do grep -q '^Screenshot' <<<"$(held)" && break; key $RIGHT; done; has "Screenshot" '^Screenshot' "$(held)"
    key $MENU; sleep 0.7; has "the Menu key: its menu" 'shotmenu open' "$(state)"; key $ESC; sleep 0.5
    key $SUPER $X; sleep 0.6; for i in 1 2 3 4 5 6; do grep -q '^Overview' <<<"$(held)" && break; key $RIGHT; done; key $ENTER; sleep 0.9; has "Enter runs one" '^shortcuts shut' "$(state)"; shot 3-ran; key $ESC ;;
esac
echo finished
EOS
part() {
    local p=$1
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/shots"
    cp "$root/data/defaults/TelemetryService.conf" "$seed/$p/config/MyShell/"
    mkdir -p "$seed/$p/bl"; echo 1000 >"$seed/$p/bl/max_brightness"; echo 400 >"$seed/$p/bl/brightness"
    MYSHELL_BRIGHTNESS_INTERNAL=headless MYSHELL_BACKLIGHT_DIR="$seed/$p/bl" MYSHELL_CORE_HEADLESS=1440x900 MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" ROOT="$root" \
        "$root/scripts/headless-shell.sh" -S -s true -t 75 -n "popkeys-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "run=/tmp/msc-popkeys-$p; ln -s $seed/$p/shots \$run/shots; (. $seed/run.sh $p); \"\$MSC_BIN\" msg quit" >/dev/null || true
    sed "s/^/[$p] /" "/tmp/msc-popkeys-$p/extra.log" >"$seed/$p.out"
}
for p in ${ONLY:-control notes shortcuts}; do part $p & done
wait
cat "$seed"/*.out | grep -E 'PASS|FAIL|finished'
for f in "$seed"/*.out; do grep -q finished "$f" || { echo "FAIL $(basename "$f" .out): cut off"; exit 1; }; done
! grep -q FAIL "$seed"/*.out
