#!/usr/bin/bash
# The PAM files stillwater-system-setup writes, on Debian and Fedora in containers, with a face that
# always matches (pam_permit in pam_visage's place): stillwater-password and myshell-switch take the
# typed password only, `signin-password on` makes the login screen do the same and hands the password
# on to the keyring's module, and `off` puts everything back. No root, nothing of this machine's touched.
#   system/userswitch/tests/pam.sh          (podman; the images are built once)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
root=$(readlink -f "$here/../../..")
if [[ ${1:-} != inside ]]; then
    debian='FROM docker.io/library/debian:13\nRUN apt-get update && apt-get install -y gcc libpam0g-dev && apt-get clean\n'
    fedora='FROM registry.fedoraproject.org/fedora:45\nRUN dnf -y install gcc pam-devel util-linux diffutils && dnf clean all\n'
    rc=0
    for d in debian fedora; do
        img=localhost/stillwater-pam-test-$d
        podman image exists $img || printf "${!d}" | podman build -q -t $img - >/dev/null || exit 1
        echo "== $d"
        podman run --rm --network=none --security-opt label=disable -v "$root/system:/s:ro" $img bash /s/userswitch/tests/pam.sh inside $d || rc=1
    done
    exit $rc
fi

distro=$2 fails=0
want() {  # WHAT PATTERN OUTPUT
    if [[ $3 == $2 ]]; then echo "ok    $1 -> $3"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi
}
gcc -Wall /s/userswitch/tests/pam_ask.c -o /usr/bin/pam_ask -lpam || exit 1
ask() { rm -f /tmp/token; pam_ask "$@"; }
useradd -m me; echo 'me:right horse' | chpasswd

p=/usr/local setup=/usr/local/libexec/stillwater/stillwater-system-setup data=/usr/local/share/stillwater/system
install -D -m 755 /s/setup.sh $setup
install -D -m 644 /s/userswitch/stillwater-password.pam $data/stillwater-password.pam.in
install -D -m 644 /s/userswitch/myshell-switch.pam $data/myshell-switch.pam.in
install -m 644 /s/userswitch/user-switch.conf.example $data/user-switch.conf.example
install -D /dev/null $p/share/stillwater-core/manifest.d/system-userswitch
install -d $p/libexec/myshell $p/bin
for t in $p/libexec/myshell/myshell-polkit-rules $p/bin/systemctl; do printf '#!/bin/sh\nexit 0\n' >$t; chmod 755 $t; done

lib=$(dirname "$(find /usr/lib /usr/lib64 -name pam_permit.so | head -1)")
cp "$lib/pam_permit.so" "$lib/pam_visage.so"
# The keyring's module, as gdm-password has it after the system's stack: here it writes down what it got.
keyring='auth optional pam_exec.so quiet expose_authtok /usr/local/bin/keep'
printf '#!/bin/sh\ntr -d "\\0" >/tmp/token\n' >$p/bin/keep; chmod 755 $p/bin/keep
if [[ $distro == debian ]]; then
    printf 'Name: Visage face authentication\nDefault: yes\nPriority: 900\nAuth-Type: Primary\nAuth:\n\t[success=done default=ignore]    pam_visage.so\n' >/usr/share/pam-configs/visage
    DEBIAN_FRONTEND=noninteractive pam-auth-update --enable visage
    printf '@include common-auth\n%s\n@include common-account\n' "$keyring" >/etc/pam.d/gdm-password
    printf '@include common-auth\n@include common-account\n' >/etc/pam.d/sudo
    mkdir -p /usr/share/gdm/dconf
    greeter=/usr/share/gdm/dconf/95-stillwater-signin
else
    sed -i '1,/^auth/ s/^auth/auth sufficient pam_visage.so\nauth/' /etc/pam.d/system-auth
    printf 'auth substack password-auth\n%s\naccount include password-auth\n' "$keyring" >/etc/pam.d/gdm-password
    printf 'auth include system-auth\naccount include system-auth\n' >/etc/pam.d/sudo
    mkdir -p /etc/dconf/db/gdm.d
    greeter=/etc/dconf/db/gdm.d/95-stillwater-signin
fi
before=$(cat /etc/pam.d/common-auth 2>/dev/null)
want "the face passes any text in the system's stack" yes "$(ask sudo me nonsense)"

$setup activate userswitch me >/dev/null || fails=$((fails + 1))
for s in stillwater-password myshell-switch; do
    want "$s: any text" no "$(ask $s me nonsense)"
    want "$s: no text" no "$(ask $s me '')"
    want "$s: the password" yes "$(ask $s me 'right horse')"
done
want "stillwater-password, asked by the account itself" "yes no" \
    "$(setpriv --reuid=me --regid=me --clear-groups pam_ask stillwater-password me 'right horse') $(setpriv --reuid=me --regid=me --clear-groups pam_ask stillwater-password me nonsense)"
want "nothing left to fill in" 0 "$(cat /etc/pam.d/myshell-switch /etc/pam.d/stillwater-password | grep -c @)"

echo "-- signin-password"
want "as shipped" "off*" "$($setup signin-password status)"
if [[ $distro == debian ]]; then
    want "the login screen takes the face" yes "$(ask gdm-password me nonsense)"
    want "and the keyring gets nothing" gone "$([[ -s /tmp/token ]] && echo there || echo gone)"
fi
$setup signin-password on >/dev/null || fails=$((fails + 1))
want "turned on" "on*" "$($setup signin-password status)"
want "GDM's fingerprint off" "enable-fingerprint-authentication=false" "$(tail -1 $greeter)"
want "any text" no "$(ask gdm-password me nonsense)"
want "the password" yes "$(ask gdm-password me 'right horse')"
want "the keyring gets it" "right horse" "$(cat /tmp/token)"
want "sudo keeps the face" yes "$(ask sudo me nonsense)"
$setup signin-password on >/dev/null
want "on again: still right" "yes no" "$(ask gdm-password me 'right horse') $(ask gdm-password me nonsense)"
$setup signin-password off >/dev/null || fails=$((fails + 1))
want "turned off" "off*" "$($setup signin-password status)"
want "the greeter's file gone" gone "$([[ -e $greeter ]] && echo there || echo gone)"
want "common-auth as it was" same "$([[ $(cat /etc/pam.d/common-auth 2>/dev/null) == "$before" ]] && echo same || echo changed)"

if [[ $distro == debian ]]; then
    printf 'Name: Other\nDefault: no\nPriority: 300\nAuth-Type: Primary\nAuth:\n\t[success=end default=ignore]\tpam_other.so\n' >/usr/share/pam-configs/other
    DEBIAN_FRONTEND=noninteractive pam-auth-update --enable other
    want "another way to sign in: refused" "*pam_other.so: left as it is" "$($setup signin-password on 2>&1)"
    DEBIAN_FRONTEND=noninteractive pam-auth-update --remove other
    sed -i 's/^auth.*pam_unix.so.*/&\nauth optional pam_unix.so/' /etc/pam.d/common-auth
    want "common-auth changed by hand: said, not turned on" "*not turned on off*" "$($setup signin-password on 2>&1 | tail -1) $($setup signin-password status)"
fi
echo "$fails failed"; exit $((fails > 0))
