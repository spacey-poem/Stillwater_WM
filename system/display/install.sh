#!/usr/bin/bash
#
# The core as the display manager (docs/split-plan.md, section 15): its unit, PAM file, start script and the udev rule for
# the people who sign in there. Installed only, never turned on here:
#   sudo stillwater-system-setup display try     on virtual terminal 8, beside GDM
#   sudo stillwater-system-setup display on      from the next start: GDM or SDDM signs its account in
#   sudo stillwater-system-setup display off     as before
# Needs system/userswitch (passwords, sessions) and ./install.sh (the core). PREFIX, DESTDIR: see system/lib.sh.
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_root "$@"
sw_subst 755 "$here/stillwater-display" "$LIBEXECDIR/stillwater/stillwater-display"
sw_subst 644 "$here/stillwater-display.service" "$UNITDIR/stillwater-display.service"
sw_subst 644 "$here/stillwater-display-back.service" "$UNITDIR/stillwater-display-back.service"
sw_put 644 "$here/stillwater-display.pam" "$SYSTEM_DATA/stillwater-display.pam"
sw_subst 644 "$here/stillwater-display.desktop" "$SYSTEM_DATA/stillwater-display.desktop"
sw_subst 644 "$here/74-stillwater-person.rules" "$UDEVDIR/74-stillwater-person.rules"
sw_done display "$@"
