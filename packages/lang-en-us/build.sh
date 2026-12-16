#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${1:-$root/build/plugin-pkg}"
pkg="$out/dev.stillwater.lang.en-us"
mkdir -p "$pkg/ui" "$pkg/ac"
cp "$here/manifest.json" "$pkg/manifest.json"
cp "$here/ui/en_US.json" "$pkg/ui/en_US.json"
cp "$here/ac/keyboard.json" "$pkg/ac/keyboard.json"

pack="$(command -v stillwater-pkg || true)"
[ -x "$root/build/libs/plugins/stillwater-pkg" ] && pack="$root/build/libs/plugins/stillwater-pkg"
if [ -n "$pack" ]; then
    "$pack" pack "$pkg" "$out/EnglishUS.swlang"
fi
