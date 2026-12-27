#!/usr/bin/env bash
# What a pack's manifest lists to download (docs/plugins.md "Downloads"), fetched as Settings would and checked:
#   fetch-downloads.sh PACK_DIR [OUT_DIR]     -> OUT_DIR/<package id>/<download id>/<file>   (build/pack-downloads)
# For the tests and for lang-data.sh; what is there already and right isn't fetched again. No zip members.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
manifest="$(realpath "${1:?usage: fetch-downloads.sh PACK_DIR [OUT_DIR]}")/manifest.json"
out="${2:-$root/build/pack-downloads}"
python3 -I -c 'import json, sys
m = json.load(open(sys.argv[1]))
for d in m.get("downloads", []):
    for f in d["files"]: print(m["id"] + "/" + d["id"] + "/" + f["as"], f["sha256"], f["url"])' "$manifest" |
while read -r file sum url; do
    mkdir -p "$out/$(dirname "$file")"
    echo "$sum  $out/$file" | sha256sum -c >/dev/null 2>&1 && continue
    curl -fL --proto =https --proto-redir =https --retry 2 -sS -o "$out/$file.part" "$url"
    echo "$sum  $out/$file.part" | sha256sum -c --quiet || { rm "$out/$file.part"; exit 1; }
    mv "$out/$file.part" "$out/$file"
done
