#!/usr/bin/bash
# The storage daemon end to end, as root, on its own folders and socket (nothing of the installed
# one is touched; no PAM): a first session makes the key, an app's image is made, written through
# the descriptor, its files belong to you, no path reaches it, lock and unlock, a wrong password,
# a new password, the image holds no plaintext, whose package a space belongs to, a stop closes
# everything. Who may ask at all (no root, podman): system/storage/tests/identity.sh
#   system/storage/test.sh          (asks sudo; 64 MiB images in a temporary folder)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
root=$(readlink -f "$here/../..")
b="$root/build/system"
if [[ $EUID -ne 0 ]]; then
    cmake -S "$root/system" -B "$b" >/dev/null && cmake --build "$b" --target stillwater-storaged stillwater-storage storage_keystore_test >/dev/null || exit 1
    "$b/storage_keystore_test" || exit 1
    exec sudo SUDO_UID="$(id -u)" "$0" "$@"
fi
user=${SUDO_UID:?run it as yourself: it asks sudo}
T=$(mktemp -d /var/tmp/swstorage-test.XXXXXX)
chmod 755 "$T"
export STILLWATER_STORAGED_SOCKET=$T/sock
cli=$b/stillwater-storage
fails=0
ok()   { echo "ok    $*"; }
bad()  { echo "FAIL  $*"; fails=$((fails + 1)); }
as()   { setpriv --reuid="$user" --regid="$(id -g "$user")" --init-groups env STILLWATER_STORAGED_SOCKET="$T/sock" "$@"; }
expect() { local want=$1; shift; local got; got=$("$@" 2>&1); [[ $got == $want* ]] && ok "$* -> $got" || bad "$* -> $got (want $want)"; }

"$b/stillwater-storaged" --state "$T/state" --run "$T/run" --socket "$T/sock" --image-mib 64 --any-client 2> "$T/daemon.log" &
dpid=$!
for _ in $(seq 50); do [[ -S $T/sock ]] && break; sleep 0.1; done

expect "OK unset"    as "$cli" status
expect "ERR"         as bash -c "echo pw1 | $cli unlock"                     # nothing to unlock yet
expect "OK"          bash -c "echo pw1 | $cli session-open $user"           # the first sign-in makes the key
expect "OK unlocked 0" as "$cli" status
expect "OK"          as "$cli" open dev.test.app write note.txt hello-secret-text
expect "OK hello-secret-text" as "$cli" open dev.test.app read note.txt
expect "OK $user 700" as "$cli" open dev.test.app owner
expect "OK dev.test.app" as "$cli" list
# The first signed package to open a space keeps it (a role by name: --any-client; who may have a role
# at all: tests/identity.sh)
ask() { python3 -c 'import socket,sys
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(sys.argv[2].encode().decode("unicode_escape").encode()); s.shutdown(socket.SHUT_WR)
print(s.recv(400).decode().strip())' "$T/sock" "$1"; }
export -f ask; export T
k1=$(printf 'a%.0s' {1..64}) k2=$(printf 'b%.0s' {1..64})
expect "OK"          as bash -c "ask 'OPEN dev.test.app\napp\n'"
expect "OK"          as bash -c "ask 'OPEN dev.test.app\napp\n$k1'"
expect "ERR this space belongs to another" as bash -c "ask 'OPEN dev.test.app\napp\n$k2'"
expect "ERR this space belongs to the signed" as bash -c "ask 'OPEN dev.test.app\napp\n'"
expect "OK"          as bash -c "ask 'OPEN dev.test.app\napp\n$k1'"
expect "OK"          as bash -c "ask 'OPEN dev.test.app\nfiles\n'"
expect "ERR not allowed" as "$cli" forget-publisher dev.test.app
expect "OK"          env SUDO_UID="$user" "$cli" forget-publisher dev.test.app
expect "OK"          as bash -c "ask 'OPEN dev.test.app\napp\n$k2'"
as ls "$T/run/$user" >/dev/null 2>&1 && bad "the mount folder is reachable by path" || ok "no path reaches the mount (as the user)"
cryptsetup isLuks "$T/state/$user/dev.test.app.img" && ok "the image is LUKS" || bad "the image is not LUKS"
grep -q hello-secret-text "$T/state/$user/dev.test.app.img" && bad "plaintext in the image" || ok "no plaintext in the image"
alloc=$(du -k "$T/state/$user/dev.test.app.img" | cut -f1)
(( alloc < 32768 )) && ok "sparse image: ${alloc} KiB of 64 MiB on disk" || bad "image takes ${alloc} KiB"
lsattr -d "$T/state/$user" 2>/dev/null | grep -q C && ok "copy-on-write off for the images (btrfs)" || echo "note  no nocow flag (not btrfs?)"
dmsetup table "swstore-$user-dev.test.app" 2>/dev/null | grep -q no_read_workqueue && ok "dm-crypt without work queues" || bad "dm-crypt flags"
losetup -l -O NAME,DIO,BACK-FILE | grep -q "1 .*dev.test.app.img" && ok "direct-I/O loop device" || echo "note  loop without direct I/O (the filesystem refused it)"

expect "OK"          as "$cli" lock
expect "OK locked 0" as "$cli" status
expect "ERR locked"  as "$cli" open dev.test.app
dmsetup info "swstore-$user-dev.test.app" >/dev/null 2>&1 && bad "mapping still there after lock" || ok "locked: the mapping is gone"
expect "ERR wrong password" as bash -c "echo nope | $cli unlock"
expect "OK"          as bash -c "echo pw1 | $cli unlock"
expect "OK hello-secret-text" as "$cli" open dev.test.app read note.txt
expect "OK"          as bash -c "printf 'pw1\npw2\n' | $cli rekey"
expect "OK"          as "$cli" lock
expect "ERR wrong password" as bash -c "echo pw1 | $cli unlock"
expect "OK"          as bash -c "echo pw2 | $cli unlock"
expect "OK hello-secret-text" as "$cli" open dev.test.app read note.txt
expect "OK"          "$cli" session-close "$user"                            # the last session: locked
expect "OK locked 0" as "$cli" status

expect "OK"          as bash -c "echo pw2 | $cli unlock"
as "$cli" open dev.test.app >/dev/null
kill -TERM $dpid; wait $dpid
dmsetup ls | grep -q swstore- && bad "a mapping left after the daemon stopped" || ok "stopped: every image closed"

echo "--- daemon log"; cat "$T/daemon.log"
dmsetup ls | grep swstore- | awk '{print $1}' | xargs -r -n1 cryptsetup close 2>/dev/null
rm -rf "$T"
(( fails == 0 )) && echo "storage test: all passed" || { echo "storage test: $fails failed"; exit 1; }
