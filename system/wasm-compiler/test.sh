#!/usr/bin/bash
# The plugin compiler end to end without root: in a user namespace with three accounts (this
# person's subordinate ids: /etc/subuid), where /var/cache and /run are the test's own. The service
# runs as one account, the apps' side as another, an intruder as the person.
#   system/wasm-compiler/test.sh [APP.wasm ...]   (default: the packages in build/plugin-pkg)
# Needs target/release/libstillwater_wasm.so, newuidmap.
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
root=$(readlink -f "$here/../..")
b=$root/build/system
lib=$root/target/release
if [[ ${1:-} != --inside ]]; then
    cmake -S "$root/system" -B "$b" >/dev/null && cmake --build "$b" --target stillwater-wasm-compiler >/dev/null || exit 1
    T=$(mktemp -d /tmp/swwasm-test.XXXXXX)
    trap 'rm -rf "${T:?}"' EXIT
    chmod 755 "$T"
    cc -O1 -I "$root/crates/plugin-runtime/include" "$here/load_probe.c" -L "$lib" -lstillwater_wasm -o "$T/probe" || exit 1
    cc -O1 -shared -fPIC -I "$root/crates/plugin-runtime/include" "$here/hostile_lib.c" -o "$T/hostile.so" || exit 1
    # Copies: the test's accounts can't reach into a home folder.
    cp "$b/stillwater-wasm-compiler" "$lib/libstillwater_wasm.so" "$T/" && chmod 755 "$T"/*
    mkdir "$T/wasm"
    (($#)) || set -- "$root"/build/plugin-pkg/*/{app,lock}.wasm
    for w; do n=$(basename "$(dirname "$w")"); [[ $w == */lock.wasm ]] && n+=-lock; install -m 644 "$w" "$T/wasm/$n.wasm"; done
    unshare --map-root-user --map-auto --mount --fork "$0" --inside "$T"
    exit $?
fi

T=$2 cache=/var/cache/stillwater-wasm
fails=0
ok()  { echo "ok    $*"; }
bad() { echo "FAIL  $*"; fails=$((fails + 1)); }
as()  { local u=$1; shift; setpriv --reuid="$u" --regid="$u" --clear-groups env LD_LIBRARY_PATH="$T" "$@"; }
service=901 person=1000
mount -t tmpfs -o mode=755 tmpfs /var/cache
install -d -o $service -g $service -m 755 $cache
install -d -o $person -g $person "$T/data"
# One connection: the request in, the reply out (what systemd's Accept=yes hands the service).
raw() { as $service "$T/stillwater-wasm-compiler" --lib "$T/libstillwater_wasm.so" 2>>"$T/log"; }
request() { { printf 'COMPILE %s\n' "$(stat -c %s "$1")"; cat "$1"; } | raw; }
load() { as $person "$T/probe" "$1" "$T/data"; }

for w in "$T"/wasm/*.wasm; do
    n=$(basename "$w" .wasm)
    first=$(load "$w")
    [[ $first == "compiled here"* ]] && ok "$n: $first" || bad "$n before: $first"
    reply=$(request "$w")
    [[ $reply == "OK "* ]] || bad "$n: $reply"
    f=$cache/${reply#OK }
    [[ $(stat -c '%u %a' "$f") == "$service 644" ]] || bad "$n: $(stat -c '%u %a' "$f")"
    then=$(load "$w")
    [[ $then == "compiled ahead"* ]] && ok "$n: $then ($(($(stat -c %s "$f") / 1024)) KiB)" || bad "$n after: $then"
done
before=$(stat -c %Y.%i "$f")
[[ $(request "$w") == "OK "* && $(stat -c %Y.%i "$f") == "$before" ]] && ok "asked again: kept, not compiled" || bad "asked again"

# The person can't change what their apps run.
as $person sh -c "echo x >$f" 2>/dev/null && bad "the person wrote an entry" || ok "the person can't write an entry"
as $person sh -c "rm -f $f || chmod 777 $cache || touch $cache/x" 2>/dev/null && bad "the person changed the folder" || ok "nor the folder"
# An entry that somebody else owns, or may write, isn't used.
chown $person "$f"; [[ $(load "$w") == "compiled here"* ]] && ok "an entry of the person's own is ignored" || bad "used the person's own entry"
chown $service "$f"; chmod 666 "$f"; [[ $(load "$w") == "compiled here"* ]] && ok "a writable entry is ignored" || bad "used a writable entry"
chmod 644 "$f"; chmod 777 $cache; [[ $(load "$w") == "compiled here"* ]] && ok "a writable folder is ignored" || bad "used a writable folder"
chmod 755 $cache; printf 'not compiled code at all' >"$f"
[[ $(load "$w") == "compiled here"* ]] && ok "a damaged entry is compiled again" || bad "damaged entry: $(load "$w")"
rm -f "$f"

# Requests that aren't wasm.
n0=$(ls $cache | wc -l)
for r in 'GET / HTTP/1.1\n' 'COMPILE -5\n' 'COMPILE 99999999999\n' 'COMPILE 8\nshort' 'COMPILE 8\nnot wasm' ''; do
    reply=$(printf "$r" | raw); [[ $reply == ERR* ]] && ok "refused: $reply" || bad "$r -> $reply"
done
[[ $(ls -A $cache | wc -l) == "$n0" ]] && ok "they leave nothing behind" || bad "left files"
# A compiler taken over by what it reads: the worker holds it.
as $service touch $cache/victim
reply=$(printf 'COMPILE 1\nx' | as $service "$T/stillwater-wasm-compiler" --lib "$T/hostile.so" 2>>"$T/log")
[[ $reply == "ERR not compiled: held" && -f $cache/victim ]] && ok "a hostile compiler gets nothing" || bad "a hostile compiler: $reply"
echo; ((fails == 0)) && echo "all checks passed" || { echo "$fails failed"; cat "$T/log"; }
exit $((fails > 0))
