#!/usr/bin/bash
#
# Memory settings for 8 GB machines (this machine's tuning; not part of a release).
#
# - uresourced protects 768M for the active user's session.slice, where the compositor and
#   shell run, instead of 250M. uresourced reads only /etc/uresourced.conf, so that file is
#   replaced (the original kept as /etc/uresourced.conf.orig).
# - The MGLRU thrash guard (min_ttl_ms 1000): OOM-kill an app rather than freeze the machine.
# - zram compresses with zstd (from the next boot, a zram-generator drop-in), and the swap
#   tunables suit zram (99-myshell-memory.conf).
#
# systemd-oomd stays off: it kills whole cgroups, and it only honours "omit" on root-owned ones,
# so it could take the session's scope (the compositor and shell) down with it.
#
# PREFIX, DESTDIR: system/lib.sh. To remove: stillwater-system-setup remove memory; reboot.
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_root "$@"
sw_put 644 "$here/uresourced.conf" "$SYSTEM_DATA/uresourced.conf"
sw_put 644 "$here/99-myshell-memory.conf" "$SYSCTLDIR/99-myshell-memory.conf"
sw_put 644 "$here/myshell-lru-gen.conf" "$TMPFILESDIR/myshell-lru-gen.conf"
sw_put 644 "$here/zram-generator.conf" "$ZRAMDIR/99-myshell.conf"
sw_done memory
