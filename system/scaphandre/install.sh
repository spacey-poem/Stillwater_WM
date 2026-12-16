#!/usr/bin/bash
# scaphandre's power readings (Settings > Battery's per-app energy): its unit. scaphandre itself
# comes from its own package or cargo install --root /usr/local; the unit stays off without it.
# PREFIX, DESTDIR: system/lib.sh. To remove: stillwater-system-setup remove scaphandre
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_root "$@"
sw_put 644 "$here/scaphandre.service" "$UNITDIR/scaphandre.service"
sw_done scaphandre
