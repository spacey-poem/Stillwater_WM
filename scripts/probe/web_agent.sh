#!/usr/bin/env bash
# The web agent (docs/web-agent.md), headless: a script in the model's place, a real Chrome in its sandbox, pages of a web server on this
# machine (web_agent_pages.py; nothing goes to the internet). The parts run in sessions of their own:
#   ask     another program can't ask; the card; Enter says no; one at a time
#   search  a query typed, a result chosen, scrolled to the answer and back; text only: no pictures; the window stays
#   far     words found however far down or up, every line on the way read once; a chat left scrolled up; text alone until a picture is asked for
#   touch   pointing and what it changes, clicks, "Buy now" asks the person, old names, pictures, a part read again
#   guard   "Hide from screen capture", a button that turned into another, passwords, somebody else's window, Stop
#   apart   the person types, drags and goes elsewhere while it works; two windows of one Chrome
#   ends    a plugin reload, the browser closed
#   palette "agent", Google Chrome, a task, Enter: in the person's own Chrome (a profile of the run's), a server here as the model
#   room    its workspace: nothing else gets there, its window stays, back in its tile at the end
#   more    other windows and apps: the list, a card each, one at a time, closing, a browser, the sandbox has none of it
#   page    the page in front in the person's own browser: that alone, tabs its clicks opened, a private window
#   front   the same from the palette, and from another app; a reload
#   own     --app by hand: the card, one window of several, Enter asks, the person clicks in it, the pill's Stop
#   menu    a real app (GNOME Text Editor; skipped where it isn't): icons without words, a menu that reaches out of the window, pictures,
#           "Read Its Shortcuts…" from the palette
#   talk    a question answered by a click, by typing, by the arrow keys, closed; its window handed to the person; Stop
#   reply   from the palette: a question, then the pill's Reply to what came of it, and a second round
#   voice   stand-ins for the voice, the microphone and the engine: a question read out, the answer spoken and sent
#   closed  the same, its window closed by the person; an app that isn't a browser
# Answers in /tmp/msc-web-agent-<part>/answers.txt (PASS/FAIL), pictures beside them.
#   [SPLIT=1] [ONLY="search guard"] [JOBS=2] scripts/probe/web_agent.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
agent="${AGENT:-$root/build/tools/web-agent/stillwater-web-agent}"
for b in "$agent" "$root/build/probe/key_probe"; do [ -x "$b" ] || { echo "no $b (cmake --build build, scripts/probe/build.sh)" >&2; exit 1; }; done
for b in bwrap tesseract; do command -v $b >/dev/null || { echo "no $b here" >&2; exit 1; }; done
part() {
    local name="$1" port="$2" run="/tmp/msc-web-agent-$1" seed
    seed="$(mktemp -d)"
    cat >"$seed/drive.sh" <<EOS
#!/bin/bash
mkdir -p $run/shots $run/bin
printf '#!/bin/sh\\nshift 5; echo "\$1|\$2" >>$run/told\\n' >$run/bin/notify-send; chmod +x $run/bin/notify-send
: >$run/web.log
python3 "$root/scripts/probe/web_agent_pages.py" $port $run/web.log >$run/web.err 2>&1 &
web=\$!
sleep 8
KEY_PROBE="$root/build/probe/key_probe" python3 -u "$root/scripts/probe/web_agent.py" $run "\$MSC_BIN" "$agent" $port "$name" >$run/answers.txt 2>&1
kill \$web; "\$MSC_BIN" msg quit
EOS
    [ "$name" != room ] || export MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1920x1080}"  # two tiles side by side
    local speech=()
    [ "$name" != voice ] || speech=(SPEECHD_ADDRESS="unix_socket:$run/said.sock" STILLWATER_SPEECH_DIR="$root/build/tools/speech" STILLWATER_DICTATE_MIC="python3 $run/mic.py")
    env "${speech[@]}" PATH="$run/bin:$PATH" MYSHELL_WEB_AGENT_EXE="$agent" STILLWATER_WEB_AGENT_TEST_LOCAL=1 MYSHELL_CORE_HEADLESS_SHOTS=$run/shots \
        "$root/scripts/headless-shell.sh" -t "${SECONDS_RUN:-170}" -s true -p "$plugin" -n "web-agent-$name" -C "$seed" -- "bash $run/config/drive.sh" >"/tmp/web-agent-$name.out" 2>&1 || true
    rm -rf "$seed"
}
port=18231
for name in ${ONLY:-ask search far touch guard apart ends palette own closed room more page front menu talk reply voice}; do
    while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-2}" ]; do wait -n || true; done
    part "$name" $port &
    port=$((port + 1))
done
wait
bad=0
for name in ${ONLY:-ask search far touch guard apart ends palette own closed room more page front menu talk reply voice}; do
    cat "/tmp/msc-web-agent-$name/answers.txt" || bad=1
    grep -q '^done' "/tmp/msc-web-agent-$name/answers.txt" || { echo "FAIL $name didn't finish"; bad=1; }
    ! grep -q '^FAIL' "/tmp/msc-web-agent-$name/answers.txt" || bad=1
done
exit $bad
