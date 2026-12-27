#!/usr/bin/env bash
# Builds the package inspector plugin (dev.stillwater.pkg-inspector: pkg-inspector.wasm + manifest.json):
#   packages/pkg-inspector/build.sh [OUT_DIR]    default build/plugin-pkg; lands in OUT_DIR/<id>/
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${1:-$root/build/plugin-pkg}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
wasm_tools="${SWR_WASM_TOOLS:-wasm-tools}"
id="dev.stillwater.pkg-inspector"

flags=()
if [[ -n "${SWR_WASM_SYSROOT:-}" ]]; then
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

pkg="$out/$id"
rm -rf "$pkg.tmp"
mkdir -p "$pkg.tmp"

RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
    --manifest-path "$here/Cargo.toml" --target-dir "$out/target-pkg-inspector"
"$wasm_tools" component new \
    "$out/target-pkg-inspector/wasm32-unknown-unknown/release/stillwater_pkg_inspector.wasm" \
    -o "$pkg.tmp/pkg-inspector.wasm"
"$wasm_tools" validate "$pkg.tmp/pkg-inspector.wasm"

cp "$here/manifest.json" "$pkg.tmp/"
rm -rf "$pkg"
mv "$pkg.tmp" "$pkg"
echo "$pkg"
