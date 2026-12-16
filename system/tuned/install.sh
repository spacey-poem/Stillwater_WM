#!/usr/bin/bash
#
# Hand CPU/power tuning from auto-cpufreq to tuned + tuned-ppd, so the shell can switch profiles
# over net.hadess.PowerProfiles without root (this machine's tuning; not part of a release).
# tuned-ppd reads only /etc/tuned/ppd.conf, so that file is replaced (the original kept as
# /etc/tuned/ppd.conf.orig); the two profiles are our own, in /etc/tuned/profiles.
#
# auto-cpufreq is disabled rather than uninstalled; to go back:
#   stillwater-system-setup remove tuned
#   systemctl disable --now tuned-ppd tuned && systemctl mask tuned
#   systemctl enable --now auto-cpufreq
# PREFIX, DESTDIR: system/lib.sh.
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_root "$@"
for p in "$here"/profiles/*/; do
    sw_put 644 "$p/tuned.conf" "$SYSTEM_DATA/tuned/profiles/$(basename "$p")/tuned.conf"
done
sw_put 644 "$here/ppd.conf" "$SYSTEM_DATA/tuned/ppd.conf"
sw_put 644 "$here/99-myshell-ac-refresh.rules" "$UDEVDIR/99-myshell-ac-refresh.rules"
sw_done tuned
