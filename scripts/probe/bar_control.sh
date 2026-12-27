#!/usr/bin/env bash
# The built-in bars' right end, headless: the Control menu opens in one place whichever icon asked and the icons switch its
# tabs, the shortcuts' popout at the more button (pins, a right click), the bell and do not disturb, which status icons show,
# Switch user (the top bar's run is a session of one of several people).
# The bottom bar and the top bar side by side. It sees the machine's real devices, so it never presses their switches.
# PASS/FAIL lines, pictures in /tmp/msc-barctl-<part>/. DARK=1: the dark theme. ONLY="bottom top"
#   scripts/probe/bar_control.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/run.sh" <<'EOS'
q() { "$MSC_BIN" msg plugin "$@"; }
at() { set -- $(q skiabar target "$1"); echo "$(($1 + $3 / 2)) $(($2 + $4 / 2))"; }
clickat() { "$MSC_BIN" msg pointer $1 $2 >/dev/null; sleep 0.12; "$MSC_BIN" msg pointer $1 $2 press ${3:-} >/dev/null; sleep 0.06; "$MSC_BIN" msg pointer $1 $2 release ${3:-} >/dev/null; sleep 0.7; }
click() { clickat $(at "$1") ${2:-}; }
shot() { sleep 0.3; touch $run/shots/shot; for i in $(seq 60); do [ -e $run/shots/shot ] || break; sleep 0.02; done; sleep 0.3; for g in $run/shots/*.png; do mv "$g" "$run/$1.png"; done; }
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: $3"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: $3"; else echo "PASS $1"; fi; }
state() { q skiabar state; }
pins() { grep '^quickPins=' "$conf"; }
conf="$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
[ -z "${DARK:-}" ] || q dark on >/dev/null
sleep 1.5; "$MSC_BIN" msg pointer 700 400 >/dev/null; sleep 0.5; shot 0-bar
click square; a="$(state)"; has "the sliders open Control" '^control overview ' "$a"; place="$(sed -n 's/^control [a-z]* \([0-9]*\),.*/\1/p' <<<"$a")"; shot 1-control
click status:audio; b="$(state)"; has "Sound's icon switches the tab" '^control audio ' "$b"; has "in the same place" "^control audio $place," "$b"; shot 2-sound
click status:wifi; has "another one" "^control wifi $place," "$(state)"; shot 3-network
click status:wifi; has "the same one closes it" '^control shut' "$(state)"
click status:audio; has "straight to its tab, same place" "^control audio $place," "$(state)"
for t in bluetooth battery tailscale display; do q skiabar control $t >/dev/null; sleep 0.5; shot 4-$t; done
q dark off >/dev/null; sleep 1.2; shot 4-display-day; q dark on >/dev/null; sleep 1.2; shot 4-display-night; [ -n "${DARK:-}" ] || q dark off >/dev/null
has "Display's tab without its icon" "^control display $place," "$(state)"
"$MSC_BIN" msg key 0xff1b >/dev/null; sleep 0.6; has "Escape shuts it" '^control shut' "$(state)"
click more; s="$(state)"; has "the more button opens the shortcuts" '^shortcuts [0-9]' "$s"; shot 5-shortcuts
set -- $(sed -n 's/^shortcuts \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\)/\1 \2 \3 \4/p' <<<"$s"); X=$1 Y=$2
m=($(at more)); has "over (or under) that button" '^yes$' "$(d=$((X + $3 / 2 - m[0])); [ ${d#-} -le 1 ] && echo yes || echo "off by $d")"
hasnt "Overview isn't pinned" overview "$(pins)"
# The tiles: Clipboard, Screenshot, Overview: the third one's pin.
clickat $((X + 12 + 2 * 104 + 82)) $((Y + 54)); has "its pin puts it on the bar" overview "$(pins)"; has "the popout stays" '^shortcuts [0-9]' "$(state)"; shot 6-pinned
clickat $((X + 12 + 2 * 104 + 82)) $((Y + 54)); hasnt "and takes it off" overview "$(pins)"
clickat $((X + 12 + 104 + 40)) $((Y + 80)) right; has "a right click on Screenshot: its menu" 'shotmenu open' "$(state)"; has "the shortcuts gave way" '^shortcuts shut' "$(state)"; shot 7-shotmenu
"$MSC_BIN" msg key 0xff1b >/dev/null; sleep 0.5
click more; click more; has "the more button again closes them" '^shortcuts shut' "$(state)"
c="$(q skiabar target quick:0)"; k=quick:0; [[ $c == no* ]] && k=sc:clipboard
click $k right; has "a right click on a pin doesn't unpin it" clipboard "$(pins)"; "$MSC_BIN" msg key 0xff1b >/dev/null; sleep 0.4
q notify test >/dev/null; sleep 1; has "a notification: the bell says so" 'bell unread' "$(state)"; shot 8-bell
click bell; has "the bell opens them, read" 'bell open' "$(state)"; shot 9-notifications
B=($(sed -n 's/.*bell open \([0-9]*\),\([0-9]*\) \([0-9]*\)x.*/\1 \2 \3/p' <<<"$(state)"))
clickat $((B[0] + B[2] - 28 - 72)) $((B[1] + 24)); has "do not disturb" 'dnd on' "$(q notify)"; shot 10-dnd
click bell; hasnt "the bell again closes them" 'bell open' "$(state)"
sed -i 's/^\[TopBar\]/[TopBar]\nstatusIcon_audio=hidden\nstatusIcon_wifi=needed\nstatusIcon_display=always/' "$conf"; sleep 2.6; s="$(state)"
hasnt "Sound hidden" 'icons .*audio' "$s"; has "Display always" 'icons .*display' "$s"; q skiabar control audio >/dev/null; sleep 0.5; has "Sound's tab stays" "^control audio $place," "$(state)"; shot 11-hidden
q skiabar control overview >/dev/null; sleep 0.7  # its last row: each glyph plays once as the pointer comes
set -- $(sed -n 's/^control [a-z]* \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\)/\1 \2 \3 \4/p' <<<"$(state)")
for i in 1 3 5 7; do "$MSC_BIN" msg pointer $(($1 + $3 * i / 8)) $(($2 + $4 - 38)) >/dev/null; shot 12-hover-$i; done
q skiabar control close >/dev/null
if [ -n "${STILLWATER_PERSON:-}" ]; then  # one of several people's sessions: the last row's second button is the power menu's Switch user
    q skiabar control overview >/dev/null; sleep 0.6
    set -- $(sed -n 's/^control [a-z]* \([0-9-]*\),\([0-9-]*\) \([0-9]*\)x\([0-9]*\)/\1 \2 \3 \4/p' <<<"$(state)")
    clickat $(($1 + $3 * 3 / 8)) $(($2 + $4 - 38)); has "Switch user: to the login screen" 'switch user: to the login screen' "$(cat $run/core.log)"
fi
q reload >/dev/null; sleep 2.5; has "after a reload" 'icons .*display' "$(state)"
echo finished
EOS
part() {
    local p=$1 layout=$2 person=${3:-}
    mkdir -p "$seed/$p/config/MyShell" "$seed/$p/config/stillwater" "$seed/$p/shots"
    cp "$root/data/defaults/TelemetryService.conf" "$seed/$p/config/MyShell/"
    c="$seed/$p/config/MyShell/TelemetryService.conf"
    sed -i '/^quickPins=.*\\"/d' "$c"
    grep -q '^\[TopBar\]' "$c" || printf '\n[TopBar]\n' >>"$c"
    sed -i 's/^\[TopBar\]/[TopBar]\nquickPins="[\\"clipboard\\",\\"settings\\"]"/' "$c"
    echo "$(id -u) $layout" >"$seed/$p/config/stillwater/shell_layout.conf"
    MYSHELL_TEST_PERSON=$person MYSHELL_CORE_HEADLESS=1440x900 MYSHELL_CORE_HEADLESS_SHOTS="$seed/$p/shots" \
        "$root/scripts/headless-shell.sh" -S -s true -t 75 -n "barctl-$p" -p "$plugin" -C "$seed/$p/config" -- \
        "run=/tmp/msc-barctl-$p; ln -s $seed/$p/shots \$run/shots; (. $seed/run.sh); \"\$MSC_BIN\" msg quit" >/dev/null || true
    sed "s/^/[$p] /" "/tmp/msc-barctl-$p/extra.log" >"$seed/$p.out"
}
only=" ${ONLY:-bottom top} "
[[ $only == *" bottom "* ]] && part bottom "bottombar islands left shrink" &
[[ $only == *" top "* ]] && part top "topbar compact" 1 &
wait
cat "$seed"/*.out | grep -E 'PASS|FAIL|finished'
for f in "$seed"/*.out; do grep -q finished "$f" || { echo "FAIL $(basename "$f" .out): cut off"; exit 1; }; done
! grep -q FAIL "$seed"/*.out
