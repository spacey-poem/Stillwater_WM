#!/usr/bin/bash
# What turning app storage on leaves behind, in containers: Debian's pam-auth-update and
# Fedora's authselect are the real ones, systemctl a stand-in that logs. No root, nothing of this machine's touched.
#   system/storage/tests/setup.sh        (podman)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
if [[ ${1:-} != inside ]]; then
    w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
    DESTDIR=$w/stage "$here/../install.sh" >/dev/null && cp "$here/setup.sh" "$w/" || exit 1
    rc=0 pids=()
    for d in debian fedora; do
        img=localhost/stillwater-pam-test-$d
        podman image exists $img || { echo "no $img: run system/userswitch/tests/pam.sh first" >&2; exit 1; }
        podman run --rm --network=none --security-opt label=disable -v "$w:/w:ro" $img bash /w/setup.sh inside $d >"$w/$d.out" 2>&1 &
        pids+=($!)
    done
    for p in "${pids[@]}"; do wait "$p" || rc=1; done
    for d in debian fedora; do echo "== $d"; cat "$w/$d.out"; done
    exit $rc
fi
fails=0
want() { if [[ $3 == $2 ]]; then echo "ok    $1"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi; }
cp -r /w/stage/usr/local/. /usr/local/
if [[ $2 == debian ]]; then how=debian; pamfiles() { cat /etc/pam.d/common-{auth,password,session}; }
else how=authselect; authselect select local --force >/dev/null 2>&1; pamfiles() { cat /etc/pam.d/postlogin; authselect current --raw; }; fi
setup=/usr/local/libexec/stillwater/stillwater-system-setup
for t in systemctl systemd-sysusers modprobe; do printf '#!/bin/sh\necho "%s $*" >>/tmp/calls\n' $t >/usr/local/sbin/$t; done
for t in cryptsetup losetup mkfs.ext4; do command -v $t >/dev/null || printf '#!/bin/sh\n' >/usr/local/sbin/$t; done
chmod 755 /usr/local/sbin/*; getent group stillwater-storage >/dev/null || groupadd -r stillwater-storage
restarts() { grep -c 'restart stillwater-storaged.service' /tmp/calls; }
lines() { pamfiles | grep -c "/usr/local/lib/stillwater/pam/pam_stillwater_storage.so"; }
on() { : >/tmp/calls; out=$($setup activate storage "$@" 2>&1); rc=$?; }
before=$(pamfiles | md5sum)

want "as it is before" "off ($how)" "$($setup pam status)"
want "and without root" "off ($how)" "$(setpriv --reuid=65534 --regid=65534 --clear-groups $setup pam status)"
on; want "turned on" "0 *when you sign in with your password*" "$rc $out"
want "each sign-in unlocks it" "3 on ($how)" "$(lines) $($setup pam status)"
want "nobody has a key: the new daemon at once" 1 "$(restarts)"
want "the pass keeps its group and bit" "stillwater-storage 2755" "$(stat -c '%G %a' /usr/local/libexec/stillwater/stillwater-storage-pass)"
mkdir -p /var/lib/stillwater-storage/1000; touch /var/lib/stillwater-storage/1000/key
on; want "somebody has a key: not restarted, and it says so" "0 0 *RESTART THE COMPUTER*" "$rc $(restarts) $out"
want "again: the lines once" 3 "$(lines)"
$setup pam off >/dev/null 2>&1
want "pam off: PAM as it was" "$before" "$(pamfiles | md5sum)"
want "and it says it was chosen" "off ($how, as chosen)" "$($setup pam status)"
on; want "installed again: still off, and what that means" "0 0 *apps can't save*" "$rc $(lines) $out"
on --pam; want "the old --pam: no error" 0 "$rc"
$setup pam on >/dev/null 2>&1; want "pam on" "3 on ($how)" "$(lines) $($setup pam status)"
$setup remove storage >/dev/null 2>&1; want "removed: PAM as it was" "$before" "$(pamfiles | md5sum)"
echo "$fails failed"; [[ $fails == 0 ]]
