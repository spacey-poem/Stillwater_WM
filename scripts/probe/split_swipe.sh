#!/usr/bin/env bash
# Swipes for split_count.sh, headless: between workspaces with three windows open, into the overview and
# back out, slowly and fast. It checks only that the session lives through it; the counting is the point.
#   scripts/probe/split_swipe.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/drive.sh" <<EOS
#!/bin/bash
m() { "\$MSC_BIN" msg "\$@" >/dev/null; }
sleep 2
for i in 1 2 3; do "$root/build/probe/window_probe" 40 & sleep 0.4; done
for steps in 60 20; do
    for d in "-700 0" "700 0" "0 -500" "0 500" "-700 0" "700 0"; do m swipe \$d 3 \$steps; sleep 0.8; done
done
"\$MSC_BIN" msg plugin tiles >"$tmp/tiles" && echo "PASS the session lives" || echo "FAIL the session is gone"
kill \$(jobs -p)
EOS
chmod +x "$tmp/drive.sh"
"$root/scripts/headless-shell.sh" -t 45 -s true -n split-swipe -p "$plugin" -- "$tmp/drive.sh" >/dev/null 2>&1 || true
grep -hE '^(PASS|FAIL)' /tmp/msc-split-swipe/extra.log || echo "FAIL nothing ran: /tmp/msc-split-swipe"
