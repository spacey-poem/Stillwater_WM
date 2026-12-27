#!/usr/bin/env bash
# Builds a language pack: build-lang.sh PACK_DIR [OUT_DIR] -> OUT_DIR/<id> and OUT_DIR/<Name>.swlang.
# PACK_DIR has manifest.json, ui/ (the interface's texts), dict/ (words.aff, words.dic and their licence; not in
# a pack whose manifest lists its dictionary under "downloads") and data/
# (words.freq, fixes.txt, keyboard.json, rules.json; DATA: elsewhere). The program is every pack's:
# sdk/rust/stillwater-corrector/pack. Needs what sdk/scripts/build-app.sh does.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
here="$(cd "$1" && pwd)"
data="${DATA:-$here/data}"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/assets/ui"
cp "$here/manifest.json" "$stage/"
cp "$here"/ui/*.json "$stage/assets/ui/"
[ ! -d "$here/dict" ] || cp "$here"/dict/* "$stage/assets/"
cp "$data"/{fixes.txt,keyboard.json,rules.json} "$stage/assets/"
cp "$data/${FREQ:-words.freq}" "$stage/assets/words.freq"
find "$stage/assets" -type f -exec chmod 644 {} +
APP_DIR="$stage" "$root/sdk/scripts/build-app.sh" "$root/sdk/rust/stillwater-corrector/pack" "${2:-$root/build/plugin-pkg}"
