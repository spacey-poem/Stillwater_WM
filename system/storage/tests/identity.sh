#!/usr/bin/bash
# Who may open app storage (docs/storage.md "Who can reach a space"): the daemon, the setgid
# stillwater-storage-pass and the client code of stillwater-app and Files, installed in a container as
# system/storage/install.sh does it, and every way round them that is known. No root, nothing of this
# machine's touched; no encrypted image is made (no dm-crypt in a container: system/storage/test.sh).
#   system/storage/tests/identity.sh      (podman)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
root=$(readlink -f "$here/../../..")
b=$root/build/system
if [[ ${1:-} != inside ]]; then
    cmake -S "$root/system" -B "$b" >/dev/null && cmake --build "$b" --target stillwater-storaged stillwater-storage stillwater-storage-pass >/dev/null || exit 1
    w=$(mktemp -d)
    trap 'rm -rf "$w"' EXIT
    cp "$b"/{stillwater-storaged,stillwater-storage,stillwater-storage-pass} "$root/system/storage/stillwater-storage.sysusers" "$here/identity.sh" "$w/"
    g++ -std=c++20 -O1 -static-libstdc++ -static-libgcc -I"$root/libs/plugins" "$here/fake_app.cpp" "$root/libs/plugins/plugins/storage_client.cpp" -o "$w/fake_app" &&
        gcc -O1 "$here/attacks.c" -o "$w/attacks" && gcc -O1 -shared -fPIC "$here/attacks.c" -o "$w/attacks.so" || exit 1
    img=localhost/stillwater-storage-test
    podman image exists $img || printf 'FROM registry.fedoraproject.org/fedora:%s\nRUN dnf -y install systemd util-linux && dnf clean all\n' \
        "${FEDORA:-45}" | podman build -q -t $img - >/dev/null || exit 1
    podman run --rm --cap-add=ALL --security-opt label=disable --security-opt seccomp=unconfined -v "$w:/w:ro" $img bash /w/identity.sh inside
    exit
fi

fails=0
sock=/run/stillwater-storaged.sock
app=/usr/local/bin/stillwater-app files=/usr/local/bin/stillwater-files-neo pass=/usr/local/libexec/stillwater/stillwater-storage-pass
as() { setpriv --reuid=u --regid=u --clear-groups env HOME=/home/u "$@" 2>&1; }
want() {  # WHAT PATTERN OUTPUT
    if [[ $3 == $2 ]]; then echo "ok    $1 -> ${3//$'\n'/ | }"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi
}
running() { setpriv --reuid=u --regid=u --clear-groups "$@" >/dev/null 2>&1 & pid=$!; sleep 0.5; }  # its pid: every exec keeps it
no='*ERR only the system*'

useradd u; useradd other
install -D -m 755 /w/stillwater-storage-pass $pass
install -m 711 /w/fake_app $app; install -m 711 /w/fake_app $files
install -m 755 /w/attacks /w/attacks.so /w/stillwater-storage /usr/local/lib/
systemd-sysusers /w/stillwater-storage.sysusers
start() { /w/stillwater-storaged 2>>/tmp/log & daemon=$!; for _ in $(seq 50); do [[ -S $sock ]] && as /usr/local/lib/stillwater-storage status | grep -q OK && return; sleep 0.1; done; }
start

want "before the group is set: no storage" "only the system*" "$(as $app list)"
chown root:stillwater-storage $pass; chmod 2755 $pass

echo "-- the two programs"
want "stillwater-app" "OK" "$(as $app list)"
want "Files" "OK" "$(as $files list)"
want "its group is gone again" "u" "$(running $app sleep 2; for g in $(sed -n 's/^Gid://p' /proc/$pid/status); do getent group $g | cut -d: -f1; done | sort -u | xargs)"
want "its environment is clean" "" "$(as LD_AUDIT=/x LD_LIBRARY_PATH=/x GCONV_PATH=/x STILLWATER_STORAGE_DIR=/tmp/x STILLWATER_STORAGED_SOCKET=/tmp/y LIBVA_DRIVER_NAME=../../tmp/e $app env | grep -E 'LD_|GCONV|STILLWATER|LIBVA')"
want "the rest of it stays" "*GTK_THEME=Dark*LIBVA_DRIVER_NAME=iHD*" "$(as GTK_THEME=Dark LIBVA_DRIVER_NAME=iHD $app env | sort)"
as $app sleep 3 >/tmp/across & sleep 0.5
kill $daemon; wait $daemon 2>/dev/null; rm -f $sock; start; sleep 3
want "a pass outlives a restart of the daemon" "OK" "$(cat /tmp/across)"

