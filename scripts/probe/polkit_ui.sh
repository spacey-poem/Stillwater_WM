#!/bin/bash
# The polkit prompt in a headless session (no polkitd: `msg plugin polkit test` puts a request
# up), typed into through the plugin's key hook; screenshots polkit-<n>.png in the run's folder.
#   [MYSHELL_CORE_HEADLESS_SHOTS=DIR] scripts/probe/polkit_ui.sh [PLUGIN.so]        PASS/FAIL lines
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" polkit 28 true "$@"
run="$XDG_RUNTIME_DIR"
n=0
# The core's own pictures (run with MYSHELL_CORE_HEADLESS_SHOTS=DIR: `touch DIR/shot` saves each output),
# else grim, which gets a plain box where the card is (cards are out of captures).
shot() {
    sleep "${1:-0.6}"; n=$((n + 1))
    if [[ -n ${MYSHELL_CORE_HEADLESS_SHOTS:-} ]]; then
        touch "$MYSHELL_CORE_HEADLESS_SHOTS/shot"; sleep 0.4
        for f in "$MYSHELL_CORE_HEADLESS_SHOTS"/*.png; do [[ -f $f ]] && mv "$f" "$run/polkit-$n.png"; done
    elif command -v grim >/dev/null; then grim "$run/polkit-$n.png" 2>/dev/null
    fi
    echo "shot $n: $2"
}
key() { "$core" msg key "$@" >/dev/null; }
tap() { key "$1" "${2:-0}"; key "$1" "${2:-0}" release; }
typ() { local s="$1" i c; for ((i = 0; i < ${#s}; i++)); do c="${s:i:1}"; tap "$(printf '0x%x' "'$c")"; done; }
python3 "$here/scripts/probe/palette_feed.py" 30 --caps >"$run/polkit-feed.log" 2>&1 &
"$core" msg plugin skiabar on
sleep 3
"$core" msg plugin polkit
has "the prompt comes up" "test prompt up" "$("$core" msg plugin polkit test)"
shot 1.2 "the prompt"
typ "hunter2"; shot 0.5 "typed (dots)"
has "a wrong password" "up, wrong password" "$("$core" msg plugin polkit wrong)"
shot 0.15 "wrong password: shaking"
shot 0.6 "wrong password: at rest, error under the field"
tap 0xff1b; sleep 0.3
has "waiting on the reader" "waiting on the reader" "$("$core" msg plugin polkit finger)"
shot 0.8 "pam_fprintd: waiting on the reader (fingerprint in the field's place)"
has "a finger missed" "a finger missed" "$("$core" msg plugin polkit finger miss)"
shot 0.15 "a finger missed: shaking"
shot 0.6 "a finger missed: at rest, the error under the reader row"
tap 0xff1b; sleep 0.3
has "still open" "prompt open" "$("$core" msg plugin polkit)"
has "closed" "^closed" "$("$core" msg plugin polkit close)"
shot 0.6 "closed"
has "and it stays so" "prompt closed" "$("$core" msg plugin polkit)"
echo finished
