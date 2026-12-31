#!/bin/bash
# The palette's model and controller in a headless session, fed by the
# stand-in shell (palette_feed.py): the space rules, a tree, menus, the
# calculator, Recent after an activation, a reload keeping the mirror, the
# search's cost.
#   scripts/probe/palette_check.sh [PLUGIN.so]        PASS/FAIL lines; all it said in /tmp/msc-pal/extra.log
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" pal 30 true "$@"
msg() { echo "\$ palette $*"; r="$("$core" msg plugin palette "$@")"; echo "$r"; echo; }  # r: the last answer

python3 "$here/scripts/probe/palette_feed.py" 20 >"$XDG_RUNTIME_DIR/palette-feed.log" 2>&1 &
sleep 1.5
msg status | head -3
msg bench fire
msg bench e
msg open
msg type "stng dark"
has "a prefix goes into its category" 'in › Settings' "$r"; has "and finds there" '0 Dark mode' "$r"
msg key space
has "Space goes into a value" 'in › Settings › Dark mode' "$r"
msg type "of"
msg key enter
has "Enter sets it" 'setval:darkMode:0' "$r"; has "and it is in Recent" '0 Dark mode' "$r"
msg open
msg status | head -8
msg close
msg open
msg type "dwnl rep"
msg key tab
msg key down
msg key down
msg key esc
msg key esc
msg key esc
msg open
msg type "calc 2^10 * 3.75"
has "the calculator" 'Answer: 3840' "$r"
msg key down
has "its other forms" '\* Hex: 0xF00' "$r"
msg key copy
has "copied" 'copied 0xF00' "$r"
msg close
msg open
msg set "this paste"
msg close
msg open
msg key tab
has "Tab on the empty box: the categories" '0 AppLauncher  \(Category\)' "$r"
msg type "sett"
msg key enter
has "one of them, gone into" 'in › Settings' "$r"
msg close
msg open
msg type "scpd hello world"
msg key enter
has "a query row" 'search query%3Asearch%3Ahello%20world' "$r"
apps() { "$core" msg plugin palette native | grep '^plugin.apps'; }
# Without the stand-in's Scratchpad row: that group is the scratchpad package's, so it isn't kept (PaletteModel::stash).
recent() { "$core" msg plugin palette status | sed -n '/^-- Recent/,$p' | grep -v 'the scratchpad' | sed -E 's/^[> ]*[0-9]+ //'; }
msg open; sleep 1; apps0=$(apps); recent0=$(recent); msg close
"$core" msg plugin reload >/dev/null
sleep 1
msg open  # the lists fill in on it, not before
for _ in $(seq 20); do [ "$(apps)" = "$apps0" ] && [ "$(recent)" = "$recent0" ] && break; sleep 0.2; done
same() { if [ -n "$2" ] && [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1:"; diff <(echo "$2") <(echo "$3") || true; fi; }
same "a reload: every app is back" "$apps0" "$(apps)"
same "and Recent is as it was" "$recent0" "$(recent)"
echo "--- the stand-in shell heard:"
cat "$XDG_RUNTIME_DIR/palette-feed.log"
has "the shell heard it" "heard activate provider_6 search" "$(cat "$XDG_RUNTIME_DIR/palette-feed.log")"
echo finished
