#!/usr/bin/bash
# The eBPF network monitor (per-app traffic for Settings > Wi-Fi and the energy log) and the
# fanotify writer pids: $PREFIX/libexec/stillwater/stillwater-netmon as stillwater-netmon.service.
# Needs libbpf to build. PREFIX, DESTDIR: system/lib.sh. To remove: stillwater-system-setup remove netmon
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_build stillwater-netmon 2>/dev/null || { echo "netmon: not built (needs libbpf: libbpf-devel / libbpf-dev): skipped" >&2; exit 0; }
sw_root "$@"
sw_put 755 "$SYSTEM_BUILD/stillwater-netmon" "$LIBEXECDIR/stillwater/stillwater-netmon"
sw_subst 644 "$here/stillwater-netmon.service" "$UNITDIR/stillwater-netmon.service"
sw_done netmon
