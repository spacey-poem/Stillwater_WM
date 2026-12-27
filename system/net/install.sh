#!/usr/bin/bash
# Stillwater's own network (docs/network.md): the broker its parts and plugins reach the internet through, and the dialer
# that connects for it. ./install.sh runs it whenever something of it changed (system/services-current.sh).
# PREFIX, DESTDIR: system/lib.sh. To remove: stillwater-system-setup remove net
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_build stillwater-netd stillwater-net-dialer
sw_root "$@"
sw_put 755 "$SYSTEM_BUILD/stillwater-netd" "$LIBEXECDIR/stillwater/stillwater-netd"
sw_put 755 "$SYSTEM_BUILD/stillwater-net-dialer" "$LIBEXECDIR/stillwater/stillwater-net-dialer"
# sw0 (off until `stillwater-system-setup sw0 on`)
sw_put 755 "$here/adapter.sh" "$LIBEXECDIR/stillwater/stillwater-net-adapter"
sw_put 644 "$here/stillwater-net.sysusers" "$SYSUSERSDIR/stillwater-net.conf"
for u in stillwater-net.socket stillwater-net.service stillwater-net-dialer.socket stillwater-net-dialer.service \
    stillwater-net-adapter.service stillwater-net-sw0-dialer.socket stillwater-net-sw0-dialer.service; do
    sw_subst 644 "$here/$u" "$UNITDIR/$u"
done
sw_put 644 "$REPO/docs/network.md" "$DATADIR/doc/stillwater-core/network.md"
sw_done net
