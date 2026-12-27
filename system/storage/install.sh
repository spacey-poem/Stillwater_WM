#!/usr/bin/bash
#
# The apps' encrypted storage (docs/storage.md): stillwater-storaged (socket-activated), its
# terminal tool and the PAM module that unlocks it when you sign in with your password.
#
#   system/storage/install.sh            the daemon, the module, and the unlock at sign-in: a
#                                        pam-auth-update profile (Debian, Ubuntu), a custom authselect
#                                        profile (Fedora), else the lines to add by hand. Optional
#                                        lines: never in the way. Not after `stillwater-system-setup pam off`.
# ./install.sh runs it whenever something of it changed (system/services-current.sh).
#
# Needs cryptsetup, losetup, mkfs.ext4 and libargon2 at run time. PREFIX, DESTDIR: system/lib.sh.
# To remove: stillwater-system-setup remove storage
#   (rm -r /var/lib/stillwater-storage deletes the images and keys: everything in app storage)
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_build stillwater-storaged stillwater-storage-pass stillwater-storage pam_stillwater_storage storage_keystore_test
if [[ $EUID -ne 0 ]]; then "$SYSTEM_BUILD/storage_keystore_test"; fi
sw_root "$@"

sw_put 755 "$SYSTEM_BUILD/stillwater-storaged" "$LIBEXECDIR/stillwater/stillwater-storaged"
# Set-group-ID once it is in place (activate_storage in setup.sh): nothing staged carries the bit.
sw_put 755 "$SYSTEM_BUILD/stillwater-storage-pass" "$LIBEXECDIR/stillwater/stillwater-storage-pass"
sw_put 644 "$here/stillwater-storage.sysusers" "$SYSUSERSDIR/stillwater-storage.conf"
sw_put 755 "$SYSTEM_BUILD/stillwater-storage" "$BINDIR/stillwater-storage"
# Named by its full path in the PAM files: no file in the distribution's PAM folder.
sw_put 755 "$SYSTEM_BUILD/pam_stillwater_storage.so" "$PAM_MODULE"
sw_put 644 "$here/90-stillwater-storage.rules" "$UDEVDIR/90-stillwater-storage.rules"
sw_subst 644 "$here/stillwater-storaged.socket" "$UNITDIR/stillwater-storaged.socket"
sw_subst 644 "$here/stillwater-storaged.service" "$UNITDIR/stillwater-storaged.service"
sw_put 644 "$REPO/docs/storage.md" "$DATADIR/doc/stillwater-core/storage.md"
sw_done storage "$@"
