#!/usr/bin/env bash
# Builds the music package (dev.stillwater.music: app.wasm + manifest):
#   packages/music/build.sh [OUT_DIR]         default build/plugin-pkg; lands in OUT_DIR/<id>/
# install.sh installs it with put_preinstalled to $PREFIX/share/stillwater/preinstalled/ (enabled by
# default; Settings > Plugins can turn it off). Also packs OUT_DIR/Music.swapp (docs/plugins.md
# "Package images").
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
id="dev.stillwater.music"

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
for part in app; do
    RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
        --manifest-path "$here/$part/Cargo.toml" --target-dir "$out/target-music"
    "$wasm_tools" component new "$out/target-music/wasm32-unknown-unknown/release/music_$part.wasm" -o "$pkg.tmp/$part.wasm"
    "$wasm_tools" validate "$pkg.tmp/$part.wasm"
done
cp "$here/manifest.json" "$pkg.tmp/"
cp -r "$here/assets" "$pkg.tmp/"
rm -rf "$pkg"
mv "$pkg.tmp" "$pkg"
echo "$pkg"
pack="$(command -v stillwater-pkg || true)"
[ -x "$root/build/libs/plugins/stillwater-pkg" ] && pack="$root/build/libs/plugins/stillwater-pkg"
if [ -n "$pack" ]; then
    "$pack" pack "$pkg" "$out/Music.swapp" >/dev/null && echo "$out/Music.swapp"
fi
