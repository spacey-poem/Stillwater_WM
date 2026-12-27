#!/usr/bin/env bash
# Files' navigation tree (tools/files-neo/nav_tree.cpp), headless: it follows the folders on disk (new ones, arrows,
# removed ones, hidden ones), and files dragged by the pointer onto its rows and onto folder tiles are moved, or
# refused when the folder isn't writable. With user namespaces, two pretend removable drives under /media too (one
# read-only). Rows are found over the accessibility bus. PASS/FAIL lines; pictures and logs in /tmp/msc-ftree/.
#   scripts/probe/files_tree.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    "$here/scripts/headless-shell.sh" -s true -n ftree -t 90 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1
    out=/tmp/msc-ftree/extra.log
    grep -E '^(PASS|FAIL|SKIP) ' "$out"
    grep -qx finished "$out" || { echo "FAIL cut off: $out"; exit 1; }
    ! grep -q '^FAIL' "$out"
    exit
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
export STILLWATER_A11Y_DEBUG=3000 PYTHONDONTWRITEBYTECODE=1
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
d="$HOME/Docs"
mkdir -p "$d/Sub" "$d/Locked" "$d/Tile"; echo a >"$d/a.txt"; echo b >"$d/b.txt"; echo c >"$d/c.txt"
chmod 555 "$d/Locked"
files="$here/build/tools/files-neo/stillwater-files-neo"
# Removable drives without root: tmpfs under /media in a mount namespace of Files' own
ns=(unshare --user --map-current-user --keep-caps --mount)
drives=""
if "${ns[@]}" sh -c 'mount -t tmpfs none /media' 2>/dev/null; then
    drives=1
    "${ns[@]}" sh -c 'mount -t tmpfs none /media && mkdir /media/STICK /media/SEALED &&
        mount -t tmpfs none /media/STICK && mkdir /media/STICK/Photos && mount -t tmpfs none /media/SEALED &&
        mount -o remount,ro /media/SEALED && exec "$0" "$1"' "$files" "$d" >"$HOME/app.log" 2>&1 &
else
    "$files" "$d" >"$HOME/app.log" 2>&1 &
fi
sleep 2.5
python3 "$here/scripts/probe/files_tree.py" "$d" "$(dirname "$HOME")" "$drives" && echo finished
chmod 755 "$d/Locked"
"$MSC_BIN" msg quit
