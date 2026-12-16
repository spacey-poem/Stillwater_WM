#!/usr/bin/env bash
# Builds the scratchpad package (dev.stillwater.scratchpad: app.wasm + shell.wasm + manifest):
#   packages/scratchpad/build.sh [OUT_DIR]      default build/plugin-pkg; lands in OUT_DIR/<id>/
# install.sh installs it to $PREFIX/share/stillwater/plugins/ (a system package, enabled the first
# time it is seen: manifest enabledByDefault).
#
# Needs wasm-tools and Rust's wasm32-unknown-unknown std + wasm-ld (Fedora:
# rust-std-static-wasm32-unknown-unknown lld). Unpacked copies, as for
# crates/plugin-runtime/tests/run.sh: SWR_WASM_TOOLS, SWR_WASM_SYSROOT, SWR_WASM_LD, SWR_WASM_LD_LIBS.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${1:-$root/build/plugin-pkg}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
wasm_tools="${SWR_WASM_TOOLS:-wasm-tools}"
id="dev.stillwater.scratchpad"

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
for part in app shell; do
    RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
        --manifest-path "$here/$part/Cargo.toml" --target-dir "$out/target-scratchpad"
    "$wasm_tools" component new "$out/target-scratchpad/wasm32-unknown-unknown/release/scratchpad_$part.wasm" -o "$pkg.tmp/$part.wasm"
    "$wasm_tools" validate "$pkg.tmp/$part.wasm"
done
cp "$here/manifest.json" "$pkg.tmp/"
rm -rf "$pkg"
mv "$pkg.tmp" "$pkg"
echo "$pkg"
