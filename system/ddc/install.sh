#!/usr/bin/bash
#
# DDC/CI for the session: external monitors' brightness over their video cable (the plugin's
# display/ddc.cpp, no ddcutil). Two files: i2c-dev loaded at boot (modules-load.d), and a udev
# rule that gives the person on screen the display adapters' I2C buses (uaccess), never the SMBus.
# Part of a release. PREFIX, DESTDIR: system/lib.sh.
# To remove: stillwater-system-setup remove ddc
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_root "$@"
sw_put 644 "$here/60-stillwater-ddc.rules" "$UDEVDIR/60-stillwater-ddc.rules"
sw_put 644 "$here/stillwater-ddc.conf" "$MODULESLOADDIR/stillwater-ddc.conf"
sw_done ddc
