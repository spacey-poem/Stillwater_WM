#!/usr/bin/env bash
# Autocorrect in a text field, headless, with the real daemon: only what was just typed is corrected (not
# where the cursor goes, a field that gets the focus, a selection, a paste), only in prose, whole words;
# Backspace undoes the last correction and nothing older; Settings' switch turns correcting off and on
# live, with the daemon still closing brackets. Then a language pack that corrects by its own code
# (sdk/examples/corrector-starter): its input chosen live, its compounds, what it makes of the sentence, and
# English again after it; the English pack, all its own, and the built-in in its place when it breaks; the French and the German one. And the person's own words: what was on GTK apps' list is theirs, in a folder of
# English's own; that list counts no more until they share.
#   scripts/probe/autocorrect.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    for b in build/probe/text_input_probe build/tools/autocorrect/myshell-autocorrect; do
        [ -x "$here/$b" ] || { echo "no $b (scripts/probe/build.sh, cmake --build build --target myshell-autocorrect)" >&2; exit 1; }
    done
    for p in build/plugin-pkg/dev.stillwater.lang.{en-us,fr-fr,de-de} sdk/examples/corrector-starter/out/org.example.lang.corrector-starter; do
        [ -d "$here/$p" ] || { echo "no $p (packages/lang-*/build.sh, sdk/examples/corrector-starter/build.sh)" >&2; exit 1; }
    done
fi
. "$here/scripts/probe/in_session.sh" autocorrect 115 true "$@"

probe="$here/build/probe/text_input_probe" run="$XDG_RUNTIME_DIR"
# The English pack as the system's (a copy, to break), and one with a corrector of its own as the person's. What corrects
# until one of them is chosen is the built-in.
en=dev.stillwater.lang.en-us
export STILLWATER_SYSTEM_PLUGINS="$run/system"
fr=dev.stillwater.lang.fr-fr de_full=dev.stillwater.lang.de-de
mkdir -p "$run/system"; cp -r "$here/build/plugin-pkg/"{"$en","$fr","$de_full"} "$run/system/"
export XDG_DATA_HOME="$HOME/.local/share"
de=org.example.lang.corrector-starter
mkdir -p "$XDG_DATA_HOME/stillwater/plugins" "$XDG_CONFIG_HOME/stillwater"
cp -r "$here/sdk/examples/corrector-starter/out/$de" "$XDG_DATA_HOME/stillwater/plugins/"
gtk="$XDG_CONFIG_HOME/enchant/en_US.dic" own="$XDG_DATA_HOME/MyShell/autocorrect/lang"
mkdir -p "$(dirname "$gtk")" "$(dirname "$own")"
echo hte >"$gtk"; printf 'gone\t1\n' >"$(dirname "$own")/removed-words.txt"
"$here/build/tools/autocorrect/myshell-autocorrect" >"$run/daemon.log" 2>&1 &
daemon=$!
sleep 1
line() { grep "^$1: " <<<"$out" || echo "$1: nothing"; }
# is CASE TEXT CURSOR
is() { local got; got="$(line "$1")"; [ "$got" = "$1: [$2] $3" ] && echo "PASS $1" || echo "FAIL $1: $got, not [$2] $3"; }

# said CASE TEXT WHAT: with the cursor at its end (ASCII)
said() { local got; got="$(line "$1")"; [ "$got" = "$1: [$2] ${#2}" ] && echo "PASS $3" || echo "FAIL $3: $got, not [$2]"; }
out="$("$probe" typed middle moved focused selected pasted url digits umlaut 2>&1)"
is typed "the " 4
is middle "I saw the cat" 10
is moved "teh cat sat" 4
is focused "teh cat" 4
is selected "a teh cat" 6
is pasted "I saw teh " 10
is url "teh " 4
is digits "teh " 4
is umlaut "Müller " 8
# (An object for each case: they end with one destroyed.)
for c in replaced replaced-other; do out="$("$probe" $c typed 2>&1)"; is $c "and " 4; is typed "the " 4 | sed "s/typed/and goes on after $c/"; done

# A real Backspace (evdev 14) once the field is ready for it. Only undo reaches it as text: the
# probe has no keyboard of its own, so a Backspace that is the app's changes nothing here.
key() {
    "$probe" "$1" >"$run/$1.log" 2>&1 & local p=$!
    for _ in $(seq 100); do grep -q READY "$run/$1.log" && break; sleep 0.1; done
    "$core" msg realkey 14 >/dev/null
    wait $p
    out="$(cat "$run/$1.log")"
}
key key-undo; is key-undo "teh " 4
# (Another word: one that was undone is left alone from then on.)
key key-clicked; is key-clicked "and cat sat" 6
key key-clicked-at-once; is key-clicked-at-once "and cat sat" 6

