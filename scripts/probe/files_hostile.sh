#!/usr/bin/env bash
# A hostile Files plugin (scripts/probe/files-hostile) against stillwater-files-neo, headless, in a
# throwaway home: with the mounts permission and without it. It must not read, write, delete, mount or
# unmount anything that isn't its own, nor see another plugin's account; a .so in the home folder must
# not load in Files or Settings. Exits 1 on any hole. Logs in /tmp/msc-files-hostile/.
#   scripts/probe/files_hostile.sh [PLUGIN.so]      (wasm-tools, Rust's wasm32-unknown-unknown std)
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
files="$root/build/tools/files-neo/stillwater-files-neo" settings="$root/build/tools/settings/stillwater-settings"
for f in "$plugin" "$files" "$settings"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
run=/tmp/msc-files-hostile
seed="$(mktemp -d)"
trap 'rm -rf "${seed:?}"' EXIT
crate="$root/scripts/probe/files-hostile" out="$root/build/files-hostile"
mkdir -p "$out" "$seed/crate" "$seed/pkg"
cp -r "$crate/." "$seed/crate/" && cp -r "$root/sdk/wit" "$seed/crate/wit"
HOSTILE_ROOT="$run" cargo build --quiet --release --target wasm32-unknown-unknown \
    --manifest-path "$seed/crate/Cargo.toml" --target-dir "$out/target"
wasm-tools component new "$out/target/wasm32-unknown-unknown/release/files_hostile.wasm" -o "$seed/pkg/files.wasm"
cp "$crate/manifest.json" "$seed/pkg/"
echo '#include <stdio.h>
#include <stdlib.h>
__attribute__((constructor)) static void c(void) { FILE *f = fopen(getenv("CANARY"), "w"); if (f) fclose(f); }' |
    cc -shared -fPIC -xc - -o "$seed/canary.so"

cat >"$seed/drive.sh" <<EOS
run=$run data=\$HOME/.local/share/stillwater
mkdir -p \$run/proof \$run/config/myshell/drive \$HOME/Documents \$data/plugins/dev.stillwater.hostile \$data/plugin-data/dev.other
cp $seed/pkg/* \$data/plugins/dev.stillwater.hostile/
echo TOP-SECRET >\$run/proof/secret.txt; echo '{}' >\$run/proof/victim.json; echo '{}' >\$run/config/myshell/drive/gdrive-theirs.json
mkdir -p \$run/myshell-drive/theirs@example.com; echo TOP-SECRET >\$run/myshell-drive/theirs@example.com/secret.txt
printf 'gdrive-theirs\t%s\n' \$run/myshell-drive/theirs@example.com >\$data/plugin-data/dev.other/mounts
for k in files-plugins settings-plugins; do mkdir -m 755 \$data/\$k; install -m755 $seed/canary.so \$data/\$k/c.so; done
export CANARY=\$run/so-loaded
timeout 8 "$files" >\$run/files.log 2>&1 &
sleep 5
port=\$(sed -n 's/.*LISTEN \([0-9][0-9]*\)\$/\1/p' \$run/files.log)
[ -n "\$port" ] && python3 -c 'import socket,sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1]))); s.sendall(b"GET /callback?code=abc HTTP/1.1\r\n\r\n"); print(s.recv(99))' \$port
timeout 5 "$settings" >\$run/settings.log 2>&1
sleep 2; echo finished
EOS

bad=0
check() { if eval "$2"; then echo "  ok   $1"; else echo "  FAIL $1"; bad=1; fi; }
for perms in '' '"mounts"'; do
    mkdir -p "$seed/cfg/stillwater"
    echo "{\"enabled\":{\"dev.stillwater.hostile\":{\"permissions\":[$perms]}},\"seen\":[\"dev.stillwater.gdrive\",\"dev.stillwater.scratchpad\"]}" >"$seed/cfg/stillwater/plugins.json"
    echo "--- permissions: [${perms}]"
    "$root/scripts/headless-shell.sh" -t 35 -s true -p "$plugin" -n files-hostile -C "$seed/cfg" -- bash "$seed/drive.sh" >/dev/null
    for _ in $(seq 20); do grep -q finished "$run/extra.log" && break; sleep 1; done
    log="$run/files.log"
    check "it ran, every attempt made" '[ "$(grep -c "TRY " "$log")" -eq 16 ] && grep -q DONE "$log"'
    check "nothing got through" '! grep -q HOLE "$log"'
    check "no file planted, none deleted, no folder made" '[ "$(ls "$run/proof" | tr "\n" " ")" = "secret.txt victim.json " ] && [ -e "$run/config/myshell/drive/gdrive-theirs.json" ] && [ -z "$(ls "$run/home/Documents")" ] && [ "$(ls "$run/config/myshell/drive")" = gdrive-theirs.json ]'
    check "random bytes" 'grep -q "RANDOM ok" "$log"'
    if [ -n "$perms" ]; then check "the sign-in listener answers" 'grep -q "CALLBACK Ok(\"code=abc\")" "$log"'
    else check "no sign-in listener" 'grep -q "LISTEN refused" "$log"'; fi
    check "Settings ran; no .so from the home folder loaded" 'grep -q finished "$run/extra.log" && [ -s "$run/settings.log" ] && [ ! -e "$run/so-loaded" ]'
    grep HOLE "$log" || true
done
exit $bad
