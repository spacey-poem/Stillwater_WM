#!/usr/bin/env bash
# The game workspace, headless (plugin roles/game_workspace.cpp, policy/game_keys.cpp
# gamePlaceReason, the core's ms_key_modes.game). key_probe clients stand in for apps and games
# (SteamAppId in the environment: Steam's games); keys go the whole way (`msg realkey`).
#   a  an ordinary app: on the strip
#   b  a Steam game: on the game workspace (fixed 11, the last), the view with it
#   c  game mode: Super+Q reaches the game (no close), Super+` goes home, Super+- back, Super+1
#      shows workspace 1 (empty: summoned)
#   d  a second game: it takes the workspace, the first goes out to the strip
#   e  no games: the Steam client (even with SteamAppId), a Game;PackageManager launcher, a
#      browser with a game's environment (its desktop entry isn't a Game)
#   f  a Game desktop entry alone: a game
#   g  an ordinary app opened while on the game workspace: outside it
#   h  game_workspace=0 (SET_INPUT): a game opens as any app; no game mode (Super+Q isn't the game's)
#   i  a fixed-size game, floated by the core: on the game workspace too
#   j  a game quits while in view: its workspace goes, the view back on the strip
# Answers in /tmp/msc-game-ws/answers.txt (PASS/FAIL lines).
#   scripts/probe/game_workspace.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/key_probe"
hosted="$root/build/probe/hosted_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-game-ws
apps=\$HOME/.local/share/applications
mkdir -p "\$apps"
entry() { printf '[Desktop Entry]\nType=Application\nName=%s\nExec=true\nCategories=%s\n' "\$1" "\$2" >"\$apps/\$1.desktop"; }
entry fakelauncher 'Game;PackageManager;'
entry mygame 'Game;ActionGame;'
entry browserx 'Network;WebBrowser;'
sock() { python3 "$root/scripts/probe/sock.py" "\$@"; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
k() { "\$MSC_BIN" msg realkey "\$@" >/dev/null; }
super() { k 125 press; sleep 0.05; k "\$1"; sleep 0.05; k 125 release; sleep 0.6; }
# "active <index>" then "ws <index>:<fixed>:<app ids>" per workspace.
layout() {
    python3 - <<'PY'
import json, os, socket, time
s = socket.socket(socket.AF_UNIX)
s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test 1\nGET_WINDOWS\n")
s.settimeout(0.3); buf = b""; end = time.time() + 1.0
while time.time() < end:
    try: buf += s.recv(1 << 20)
    except socket.timeout: pass
for line in buf.decode(errors="replace").splitlines():
    if line.startswith("{"):
        j = json.loads(line)
        print("active", j.get("active"))
        for w in j["workspaces"]:
            print("ws %s:%s:%s" % (w.get("id"), w.get("fixed", 0), ",".join(x.get("app_id", "") for x in w["windows"])))
        break
PY
}
ongame() { grep -E "^ws [0-9]+:11:" "\$1" | cut -d: -f3; }
gameidx() { grep -E "^ws [0-9]+:11:" "\$1" | sed 's/^ws \([0-9]*\):.*/\1/'; }
active() { sed -n 's/^active //p' "\$1"; }
sleep 16
{
echo "--- a. an ordinary app"
PROBE_APP_ID=work "$probe" 200 >>\$run/work.log 2>&1 &
sleep 2.5
layout | tee \$run/a.txt
check a-strip 'grep -qE "^ws [0-9]+:0:work" \$run/a.txt && [ -z "\$(ongame \$run/a.txt)" ]'

echo "--- b. a Steam game"
SteamAppId=4242 PROBE_APP_ID=gameA "$probe" 200 >>\$run/gameA.log 2>&1 &
sleep 3
layout | tee \$run/b.txt
check b-on-game 'ongame \$run/b.txt | grep -qx gameA'
check b-last 'grep "^ws " \$run/b.txt | tail -1 | grep -q ":11:"'
check b-view '[ "\$(active \$run/b.txt)" = "\$(gameidx \$run/b.txt)" ]'

echo "--- c. game mode"
echo "-- c" >>\$run/gameA.log
super 16   # Super+Q: the game's
sleep 0.5
layout | tee \$run/c1.txt
check c-superq-to-game 'awk "f; /^-- c/ {f=1}" \$run/gameA.log | grep -q "key 16 down" && ongame \$run/c1.txt | grep -qx gameA'
super 41   # Super+\`: out of the game, to the last used app's (showHome)
layout | tee \$run/c2.txt
check c-home '[ "\$(active \$run/c2.txt)" = 1 ]'
super 12   # Super+-: the game again
layout | tee \$run/c3.txt
check c-game-again '[ "\$(active \$run/c3.txt)" = "\$(gameidx \$run/c3.txt)" ]'
super 2    # Super+1
layout | tee \$run/c4.txt
check c-super1 'grep -qE "^ws \$(active \$run/c4.txt):1:" \$run/c4.txt'
super 12
"\$MSC_BIN" msg plugin modhint | tee \$run/c5.txt

echo "--- d. a second game"
SteamAppId=777 PROBE_APP_ID=gameB "$probe" 200 >>\$run/gameB.log 2>&1 &
sleep 3
layout | tee \$run/d.txt
check d-newest 'ongame \$run/d.txt | grep -qx gameB'
check d-first-out 'grep -E "^ws [0-9]+:0:" \$run/d.txt | grep -q gameA'

echo "--- e. no games"
super 41
SteamAppId=4242 PROBE_APP_ID=steam "$probe" 200 >>\$run/steam.log 2>&1 &
sleep 2.5
PROBE_APP_ID=fakelauncher "$probe" 200 >>\$run/fl.log 2>&1 &
sleep 2.5
SteamAppId=4242 PROBE_APP_ID=browserx "$probe" 200 >>\$run/bx.log 2>&1 &
sleep 2.5
layout | tee \$run/e.txt
check e-steam-client '! ongame \$run/e.txt | grep -q steam'
check e-launcher '! ongame \$run/e.txt | grep -q fakelauncher'
check e-browser '! ongame \$run/e.txt | grep -q browserx'
check e-game-kept 'ongame \$run/e.txt | grep -qx gameB'

echo "--- f. a Game desktop entry"
PROBE_APP_ID=mygame "$probe" 200 >>\$run/mygame.log 2>&1 &
sleep 3
layout | tee \$run/f.txt
check f-entry-game 'ongame \$run/f.txt | grep -qx mygame'

echo "--- g. an ordinary app while on the game workspace"
super 12
PROBE_APP_ID=work2 "$probe" 200 >>\$run/work2.log 2>&1 &
sleep 3
layout | tee \$run/g.txt
check g-outside '! ongame \$run/g.txt | grep -q work2 && grep -qE "^ws [0-9]+:0:.*work2" \$run/g.txt'

echo "--- h. the setting off"
sock 0.5 "SET_INPUT game_workspace 0" >/dev/null
super 41
SteamAppId=99 PROBE_APP_ID=gameC "$probe" 200 >>\$run/gameC.log 2>&1 &
sleep 3
layout | tee \$run/h.txt
check h-normal '! ongame \$run/h.txt | grep -q gameC'
super 16   # Super+Q: no game mode now, so the plugin's (a close; the probe ignores it), not the window's
sleep 1
check h-no-game-mode '! awk "f; /^-- h/ {f=1}" \$run/gameC.log | grep -q "key 16 down"'
sock 0.5 "SET_INPUT game_workspace 1" >/dev/null

echo "--- i. a fixed-size game (the core floats it): the game workspace all the same"
super 41
SteamAppId=31 "$hosted" 60 fixedgame@0.2:fixed >>\$run/fixed.log 2>&1 &
fixedpid=\$!
sleep 3
layout | tee \$run/i.txt
check i-floating-game 'ongame \$run/i.txt | grep -qx fixedgame'

echo "--- j. the game quits: the workspace goes, the view back on the strip"
kill \$fixedpid; super 12
sleep 0.5
SteamAppId=55 PROBE_APP_ID=shortgame "$probe" 3 >>\$run/short.log 2>&1 &
sleep 2
layout | tee \$run/j1.txt
sleep 4
layout | tee \$run/j2.txt
check j-shown 'ongame \$run/j1.txt | grep -qx shortgame'
check j-gone '[ -z "\$(gameidx \$run/j2.txt)" ] && grep -qE "^ws \$(active \$run/j2.txt):" \$run/j2.txt && [ "\$(active \$run/j2.txt)" != 0 ]'
} >\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"
"$root/scripts/headless-shell.sh" -s true -t 120 -p "$plugin" -n game-ws -C "$seed" -- "bash $seed/drive.sh" >/dev/null 2>&1 || true
cat /tmp/msc-game-ws/answers.txt
