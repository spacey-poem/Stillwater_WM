#!/bin/bash
# The palette's model and controller in a headless session, fed by the
# stand-in shell (palette_feed.py): the space rules, a tree, menus, the
# calculator, Recent after an activation, a reload keeping the mirror, the
# search's cost.
#   scripts/headless-shell.sh -s true -n pal -t 30 -- "$PWD/scripts/probe/palette_check.sh"
here="$(cd "$(dirname "$0")/../.." && pwd)"
core="$here/target/release/myshell-core"
msg() { echo "\$ palette $*"; "$core" msg plugin palette "$@"; echo; }

python3 "$here/scripts/probe/palette_feed.py" 20 >"$XDG_RUNTIME_DIR/palette-feed.log" 2>&1 &
sleep 1.5
msg status | head -3
msg bench fire
msg bench e
msg open
msg type "stng dark"
msg key space
msg type "of"
msg key enter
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
msg key down
msg key copy
msg close
msg open
msg set "this paste"
msg close
msg open
msg key tab
msg type "sett"
msg key enter
msg close
msg open
msg type "scpd hello world"
msg key enter
"$core" msg plugin reload >/dev/null
sleep 1
echo "after a reload:"
msg status | head -3
sleep 1
echo "--- the stand-in shell heard:"
cat "$XDG_RUNTIME_DIR/palette-feed.log"
