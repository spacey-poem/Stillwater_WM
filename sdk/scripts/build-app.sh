#!/usr/bin/env bash
# Builds a Stillwater app (or plugin) written in Rust into a package folder and a package image:
#   build-app.sh CRATE_DIR [OUT_DIR]          default OUT_DIR: CRATE_DIR/out
# CRATE_DIR holds Cargo.toml, manifest.json, src/ and optionally assets/. The crate's
# wit_bindgen::generate!({ path: "wit", ... }) finds the SDK's WIT through CRATE_DIR/wit, a link this
# script makes (left alone when CRATE_DIR/wit is a real folder).
# A package with parts.settings has that part's crate in CRATE_DIR/settings (its WIT path: "../wit").
# Out: OUT_DIR/<id>/ (manifest.json, app.wasm, shell.wasm, ime.wasm, corrector.wasm or spatial.wasm, assets/) and OUT_DIR/<Name>.swapp
# (.swplugin for a package without an app part), packed with stillwater-pkg.
#
# Needs: cargo with the wasm32-unknown-unknown target (rustup target add wasm32-unknown-unknown;
# Fedora: rust-std-static-wasm32-unknown-unknown lld), wasm-tools (cargo install wasm-tools), python3,
# and stillwater-pkg (installed with the WM). Unpacked toolchains instead: SWR_WASM_TOOLS,
# SWR_WASM_SYSROOT, SWR_WASM_LD, SWR_WASM_LD_LIBS.
# STILLWATER_WIT: another WIT folder (default: the SDK's own, ../wit from this script).
# FEATURES: the crate's cargo features to build with (none).
# APP_DIR: where manifest.json and assets/ are when not beside Cargo.toml (default CRATE_DIR).
set -euo pipefail
sdk="$(cd "$(dirname "$0")/.." && pwd)"
crate="$(cd "${1:?usage: build-app.sh CRATE_DIR [OUT_DIR]}" && pwd)"
out="${2:-$crate/out}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
wit="${STILLWATER_WIT:-$sdk/wit}"
[ -f "$wit/worlds.wit" ] || { echo "no WIT folder at $wit (set STILLWATER_WIT)" >&2; exit 1; }
wasm_tools="${SWR_WASM_TOOLS:-wasm-tools}"
command -v "$wasm_tools" >/dev/null || { echo "wasm-tools not found (cargo install wasm-tools, or set SWR_WASM_TOOLS)" >&2; exit 1; }
pkgsrc="$(cd "${APP_DIR:-$crate}" && pwd)"
[ -f "$crate/Cargo.toml" ] || { echo "no $crate/Cargo.toml" >&2; exit 1; }
[ -f "$pkgsrc/manifest.json" ] || { echo "no $pkgsrc/manifest.json" >&2; exit 1; }

# What the manifest and Cargo.toml say: id, name, version, the parts; the crate's library name.
read -r id name version part kind lib < <(python3 - "$crate" "$pkgsrc" <<'EOF'
import json, re, sys
d = sys.argv[1]
m = json.load(open(sys.argv[2] + "/manifest.json"))
parts = m.get("parts", {})
part = next((p for p in ("app", "shell", "ime", "corrector", "spatial") if p in parts), "")
if not part: sys.exit("manifest.json: no app, shell, ime, corrector or spatial part in \"parts\"")
toml = open(d + "/Cargo.toml").read()
lib = re.search(r'^\[lib\][^\[]*?^name\s*=\s*"([^"]+)"', toml, re.M | re.S) or re.search(r'^name\s*=\s*"([^"]+)"', toml, re.M)
name = re.sub(r"[^A-Za-z0-9._-]", "", m.get("name") or m["id"]) or m["id"]
kind = "swapp" if part == "app" else ("swlang" if part == "ime" or m.get("contributes", {}).get("languages") else "swplugin")
print(m["id"], name, m.get("version", "0"), part, kind, lib.group(1).replace("-", "_"))
EOF
)
file="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["parts"][sys.argv[2]])' "$pkgsrc/manifest.json" "$part")"

[ -e "$crate/wit" ] && [ ! -L "$crate/wit" ] || ln -sfn "$wit" "$crate/wit"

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

[ "$part" = spatial ] && flags+=(-C target-feature=+simd128)   # sound: four samples at once; every host has it

pkg="$out/$id"
rm -rf "$pkg.tmp"
mkdir -p "$pkg.tmp"
RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
    --manifest-path "$crate/Cargo.toml" --target-dir "$out/target" --features "${FEATURES:-}"
"$wasm_tools" component new "$out/target/wasm32-unknown-unknown/release/$lib.wasm" -o "$pkg.tmp/$file"
"$wasm_tools" validate "$pkg.tmp/$file"
# A settings part beside it (parts.settings: the pages it draws in Settings), a crate of its own in CRATE_DIR/settings.
setfile="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["parts"].get("settings", ""))' "$pkgsrc/manifest.json")"
if [ -n "$setfile" ]; then
    [ -f "$crate/settings/Cargo.toml" ] || { echo "manifest.json has parts.settings, but there is no $crate/settings/Cargo.toml" >&2; exit 1; }
    RUSTFLAGS="${flags[*]:-}" cargo build --release --target wasm32-unknown-unknown \
        --manifest-path "$crate/settings/Cargo.toml" --target-dir "$out/target"
    setlib="$(sed -n 's/^name *= *"\([^"]*\)".*/\1/p' "$crate/settings/Cargo.toml" | head -1 | tr - _)"
    "$wasm_tools" component new "$out/target/wasm32-unknown-unknown/release/$setlib.wasm" -o "$pkg.tmp/$setfile"
    "$wasm_tools" validate "$pkg.tmp/$setfile"
fi
cp "$pkgsrc/manifest.json" "$pkg.tmp/"
[ -d "$pkgsrc/assets" ] && cp -r "$pkgsrc/assets" "$pkg.tmp/"
rm -rf "$pkg"
mv "$pkg.tmp" "$pkg"
echo "$pkg"

pack="$(command -v stillwater-pkg || true)"
[ -x "$sdk/../build/libs/plugins/stillwater-pkg" ] && pack="$sdk/../build/libs/plugins/stillwater-pkg"   # inside a Stillwater checkout
if [ -z "$pack" ]; then
    echo "stillwater-pkg not found (it comes with the WM): built the package folder, not the image" >&2
    exit 0
fi
"$pack" pack "$pkg" "$out/$name.$kind" >/dev/null
# With a signing key (stillwater-pkg keygen) pack signed the image; the folder too, for development:
# a signed app's storage opens only for code signed by the same key.
"$pack" key >/dev/null 2>&1 && "$pack" sign "$pkg" >/dev/null
echo "$out/$name.$kind"
# An update is a higher "version": an image of the installed version is the same package to Files
# ("is installed already") and replaces nothing.
# (Only for an installed image: a development folder is replaced by copying over it.)
have="$("$pack" list 2>/dev/null | awk -v id="$id" '$1 == id && $NF ~ /\.sw(app|plugin)$/ { print $2; exit }' || true)"
if [ -n "$have" ] && [ "$have" = "$version" ]; then
    echo "note: $id $version is installed already. Opening this image from Files changes nothing:" >&2
    echo "      raise \"version\" in manifest.json for an update, or reinstall it in place with" >&2
    echo "      stillwater-app --install \"$out/$name.$kind\"" >&2
fi
