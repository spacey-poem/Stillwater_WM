#!/usr/bin/env bash
# The clipboard history's recorder, headless (plugin/stillwater/parts/clipboard_part.*): what programs copy gets into
# history.json, newest first, each once; a burst ends with the last one; a password manager's secret doesn't; our own copy
# (the palette's) is named and on the clipboard; all that after a reload too. (What an entry becomes: clipboard_history_test.)
#   scripts/probe/clipboard.sh [PLUGIN.so]
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" clipboard 45 true "$@"
f="${XDG_DATA_HOME:-$HOME/.local/share}/MyShell/TelemetryService/clipboard/history.json"
run=/tmp/msc-clipboard
q() { "$core" msg plugin "$@"; }
tap() { "$core" msg key $1 0 >/dev/null; "$core" msg key $1 0 release >/dev/null; sleep 0.06; }
for i in $(seq 60); do q status >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1.5
all() { python3 -I - "$f" <<'P'
import json, sys
try: d = json.load(open(sys.argv[1]))
except OSError: sys.exit()
for e in d if isinstance(d, list) else next(v for v in d.values() if isinstance(v, list)): print(json.dumps(e))
P
}
wait_for() { for i in $(seq 40); do all | head -1 | grep -qF -- "$1" && break; sleep 0.2; done; all; }
wl-copy "harbour one"; has "a copy is in the history" 'harbour one' "$(wait_for 'harbour one')"
wl-copy "harbour two"; s="$(wait_for 'harbour two')"; has "the newer one first" 'harbour two' "$(head -1 <<<"$s")"; has "the older one kept" 'harbour one' "$s"
for i in 1 2 3 4 5 6; do wl-copy "burst $i"; done; has "a burst ends with the last" 'burst 6' "$(wait_for 'burst 6' | head -1)"
wl-copy "harbour one"; s="$(wait_for 'harbour one')"; has "copied again: first" 'harbour one' "$(head -1 <<<"$s")"; has "and once" '^1$' "$(grep -c 'harbour one' <<<"$s")"
python3 -I - "$XDG_RUNTIME_DIR/p.png" <<'P'
import struct, sys, zlib
c = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + c(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 2, 0, 0, 0)) + c(b"IDAT", zlib.compress((b"\0" + b"\x30\x60\x90" * 8) * 8)) + c(b"IEND", b""))
P
wl-copy --type image/png <"$XDG_RUNTIME_DIR/p.png"; has "a picture" 'image' "$(wait_for image | head -1)"
if wl-copy --help 2>&1 | grep -q -- --sensitive; then
    wl-copy --sensitive "hunter2 secret"; sleep 2; hasnt "a password manager's secret isn't" 'hunter2' "$(all)"
else echo "INFO this wl-copy can't mark a secret"; fi
q reload >/dev/null; sleep 2
wl-copy "after reload"; has "after a reload" 'after reload' "$(wait_for 'after reload' | head -1)"
tap 0xffeb; sleep 1; t="calc 12*12"; for ((i = 0; i < ${#t}; i++)); do tap $(printf '0x%x' "'${t:i:1}"); done
sleep 0.8; grim "$run/palette.png"; tap 0xff0d; sleep 1
s="$(wait_for 'stillwater.palette' | head -1)"; has "our own copy is named" 'stillwater\.palette' "$s"; has "and on the clipboard" '144' "$(timeout 2 wl-paste -n)"
echo "$s"; ls -a "$XDG_RUNTIME_DIR" | grep stillwater-clip; hasnt "nothing left behind" 'stillwater-clip-' "$(ls "$XDG_RUNTIME_DIR")"
echo finished
"$core" msg quit >/dev/null
