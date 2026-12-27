#!/usr/bin/env bash
# Confined packages, headless (docs/plugins.md "Connected and confined packages"): Driftdock
# (sdk/examples/layout-bar, desktop.read) is told app ids and titles; with the scope taken back it stays
# confined and is told none; with "net" in its manifest too it doesn't run, and no image of it is
# packed. Prints ok/FAIL lines; about 45 s.
#   scripts/probe/plugin_confined.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
dock="$root/build/plugin-pkg/dev.example.driftdock"
[ -f "$dock/shell.wasm" ] || { echo "no $dock (sdk/examples/layout-bar/build.sh build/plugin-pkg)" >&2; exit 1; }
[ -x "$root/build/probe/window_probe" ] || { echo "no build/probe/window_probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
out=/tmp/msc-confined
rm -rf "$out"

cat >"$seed/edit.py" <<'PY'
import json, sys
what, path = sys.argv[1:]
j = json.load(open(path))
if what == "revoke":
    j["enabled"]["dev.example.driftdock"]["permissions"] = []
else:
    j["permissions"], j["net"] = ["desktop.read", "net"], ["api.example.com"]
json.dump(j, open(path, "w"))
PY
cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
q() { "\$MSC_BIN" msg plugin "\$@"; }
check() { if grep -q "\$2" <<<"\$3"; then echo "ok   \$1"; else echo "FAIL \$1: \$3"; fi; }
id=dev.example.driftdock
plugins="\${XDG_DATA_HOME:-\$HOME/.local/share}/stillwater/plugins"
mkdir -p "\$plugins"; cp -r "$dock" "\$plugins/"
for i in \$(seq 40); do q pkg list 2>/dev/null | grep -q \$id && break; sleep 0.5; done
{
q pkg enable \$id >/dev/null
PROBE_APP_ID=probe.app1 PROBE_TITLE="Secret title" $root/build/probe/window_probe 60 >/dev/null 2>&1 &
sleep 2
q barstyle ext-dev-example-driftdock-dock >/dev/null; sleep 2
check "granted: confined" "driftdock.*running (confined)" "\$(q pkg list)"
check "granted: app id and title" "probe.app1|Secret title" "\$(q pkg run \$id/slots)"
list=\$(find "\$HOME" "\${XDG_CONFIG_HOME:-\$HOME/.config}" -name plugins.json -path '*stillwater*' 2>/dev/null | head -1)
echo "     \$list"
q pkg disable \$id >/dev/null; sleep 0.5; q pkg enable \$id >/dev/null; sleep 0.5
python3 "$seed/edit.py" revoke "\$list"; sleep 3
q barstyle ext-dev-example-driftdock-dock >/dev/null; sleep 2
check "taken back: no permissions" "permissions:\\s*\$" "\$(q pkg info \$id | grep permissions)"
check "taken back: still confined" "driftdock.*running (confined)" "\$(q pkg list)"
r=\$(q pkg run \$id/slots)
check "taken back: slots still there" "app#" "\$r"
if grep -q "probe.app1\|Secret" <<<"\$r"; then echo "FAIL taken back: still named: \$r"; else echo "ok   taken back: no app id or title"; fi
python3 "$seed/edit.py" both "\$plugins/\$id/manifest.json"; rm -f "\$plugins/\$id/SIGNATURE"
q pkg disable \$id >/dev/null; sleep 0.5; q pkg enable \$id >/dev/null; sleep 0.5
check "desktop.read and net: refused" "driftdock.*stopped: it asks to see your desktop (desktop.read).*(net)" "\$(q pkg list)"
check "desktop.read and net: not packed" "it asks to see your desktop" "\$($root/build/libs/plugins/stillwater-pkg pack "\$plugins/\$id" "$seed/x.swplugin" 2>&1)"
} >$out/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"
mkdir -p "$out"
"$root/scripts/headless-shell.sh" -t 50 -s true -p "$plugin" -n confined -C "$seed" -- "bash $seed/drive.sh" >"$out/run.log" 2>&1 || true
cat "$out/answers.txt"
! grep -q FAIL "$out/answers.txt" && grep -q "not packed" "$out/answers.txt"
