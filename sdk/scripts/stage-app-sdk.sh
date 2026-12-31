#!/usr/bin/env bash
# Stages the app SDK: what someone needs to build a Stillwater app (a WebAssembly package) with no
# Stillwater checkout, testing it on a machine where the WM is installed.
#   stage-app-sdk.sh DEST
# DEST/: README.md, VERSION, wit/ (the ABI), docs/apps.md, docs/lock-themes.md, scripts/build-app.sh,
#        examples/app-starter, examples/app-frames, examples/wasm-hello, examples/ime-starter, examples/lang-starter, examples/corrector-starter, examples/weathervane,
#        examples/mqtt with rust/stillwater-sockets (an app's own protocol),
#        examples/egui-popout, rust/stillwater-egui (egui in a plugin's surface), examples/bar-starter, examples/tidebar
#        (packages/tidebar's sources: a whole bar), examples/spatial-starter, examples/spatial (the built-in sound engine), skills/ (for coding agents: how to make a bar)
# Used by `make app-sdk` (a tarball of its own), stage-sdk.sh (inside the full SDK) and install.sh
# ($PREFIX/share/stillwater-sdk, so the WIT on a machine matches the WM installed there).
# Needs nothing built.
set -euo pipefail
sdk="$(cd "$(dirname "$0")/.." && pwd)"
dest="${1:?usage: stage-app-sdk.sh DEST}"
mkdir -p "$dest/wit" "$dest/docs" "$dest/scripts" "$dest/examples"
install -m644 "$sdk"/wit/*.wit "$dest/wit/"
install -m644 "$sdk/docs/apps.md" "$dest/docs/apps.md"
install -m644 "$sdk/../docs/lock-themes.md" "$dest/docs/lock-themes.md"
install -m755 "$sdk/scripts/build-app.sh" "$dest/scripts/build-app.sh"
[ -f "$dest/README.md" ] || install -m644 "$sdk/docs/APP-SDK-README.md" "$dest/README.md"
for ex in app-starter app-frames wasm-hello ime-starter lang-starter corrector-starter weathervane mqtt egui-popout bar-starter spatial-starter; do
    rm -rf "$dest/examples/$ex"
    mkdir -p "$dest/examples/$ex"
    (cd "$sdk/examples/$ex" && find . \( -name out -o -name target -o -name wit \) -prune -o -type f -print) |
        while read -r f; do install -Dm644 "$sdk/examples/$ex/$f" "$dest/examples/$ex/$f"; done
    [ -f "$dest/examples/$ex/build.sh" ] && chmod 755 "$dest/examples/$ex/build.sh"
done
# Tidebar, the full bar bar-starter's skill points to, and the built-in sound engine: their paths are the SDK's here.
for ex in tidebar spatial; do
    rm -rf "$dest/examples/$ex"
    (cd "$sdk/../packages/$ex" && find . \( -name out -o -name target -o -name wit \) -prune -o -type f -print) |
        while read -r f; do install -Dm644 "$sdk/../packages/$ex/$f" "$dest/examples/$ex/$f"; done
    sed -i 's|\.\./\.\./sdk/rust/|../../rust/|' "$dest/examples/$ex/Cargo.toml"
    sed -i -e 's|\.\./\.\./sdk/scripts/|../../scripts/|; s|\$here/\.\./\.\./build/plugin-pkg|$here/out|' \
        -e "s|^# Builds.*|# Builds $ex: ./build.sh [OUT_DIR]   (default ./out). To make your own of it, change its id first.|" "$dest/examples/$ex/build.sh"
    chmod 755 "$dest/examples/$ex/build.sh"
done
rm -rf "$dest/skills"
(cd "$sdk/skills" && find . -type f -print) | while read -r f; do install -Dm644 "$sdk/skills/$f" "$dest/skills/$f"; done
for crate in stillwater-egui stillwater-corrector stillwater-sockets; do
    rm -rf "$dest/rust/$crate"
    (cd "$sdk/rust/$crate" && find . \( -name target -o -name wit \) -prune -o -type f -print) |
        while read -r f; do install -Dm644 "$sdk/rust/$crate/$f" "$dest/rust/$crate/$f"; done
done
abi="$(sed -n 's/^package \(.*\);/\1/p' "$sdk/wit/worlds.wit")"
rev="$(git -C "$sdk" describe --always --dirty 2>/dev/null || echo unknown)"
printf '%s (built %s from %s)\n' "$abi" "$(date +%Y-%m-%d)" "$rev" >"$dest/VERSION"
