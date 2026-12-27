#!/usr/bin/env bash
# The keyboard in all of Files (tools/files-neo/keyboard_focus.cpp), headless: Tab, Shift+Tab, F6, arrows, Enter,
# Space, Menu and Escape sent as real keys, and where the focus is read over the accessibility bus. Four sessions,
# three at a time: folder (the window's stops, the folded sidebar), menus (menus and dialogs), page (an item's page, its
# fields and terminal), more (the tree, Files' settings, the viewer). DARK=1. Pictures: /tmp/msc-fkeys-*/kb-*.png
#   [ONLY="folder menus page more"] scripts/probe/files_keyboard.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    for s in ${ONLY:-page folder menus more}; do
        KEYS_PART=$s "$here/scripts/headless-shell.sh" -s true -n "fkeys-$s" -t 75 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
        [ "$(jobs -rp | wc -l)" -lt 3 ] || wait -n
    done
    wait
    bad=0
    for s in ${ONLY:-page folder menus more}; do
        out="/tmp/msc-fkeys-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
export STILLWATER_A11Y_DEBUG=3000 PYTHONDONTWRITEBYTECODE=1
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
[ -z "${DARK:-}" ] || "$MSC_BIN" msg plugin dark on >/dev/null
d="$HOME/Docs"
mkdir -p "$d/Sub/Deep" "$d/Two"; echo in >"$d/Sub/in.txt"; echo hello >"$d/a.txt"; echo '# T' >"$d/b.md"; echo x >"$d/c.txt"
[ "$KEYS_PART" != more ] || python3 - "$d/z.png" <<'PNG'
import struct, sys, zlib
chunk = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
rows = b"".join(b"\0" + bytes(v for x in range(320) for v in (x * 255 // 320, y, 160)) for y in range(200))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 320, 200, 8, 2, 0, 0, 0)) +
                              chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
PNG
"$here/build/tools/files-neo/stillwater-files-neo" "$d" >"$HOME/app.log" 2>&1 &
sleep 2.5
python3 "$here/scripts/probe/files_keyboard.py" "$KEYS_PART" "$d" "$(dirname "$HOME")" && echo finished
"$MSC_BIN" msg quit
