#!/usr/bin/env bash
# Sticky modifiers stand aside for games, headless (plugin policy/game_keys.cpp, the core's
# shortcuts-inhibit bypass, the MS_WIN_KEYS_INHIBIT / MS_WIN_POINTER_LOCKED flags). key_probe
# clients stand in for an ordinary app and for games of each kind; keys go the whole way
# (`msg realkey`). Sticky modifiers, Shift's double tap and Caps Lock as the launcher are on.
#   base  an ordinary app: a tapped Shift is held
#   j     SteamAppId in its environment: a tapped Ctrl is a plain tap, Caps Lock reaches it,
#         GET_GAME_KEYS lists it; back on the ordinary app, sticky keys again
#   k     a steam_app_<id> class (Proton); gamemoderun's LD_PRELOAD
#   l     the person's list: SET_GAME_APPS add/remove, game_apps.conf
#   m     a window that holds the keyboard (keyboard-shortcuts-inhibit)
#   n     a window that locks the pointer: a game for as long as it has the focus
# Answers in /tmp/msc-game-keys/answers.txt (PASS/FAIL lines), Settings' card in keys.png.
#   scripts/probe/game_keys.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/key_probe"
settings="$root/build/tools/settings/stillwater-settings"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-game-keys
k() { "\$MSC_BIN" msg realkey "\$@" >/dev/null; }
sock() { python3 "$root/scripts/probe/sock.py" "\$@"; }
set_input() { sock 0.4 "SET_INPUT \$1 \$2" >/dev/null; }
hint() { "\$MSC_BIN" msg plugin modhint; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
mark() { echo "-- \$1" >>"\$2"; }
since() { awk -v m="-- \$1" 'f; \$0==m {f=1}' "\$2"; }
nudge() { "\$MSC_BIN" msg pointer 5 5; sleep 0.1; "\$MSC_BIN" msg pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
sleep 16
"$probe" 200 >>\$run/plain.log 2>&1 &
sleep 2.5
set_input sticky_keys 1; set_input sticky_ms 10000; set_input shift_caps 1; set_input caps_key 1
sleep 0.5
{
echo "--- base: an ordinary app"
k 42; sleep 0.3; hint | tee \$run/base.txt; k 30; sleep 0.3
check base-held 'grep -q "held 1 " \$run/base.txt && ! grep -q "game (" \$run/base.txt'

echo "--- j. a Steam game"
SteamAppId=4242 PROBE_APP_ID=steamgame "$probe" 9 >>\$run/steam.log 2>&1 &
sleep 2
hint | tee \$run/j.txt
check j-detected 'grep -q "game (Steam) keys-off" \$run/j.txt'
mark j \$run/steam.log; k 29; sleep 0.2; hint | tee \$run/j2.txt; k 30; k 58; sleep 0.3
since j \$run/steam.log
check j-plain-ctrl 'grep -q "held 0 " \$run/j2.txt && [ "\$(since j \$run/steam.log | grep -n "key 29 up" | cut -d: -f1)" -lt "\$(since j \$run/steam.log | grep -n "key 30 down" | cut -d: -f1)" ]'
check j-caps-plain 'since j \$run/steam.log | grep -q "key 58 down"'
sock 0.5 GET_GAME_KEYS | tee \$run/j3.txt
check j-listed 'grep -q "\"app\":\"steamgame\",\"why\":\"Steam\"" \$run/j3.txt'
k 58; sleep 6   # Caps Lock off again; the game exits
hint | tee \$run/j4.txt
k 42; sleep 0.3; hint | tee \$run/j5.txt; k 30; sleep 0.3
check j-back 'grep -q "held 1 " \$run/j5.txt && ! grep -q "game (" \$run/j5.txt'

echo "--- k. Proton's class; gamemoderun"
PROBE_APP_ID=steam_app_570 "$probe" 4 >/dev/null 2>&1 &
sleep 2; hint | tee \$run/k.txt; sleep 3
check k-proton 'grep -q "game (Steam (Proton))" \$run/k.txt'
LD_PRELOAD=libgamemodeauto.so.0 PROBE_APP_ID=gmgame "$probe" 4 >/dev/null 2>&1 &
sleep 2; hint | tee \$run/k2.txt; sleep 3
check k-gamemode 'grep -q "game (GameMode)" \$run/k2.txt'

echo "--- l. the list"
sock 0.5 "SET_GAME_APPS add keyprobe" | tee \$run/l.txt
hint | tee \$run/l2.txt
check l-added 'grep -q "\"apps\":\\[\"keyprobe\"\\]" \$run/l.txt && grep -q "game (on your list)" \$run/l2.txt && grep -qx keyprobe "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/game_apps.conf"'
} >\$run/answers.txt 2>&1
"$settings" --page keys >\$run/settings.log 2>&1 & sp=\$!
sleep 7
shot keys
kill \$sp 2>/dev/null; sleep 1.5
{
sock 0.5 "SET_GAME_APPS remove keyprobe" >/dev/null
hint | tee \$run/l3.txt
check l-removed '! grep -q "game (" \$run/l3.txt'

echo "--- m. holds the keyboard"
PROBE_INHIBIT=1 PROBE_APP_ID=vmprobe "$probe" 5 >>\$run/vm.log 2>&1 &
sleep 2; hint | tee \$run/m.txt
mark m \$run/vm.log; k 42; sleep 0.2; k 30; sleep 0.3
since m \$run/vm.log
check m-inhibit 'grep -q "game (it holds the keyboard)" \$run/m.txt && [ "\$(since m \$run/vm.log | grep -n "key 42 up" | cut -d: -f1)" -lt "\$(since m \$run/vm.log | grep -n "key 30 down" | cut -d: -f1)" ]'
sleep 3

echo "--- n. locks the pointer"
PROBE_LOCK=1 PROBE_APP_ID=lockprobe "$probe" 6 >/dev/null 2>&1 &
sleep 1.5; hint | tee \$run/n0.txt
"\$MSC_BIN" msg pointer 640 400; sleep 0.2; "\$MSC_BIN" msg pointer 650 410; sleep 0.5
hint | tee \$run/n.txt
check n-lock '! grep -q "game (" \$run/n0.txt && grep -q "game (it locked the pointer)" \$run/n.txt'
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-game-keys/shots "$root/scripts/headless-shell.sh" -t 85 -s true -p "$plugin" -n game-keys -C "$seed" -- "mkdir -p /tmp/msc-game-keys/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-game-keys/answers.txt"
grep -E "^(PASS|FAIL)" /tmp/msc-game-keys/answers.txt 2>/dev/null || true
