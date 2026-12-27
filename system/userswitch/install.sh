#!/usr/bin/bash
#
# Instant user switching's root helper: myshell-userswitchd behind a systemd socket, its PAM
# stack (written for this distribution by stillwater-system-setup), the polkit rules for the
# person on screen, and the config saying who may switch to whom.
#
#   system/userswitch/install.sh [primary-user [switchable-user...]]
#
# With no names an existing /etc/myshell/user-switch.conf is kept; a new one gets the invoking
# user as primary and no switchable users yet. PREFIX, DESTDIR: see system/lib.sh.
# To remove: stillwater-system-setup remove userswitch
#
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/../lib.sh"
sw_build myshell-userswitchd
sw_root "$@"

sw_put 755 "$SYSTEM_BUILD/myshell-userswitchd" "$LIBEXECDIR/myshell/myshell-userswitchd"
# The switched-to user's session: their own shell (run in their user manager).
sw_put 755 "$here/myshell-user-session.sh" "$BINDIR/myshell-user-session.sh"
# Mutes the accounts that aren't on screen (run by the compositor, as the primary user).
sw_put 755 "$here/myshell-audio-focus" "$BINDIR/myshell-audio-focus"
# The person on screen gets an active local session's polkit answers (their session has no seat).
sw_put 755 "$here/myshell-polkit-rules" "$LIBEXECDIR/myshell/myshell-polkit-rules"
sw_put 644 "$here/person/wireplumber/wireplumber.conf.d/50-stillwater-person.conf" "$PREFIX/share/stillwater-core/person/wireplumber/wireplumber.conf.d/50-stillwater-person.conf"
sw_put 644 "$here/myshell-switch.pam" "$SYSTEM_DATA/myshell-switch.pam.in"
sw_put 644 "$here/stillwater-password.pam" "$SYSTEM_DATA/stillwater-password.pam.in"
sw_put 644 "$here/user-switch.conf.example" "$SYSTEM_DATA/user-switch.conf.example"
sw_subst 644 "$here/myshell-userswitch.socket" "$UNITDIR/myshell-userswitch.socket"
sw_subst 644 "$here/myshell-userswitch.service" "$UNITDIR/myshell-userswitch.service"
sw_done userswitch "$@"
sw_live && echo "  check: printf 'LIST\\n' | socat - UNIX-CONNECT:/run/myshell/user-switch.sock"
exit 0
