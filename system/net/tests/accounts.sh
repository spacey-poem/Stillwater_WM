#!/usr/bin/bash
# The network broker between accounts (docs/network.md), installed in a container beside the real storage daemon: whose pass
# holds, whose log and switches one sees, who may use the dialer, and that the broker needs no network. daemon.py has the rest.
# No root, nothing of this machine's touched.       system/net/tests/accounts.sh      (podman)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")"); root=$(readlink -f "$here/../../.."); b=$root/build/system
if [[ ${1:-} != inside ]]; then
    cmake -S "$root/system" -B "$b" >/dev/null && cmake --build "$b" --target stillwater-netd stillwater-net-dialer stillwater-storaged stillwater-storage-pass >/dev/null || exit 1
    w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
    cp "$b"/{stillwater-netd,stillwater-net-dialer,stillwater-storaged,stillwater-storage-pass} "$root"/system/{storage/stillwater-storage,net/stillwater-net}.sysusers "$here/accounts.sh" "$w/"
    g++ -std=c++20 -O1 -static-libstdc++ -static-libgcc -I"$root/libs/plugins" "$root/system/storage/tests/fake_app.cpp" "$root/libs/plugins/plugins/storage_client.cpp" -o "$w/fake_app" || exit 1
    gcc -O1 "$here/say.c" -o "$w/say" && chmod 755 "$w" || exit 1
    img=localhost/stillwater-storage-test
    podman image exists $img || { echo "no $img: run system/storage/tests/identity.sh first" >&2; exit 1; }
    podman run --rm --network=none --cap-add=ALL --security-opt label=disable --security-opt seccomp=unconfined -v "$w:/w:ro" $img bash /w/accounts.sh inside
    exit
fi
fails=0
want() { if [[ $3 == $2 ]]; then echo "ok    $1"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi; }
u() { setpriv --reuid=$1 --regid=$1 --clear-groups env HOME=/tmp "${@:2}" 2>&1; }
net=/run/stillwater-net.sock dial=/run/stillwater-net/dialer.sock
say() { u "$1" /w/say "$2" "${*:3}"; }
app=/usr/local/bin/stillwater-app pass=/usr/local/libexec/stillwater/stillwater-storage-pass
useradd u; useradd other
systemd-sysusers /w/stillwater-storage.sysusers /w/stillwater-net.sysusers
install -D -m 755 /w/stillwater-storage-pass $pass; chown root:stillwater-storage $pass; chmod 2755 $pass
install -m 711 /w/fake_app $app; install -m 755 /w/fake_app /usr/local/lib/another
install -d -o stillwater-net -m 755 /run/stillwater-net; install -d -o stillwater-net -m 711 /var/lib/stillwater-net; chmod 1777 /run
/w/stillwater-storaged 2>/tmp/log &
u stillwater-net /w/stillwater-net-dialer --socket $dial &
setpriv --reuid=stillwater-net --regid=stillwater-net --clear-groups /w/stillwater-netd --socket $net &
for _ in $(seq 50); do [[ -S $net && -S $dial && -S /run/stillwater-storaged.sock ]] && break; sleep .1; done
last() { say "$1" $net RECENT; }
want "stillwater-app, with its pass" "HTTP/1.1 502" "$(u u $app net localhost:1 dev.example.a http://localhost:1)"
want "is known for what it is" '*"app:dev.example.a","verified":true*' "$(last u)"
want "another program that says it is one" "HTTP/1.1 502" "$(u u /usr/local/lib/another net localhost:1 dev.example.b http://localhost:1)"
want "isn't" '*"app:dev.example.b","verified":false*' "$(last u)"
want "another account sees none of it" "\[\]*" "$(last other)"
want "its switches are its own" '*"ok":true*' "$(say other $net OFF 'app:dev.example.a')"
want "not the first one's" "HTTP/1.1 502" "$(u u $app net localhost:1 dev.example.a http://localhost:1)"
want "but its own" "HTTP/1.1 451" "$(u other $app net localhost:1 dev.example.a http://localhost:1)"
want "what they turned off isn't for others to read" "*denied*" "$(u u cat /var/lib/stillwater-net/$(id -u other)/policy.json)"
want "nobody else gets at the dialer" "*denied*" "$(say u $dial RESOLVE localhost)"
chmod 666 $dial; want "not even with its socket open to all" "" "$(say u $dial RESOLVE localhost)"
want "the broker does" "OK*" "$(say stillwater-net $dial RESOLVE localhost)"
want "asking about a pass takes the broker" "*ERR not allowed*" "$(say u /run/stillwater-storaged.sock CHECK-PASS '1 1')"
((fails == 0)) && echo "network accounts: all passed" || { echo "network accounts: $fails failed"; exit 1; }