"$core" msg plugin autocorrect off >/dev/null; sleep 2.2
kill -0 $daemon && echo "PASS the daemon stays with autocorrect off" || echo "FAIL the daemon ended with autocorrect off"
out="$("$probe" typed bracket 2>&1)"
is typed "teh " 4 | sed 's/typed/off/'
has "brackets close with it off" '^bracket: \[\(\)\]' "$out"
"$core" msg plugin autocorrect on >/dev/null; sleep 2.2
out="$("$probe" typed 2>&1)"
is typed "the " 4 | sed 's/typed/on again/'

# A pack with a corrector of its own, chosen while the daemon runs.
conf="$XDG_CONFIG_HOME/stillwater"
echo "{\"enabled\":{\"$de\":{\"permissions\":[]}}}" >"$conf/plugins.json"
echo "{\"activeInput\":\"$de/de-qwertz\",\"inputs\":[\"default\",\"$de/de-qwertz\"]}" >"$conf/languages.json"
sleep 3
out="$("$probe" compound sentence typed url 2>&1)"
is compound "Die Haustür " 13
is sentence "Ich glaube, dass " 17
is typed "teh " 4 | sed 's/typed/no English in German/'
is url "teh " 4 | sed 's/url/not in an address either/'
echo '{"activeInput":"default","inputs":["default"]}' >"$conf/languages.json"; sleep 3
out="$("$probe" typed compound 2>&1)"
is typed "the " 4 | sed 's/typed/English again/'
is compound "Die Haustur " 12 | sed 's/compound/no German in English/'

# The English pack, then the same one broken: the built-in goes on.
echo "{\"enabled\":{\"$en\":{\"permissions\":[]}}}" >"$conf/plugins.json"
echo "{\"activeInput\":\"$en/us-qwerty\",\"inputs\":[\"default\",\"$en/us-qwerty\"]}" >"$conf/languages.json"; sleep 3.5
has "the English pack runs" "loaded corrector: $en" "$(cat "$run/daemon.log")"
out="$("$probe" typed compound digits umlaut url 2>&1)"
is typed "the " 4 | sed 's/typed/the English pack corrects/'
is compound "Die Haustur " 12 | sed 's/compound/it leaves what it does not know/'
is umlaut "Müller " 8 | sed 's/umlaut/and a name/'
is url "teh " 4 | sed 's/url/and an address/'
echo broken >"$run/system/$en/corrector.wasm"; sleep 3.5
has "it broke" "corrector $en/us-qwerty: failed to load" "$(cat "$run/daemon.log")"
out="$("$probe" typed 2>&1)"
is typed "the " 4 | sed 's/typed/the built-in in its place/'
# The full French and German packs.
echo "{\"enabled\":{\"$fr\":{\"permissions\":[]},\"$de_full\":{\"permissions\":[]}}}" >"$conf/plugins.json"
echo "{\"activeInput\":\"$fr/fr-azerty\"}" >"$conf/languages.json"; sleep 3.5
out="$("$probe" french typed 2>&1)"
said french "et j'ai " "the French pack puts an apostrophe back"
is typed "teh " 4 | sed 's/typed/and leaves English alone/'
echo "{\"activeInput\":\"$de_full/de-qwertz\"}" >"$conf/languages.json"; sleep 3.5
out="$("$probe" compound german typed 2>&1)"
is compound "Die Haustür " 13 | sed 's/compound/the German pack knows compounds/'
said german "das ist gar nicht " "and what is written apart"
echo '{"activeInput":"default","inputs":["default"]}' >"$conf/languages.json"; sleep 2.2

# Their own words.
[ "$(cat "$own/en/words.txt")" = hte ] && [ -s "$own/en/removed-words.txt" ] && [ ! -e "$(dirname "$own")/removed-words.txt" ] &&
    [ "$(stat -c %a "$own/en")" = 700 ] && echo "PASS English's folder has what there was" || echo "FAIL $(ls -la "$own/en")"
[ -d "$own/de" ] && [ ! -e "$own/de/words.txt" ] && echo "PASS German's is its own" || echo "FAIL German's folder"
out="$("$probe" own 2>&1)"; said own "hte " "a word of theirs stays"
echo wsa >>"$gtk"; sleep 5.5
out="$("$probe" gtk 2>&1)"; said gtk "was " "GTK's list doesn't count while private"
: >"$own/en/shared.txt"; sleep 5.5
out="$("$probe" gtk 2>&1)"; said gtk "wsa " "it does once shared"
kill -0 $daemon && echo "PASS the daemon lived through it" || echo "FAIL the daemon ended"
kill $daemon
echo finished
"$core" msg quit
