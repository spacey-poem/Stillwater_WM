#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${1:-$here/out}"
pkg="$out/org.example.lang.starter"
rm -rf "$pkg"
mkdir -p "$pkg/ui" "$pkg/ac"
cp "$here/manifest.json" "$pkg/manifest.json"
cp "$here/ui/fr_FR.json" "$pkg/ui/fr_FR.json"
cp "$here/ac/fr.freq" "$pkg/ac/fr.freq"
cp "$here/ac/fixes.txt" "$pkg/ac/fixes.txt"
cp "$here/ac/keyboard.json" "$pkg/ac/keyboard.json"
cp "$here/ac/rules.json" "$pkg/ac/rules.json"

pack="$(command -v stillwater-pkg || true)"
[ -x "$root/build/libs/plugins/stillwater-pkg" ] && pack="$root/build/libs/plugins/stillwater-pkg"
if [ -n "$pack" ]; then
    "$pack" pack "$pkg" "$out/FrenchStarter.swlang"
fi
