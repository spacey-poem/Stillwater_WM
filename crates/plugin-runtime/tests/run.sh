#!/usr/bin/env bash
# The plugin runtime's end-to-end test: builds libstillwater_wasm.so, the test plugin
# (guest/, Rust -> wasm32 -> component) and the C harness, then runs it.
#
# Needs: wasm-tools, and Rust's wasm32-unknown-unknown std + wasm-ld
# (Fedora: rust-std-static-wasm32-unknown-unknown lld). Without them installed, point these at an
# unpacked copy:
#   SWR_WASM_TOOLS=/path/to/wasm-tools
#   SWR_WASM_SYSROOT=/dir/with/lib/rustlib/wasm32-unknown-unknown   (the rpm's usr/)
#   SWR_WASM_LD=/path/to/wasm-ld   (LD_LIBRARY_PATH for it via SWR_WASM_LD_LIBS)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${SWR_TEST_DIR:-$root/build/plugin-runtime-test}"
rm -rf "$out/run"
mkdir -p "$out/run"

wasm_tools="${SWR_WASM_TOOLS:-wasm-tools}"

echo "== libstillwater_wasm.so"
cargo build --release -p stillwater-wasm --manifest-path "$root/Cargo.toml"
lib="$root/target/release"

echo "== test plugin"
flags=()
if [[ -n "${SWR_WASM_SYSROOT:-}" ]]; then
    # A sysroot with both the host's std (for build scripts) and the unpacked wasm32 std.
    sys="$out/sysroot/lib/rustlib"
    mkdir -p "$sys"
    host_triple="$(rustc -vV | sed -n 's/^host: //p')"
    ln -sfn "$(rustc --print sysroot)/lib/rustlib/$host_triple" "$sys/$host_triple"
    ln -sfn "$SWR_WASM_SYSROOT/lib/rustlib/wasm32-unknown-unknown" "$sys/wasm32-unknown-unknown"
    flags+=(--sysroot "$out/sysroot")
fi
if [[ -n "${SWR_WASM_LD:-}" ]]; then
    printf '#!/bin/sh\nLD_LIBRARY_PATH="%s" exec "%s" "$@"\n' "${SWR_WASM_LD_LIBS:-}" "$SWR_WASM_LD" > "$out/wasm-ld"
    chmod +x "$out/wasm-ld"
    export CARGO_TARGET_WASM32_UNKNOWN_UNKNOWN_LINKER="$out/wasm-ld"
fi
RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
    --manifest-path "$here/guest/Cargo.toml" --target-dir "$out/guest-target"
core="$out/guest-target/wasm32-unknown-unknown/release/swr_test_guest.wasm"
"$wasm_tools" component new "$core" -o "$out/guest.wasm"
"$wasm_tools" validate "$out/guest.wasm"

echo "== test app (world standalone)"
RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
    --manifest-path "$here/app-guest/Cargo.toml" --target-dir "$out/guest-target"
"$wasm_tools" component new "$out/guest-target/wasm32-unknown-unknown/release/swr_test_app.wasm" -o "$out/app.wasm"
"$wasm_tools" validate "$out/app.wasm"

echo "== test lock screen (world lock)"
RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
    --manifest-path "$here/lock-guest/Cargo.toml" --target-dir "$out/guest-target"
"$wasm_tools" component new "$out/guest-target/wasm32-unknown-unknown/release/swr_test_lock.wasm" -o "$out/lock.wasm"
"$wasm_tools" validate "$out/lock.wasm"

echo "== harness"
cc -std=c11 -Wall -Wextra -Werror -O1 -g -I "$here/../include" "$here/harness.c" \
    -L "$lib" -lstillwater_wasm -Wl,-rpath,"$lib" -o "$out/harness"

echo "== run"
"$out/harness" "$out/guest.wasm" "$here/guest/assets" "$out/run" "$out/app.wasm" "$out/lock.wasm"
