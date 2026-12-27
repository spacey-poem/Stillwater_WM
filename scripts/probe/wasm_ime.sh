#!/usr/bin/env bash
# A WASM input method (sdk/examples/ime-starter, romaji) typed into, headless, with the real daemon and real keys: composing,
# committing, Backspace to nothing; which keys the app gets; a key held down; another source chosen while composing.
#   scripts/probe/wasm_ime.sh [PLUGIN.so]        AC=<myshell-autocorrect>: another build's
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
id=org.example.lang.ime-starter
if [ -z "${MSC_BIN:-}" ]; then
    export AC="$(realpath "${AC:-$here/build/tools/autocorrect/myshell-autocorrect}")"
    for f in "$here/build/probe/text_input_probe" "$AC" "$here/sdk/examples/ime-starter/out/$id/ime.wasm"; do
        [ -e "$f" ] || { echo "no $f (scripts/probe/build.sh, cmake --build build --target myshell-autocorrect, sdk/examples/ime-starter/build.sh)" >&2; exit 1; }
    done
    export MYSHELL_CORE_INPUT_ALLOW="$AC"
fi
. "$here/scripts/probe/in_session.sh" "${NAME:-wasm-ime}" 60 true "$@"

run="$XDG_RUNTIME_DIR" conf="$XDG_CONFIG_HOME/stillwater"
export XDG_DATA_HOME="$HOME/.local/share"
mkdir -p "$XDG_DATA_HOME/stillwater/plugins" "$conf"
cp -r "$here/sdk/examples/ime-starter/out/$id" "$XDG_DATA_HOME/stillwater/plugins/"
echo "{\"enabled\":{\"$id\":{\"permissions\":[]}}}" >"$conf/plugins.json"
echo "{\"activeInput\":\"$id/starter-romaji\"}" >"$conf/languages.json"
"$AC" >"$run/daemon.log" 2>&1 & daemon=$!
sleep 1.5
K=37 A=30 BACK=14 SPACE=57 SHIFT=42
tap() { local k; for k in "$@"; do "$core" msg realkey "$k" >/dev/null; sleep 0.1; done; }
down() { "$core" msg realkey "$1" press >/dev/null; }
up() { "$core" msg realkey "$1" release >/dev/null; }
# in_field MS COMMANDS: what the app saw is in $out
in_field() {
    "$here/build/probe/text_input_probe" keys "$1" >"$run/app.log" 2>&1 & local p=$!
    for _ in $(seq 60); do grep -q READY "$run/app.log" && break; sleep 0.1; done
    eval "$2"; wait $p; out="$(cat "$run/app.log")"
}
long() { grep -oE "^preedit \[$1+\]" <<<"$out" | awk '{ n = length($2) - 2; if (n > m) m = n } END { print m + 0 }'; }

in_field 1200 'tap $K $A $SPACE'
has "composed" '^preedit \[か\]' "$out"
has "and committed" '^keys: \[か\]' "$out"
hasnt "the app hears nothing of the keys taken" '^app key' "$out"
in_field 1000 'tap $K $BACK'
has "Backspace on the last letter: nothing is composed" '^at last \[\]' "$out"
hasnt "and the app keeps its own text's" '^app key' "$out"
in_field 1000 'tap $BACK'
has "with nothing composed Backspace is the app's" '^app key 14 down' "$out"
has "and its release" '^app key 14 up' "$out"
in_field 2000 'down $K; sleep 1.5; up $K; sleep 0.1; grep -c ^preedit "$run/app.log" >"$run/n"; sleep 0.3; grep -c ^preedit "$run/app.log" >>"$run/n"'
n="$(long k)"; echo "INFO held 1.5 s: $n letters"
[ "$n" -ge 5 ] && echo "PASS a key held down repeats" || echo "FAIL a key held down repeats: $n"
[ "$(sort -u "$run/n" | wc -l)" = 1 ] && echo "PASS until it is let go" || echo "FAIL it repeats on: $(tr '\n' ' ' <"$run/n")"
in_field 2600 'tap $K $K $K; down $BACK; sleep 1.7; up $BACK'
has "Backspace held: the composition goes" '^at last \[\]' "$out"
[ "$(grep -c '^app key 14 down' <<<"$out")" = 1 ] && [ "$(grep -c '^app key 14 up' <<<"$out")" = 1 ] &&
    echo "PASS then it is the app's, once down and once up" || echo "FAIL then it is the app's: $(tr '\n' '|' <<<"$out")"
in_field 2000 'down $K; sleep 0.2; tap $SHIFT; sleep 1.1; up $K'
n="$(long k)"; [ "$n" -ge 3 ] && echo "PASS Shift doesn't end a repeat" || echo "FAIL Shift ends a repeat: $n"
in_field 1200 'down $K; sleep 0.1; tap $A; sleep 0.9; up $K'
has "another letter does" '^at last \[か\]' "$out"
in_field 3500 'tap $K; echo "{\"activeInput\":\"default\"}" >"$conf/languages.json"'
has "another source: the composition goes" '^at last \[\]' "$out"
kill -0 $daemon && echo "PASS the daemon lived through it" || echo "FAIL the daemon ended"
kill $daemon
echo finished
