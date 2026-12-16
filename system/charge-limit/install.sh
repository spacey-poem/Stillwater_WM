#!/usr/bin/bash
#
# The battery charge limit: keeps the battery between LOWER and UPPER (75–80 % by default,
# /etc/myshell/charge-limit.conf) with `ectool chargecontrol idle|normal`, for an EC too old for
# the sustainer (`chargecontrol normal 70 80` → "Old EC doesn't support sustainer"). The shell's
# Battery card has a toggle that lets it charge to 100 % once.
#
# A Chromebook's EC only: skipped where ectool can't set the charge mode. Not part of a release.
# PREFIX, DESTDIR: system/lib.sh.
# To remove: stillwater-system-setup remove charge-limit   (puts the EC back to normal charging)
# Full once: touch /run/myshell-charge-limit/request/full-once  (or the Battery card's toggle)
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
if sw_live && ! out=$(ectool chargecontrol normal 2>&1); then
    echo "charge-limit: skipped (ectool chargecontrol normal: ${out:-no ectool})" >&2
    exit 0
fi
sw_root "$@"
sw_put 755 "$here/myshell-charge-limit" "$LIBEXECDIR/myshell/myshell-charge-limit"
sw_subst 755 "$here/sleep-hook" "$SLEEPDIR/myshell-charge-limit"
sw_put 644 "$here/99-myshell-charge-limit.rules" "$UDEVDIR/99-myshell-charge-limit.rules"
sw_put 644 "$here/myshell-charge-limit.tmpfiles" "$TMPFILESDIR/myshell-charge-limit.conf"
for u in service timer path; do
    sw_subst 644 "$here/myshell-charge-limit.$u" "$UNITDIR/myshell-charge-limit.$u"
done
sw_put 644 "$here/charge-limit.conf" "$SYSTEM_DATA/charge-limit.conf"
sw_done charge-limit
