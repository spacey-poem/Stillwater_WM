#!/usr/bin/bash
#
# Who may make up a keyboard, or read one behind the session: /dev/uhid is root's only, and a rule
# that keeps every keyboard's keys from other programs, there to be turned on
# (stillwater-system-setup keyboards on). Part of a release. PREFIX, DESTDIR: system/lib.sh.
# To remove: stillwater-system-setup remove input
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_root "$@"
sw_put 644 "$here/72-stillwater-input.rules" "$UDEVDIR/72-stillwater-input.rules"
sw_put 644 "$here/72-stillwater-keyboards.rules" "$SYSTEM_DATA/72-stillwater-keyboards.rules"
sw_done input