echo "-- other programs"
A=/usr/local/lib/attacks
want "asking for a pass" "pass: ERR not allowed*" "$(as $A pass $sock)"
want "asking with no pass" "ERR only*" "$(as /usr/local/lib/stillwater-storage list)"
want "connect, then become stillwater-app" "$no" "$(as $A handover $sock $app)"
want "connect, then become the pass program" "$no" "$(as $A handover $sock $pass app)"
for how in LD_PRELOAD LD_AUDIT; do
    # Into the program as first started, and into the pass program itself
    want "$how" "$no" "$(as ATTACK_HOW=$how ATTACK_SOCK=$sock $how=$A.so $app list)"
    want "$how, the evidence wiped" "$no" "$(as ATTACK_WIPE=1 ATTACK_HOW=$how ATTACK_SOCK=$sock $how=$A.so $app list)"
    want "$how on the pass program: ignored" "*OK" "$(as ATTACK_HOW=$how ATTACK_SOCK=$sock $how=$A.so $pass app list)"
done
mkdir -p /tmp/lib; cp $A.so /tmp/lib/libc.so.6; cp $A.so /tmp/lib/libm.so.6; chmod -R a+rX /tmp/lib
want "LD_LIBRARY_PATH on the pass program: ignored" "*OK" "$(as ATTACK_HOW=path ATTACK_SOCK=$sock LD_LIBRARY_PATH=/tmp/lib $pass app list)"
want "started under a tracer" "only the system*" "$(as $A trace $app)"
want "the pass program under a tracer" "*only the system*" "$(as $A trace $pass app)"
running $app sleep 4
want "looking into it while it runs" "peek: ERR refused (Operation not permitted)" "$(as $A peek $pid)"
running sleep 4
want "(an ordinary program can be looked into)" "*opened environ*opened maps*" "$(as $A peek $pid)"
want "a made-up pass" "only the system*" "$(as bash -c "exec 9< <(printf 'app:%0128d' 0); STILLWATER_STORAGE_PASS_FD=9 exec $app list")"
want "the root of a user namespace" "only the system*" "$(as unshare -Ur $app list)"
want "with no_new_privs" "only the system*" "$(setpriv --reuid=u --regid=u --clear-groups --no-new-privs $app list 2>&1)"
want "a copy of the pass program" "only the system*" "$(as bash -c "cp $pass /tmp/mine && /tmp/mine app list")"
chmod 755 $app
want "a program file that can be read" "*can be read*only the system*" "$(as $app list)"
chmod 711 $app

echo "-- whose package"
k1=$(printf 'a%.0s' {1..64}) k2=$(printf 'b%.0s' {1..64}) uid=$(id -u u)
mkdir -p -m 700 /var/lib/stillwater-storage/$uid; printf %s "$k1" >/var/lib/stillwater-storage/$uid/dev.test.app.publisher
want "its own publisher" "locked*" "$(as $app open dev.test.app "$k1")"
want "another publisher" "*another publisher*" "$(as $app open dev.test.app "$k2")"
want "unsigned" "*isn't signed*" "$(as $app open dev.test.app)"
want "Files may" "locked*" "$(as $files open dev.test.app)"
want "an app in Files' own space" "*Files' own*" "$(as $app open dev.stillwater.files "$k1")"
want "forgetting it takes root" "ERR not allowed" "$(as /usr/local/lib/stillwater-storage forget-publisher dev.test.app)"
want "forgotten" "OK" "$(SUDO_UID=$uid /usr/local/lib/stillwater-storage forget-publisher dev.test.app)"
want "then another may" "locked*" "$(as $app open dev.test.app "$k2")"

((fails == 0)) && echo "storage identity: all passed" || { echo "storage identity: $fails failed"; cat /tmp/log; exit 1; }
