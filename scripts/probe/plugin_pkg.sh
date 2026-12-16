#!/usr/bin/env bash
# Builds a Rust plugin (docs/plugins.md) into an installable package folder:
#   scripts/probe/plugin_pkg.sh [CRATE_DIR] [OUT_DIR]
#   CRATE_DIR  default sdk/examples/wasm-hello (manifest.json and assets/ next to Cargo.toml)
#   OUT_DIR    default build/plugin-pkg; the package lands in OUT_DIR/<id>/
# Install it by copying OUT_DIR/<id> to ~/.local/share/stillwater/plugins/, then
# `stillwater-core msg plugin pkg enable <id>`.
#
# Needs wasm-tools and Rust's wasm32-unknown-unknown std + wasm-ld (Fedora:
# rust-std-static-wasm32-unknown-unknown lld). Unpacked copies, as for
# crates/plugin-runtime/tests/run.sh: SWR_WASM_TOOLS, SWR_WASM_SYSROOT, SWR_WASM_LD, SWR_WASM_LD_LIBS.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
crate="$(cd "${1:-$root/sdk/examples/wasm-hello}" && pwd)"
out="${2:-$root/build/plugin-pkg}"
mkdir -p "$out"
wasm_tools="${SWR_WASM_TOOLS:-wasm-tools}"
id="$(sed -n 's/^ *"id": *"\([^"]*\)".*/\1/p' "$crate/manifest.json" | head -1)"
[ -n "$id" ] || { echo "no id in $crate/manifest.json" >&2; exit 1; }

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
RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
    --manifest-path "$crate/Cargo.toml" --target-dir "$out/target"
name="$(sed -n 's/^name *= *"\([^"]*\)".*/\1/p' "$crate/Cargo.toml" | head -1 | tr - _)"
pkg="$out/$id"
rm -rf "$pkg"
mkdir -p "$pkg"
"$wasm_tools" component new "$out/target/wasm32-unknown-unknown/release/$name.wasm" -o "$pkg/shell.wasm"
"$wasm_tools" validate "$pkg/shell.wasm"
cp "$crate/manifest.json" "$pkg/"
[ -d "$crate/assets" ] && cp -r "$crate/assets" "$pkg/"
echo "$pkg"
