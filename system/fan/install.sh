#!/usr/bin/bash
#
# The fan control daemon: a root service that wraps ectool and exposes org.myshell.FanControl on
# the system bus to members of `wheel` (Settings > Cooling).
#
# A Chromebook's EC only: skipped where ectool can't reach it. Not part of a release.
# PREFIX, DESTDIR: system/lib.sh.
# To remove: stillwater-system-setup remove fan   (restores auto fan, PL1 and thermald)
#   rm -r /var/lib/myshell-fan    # the sample log
# Learn:  busctl call org.myshell.FanControl /org/myshell/FanControl org.myshell.FanControl StartLearning d 4
# Model:  system/fan/fanlearn.py   (as your user)
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
if sw_live && ! out=$(ectool pwmgetnumfans 2>&1); then
    echo "fan: skipped (ectool can't reach the EC: ${out:-no ectool})" >&2
    exit 0
fi
sw_root "$@"
sw_put 755 "$here/myshell-fand" "$LIBEXECDIR/myshell/myshell-fand"
sw_put 644 "$here/fansampler.py" "$LIBEXECDIR/myshell/fansampler.py"
sw_put 644 "$here/org.myshell.FanControl.conf" "$DBUSDIR/org.myshell.FanControl.conf"
sw_subst 644 "$here/myshell-fan.service" "$UNITDIR/myshell-fan.service"
sw_done fan
