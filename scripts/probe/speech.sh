#!/usr/bin/env bash
# Reading out and dictation (docs/speech.md), headless, each part in a session of its own:
#   read     a window read aloud: its words in order, the pill, stopped, the lock, one hidden from captures, a reload, no speech service
#   reader   the screen reader in a real Chrome: Super+Alt+S, what has the focus, a box ticked, a password never, another program's never
#   shell    the command palette and Alt+Tab said by the screen reader, a real Chrome behind them silent meanwhile
#   dictate  a stand-in microphone and engine: words into the window it was begun in while another has the keyboard, ended, the lock, faults
#   cards    a password asked for (polkit), wrong, a finger; a program's card that looks like it; the power menu
#   lock     the lock: what it is, typing never said nor in what is told, wrong, Caps Lock, the power menu, Super+Alt+S there, a reload, unlocked
#   real     the machine's own Speech Dispatcher, if it is here: it says it was heard to the end (no sound is needed)
# The speech service of the other parts is a stand-in that writes down what it is told (speech_service.py). About a minute.
#   [SPLIT=1] [ONLY="read dictate"] [JOBS=2] scripts/probe/speech.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    for b in tools/speech/stillwater-reader tools/speech/stillwater-dictate probe/key_probe; do
        [ -x "$here/build/$b" ] || { echo "no build/$b (cmake --build build, scripts/probe/build.sh)" >&2; exit 1; }
    done
    parts=${ONLY:-read reader shell cards lock dictate real}
    for s in $parts; do
        while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-2}" ]; do wait -n || true; done
        # (`real`: with no sound here, into libao's null output)
        run=$(mktemp -d "${TMPDIR:-/tmp}/speech-XXXX")
        said="unix_socket:$run/said.sock"; [ "$s" = real ] && said=
        env SPEECH_PART=$s SPEECH_RUN=$run ${said:+SPEECHD_ADDRESS=$said} STILLWATER_SPEECH_DIR="$here/build/tools/speech" STILLWATER_DICTATE_MIC="python3 $run/mic.py" \
            MYSHELL_LOCK_BIN="$here/build/tools/lock/stillwater-lock" STILLWATER_LOCK_VIEW="$here/target/release/stillwater-lock-view" \
            STILLWATER_LOCK_THEMES="$here/crates/lock-view/themes" STILLWATER_LOCK_TEST_PASSWORD=right \
            "$here/scripts/headless-shell.sh" -s true -n "speech-$s" -t 90 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for s in $parts; do
        out="/tmp/msc-speech-$s/extra.log"
        sed -nE "s/^(PASS|FAIL|SKIP) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
python3 -u "$here/scripts/probe/speech.py" "$here" "$SPEECH_RUN" "$MSC_BIN" "$SPEECH_PART"
rm -rf "$SPEECH_RUN"
"$MSC_BIN" msg quit
