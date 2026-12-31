#!/usr/bin/env bash
# An update under a running session, headless: the session starts with an older plugin runtime (a copy of
# libstillwater_wasm.so whose canvas.draw-mesh has another name), so Tidebar can't load: Settings > Desktop
# still lists its bar and says so, once it was chosen. Then the runtime file is replaced, as install.sh does (by rename), and
# the interface layer reloads: Tidebar runs with no new session, and Settings offers Use. Last, Tidebar
# without what it asks for: the Plugins page says it waits. PASS/FAIL lines and pictures in /tmp/msc-rtupdate/.
#   scripts/probe/plugin_runtime_update.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
tidebar="$root/build/plugin-pkg/dev.example.tidebar"
runtime="$root/target/release/libstillwater_wasm.so"
[ -f "$tidebar/shell.wasm" ] || { echo "no $tidebar (packages/tidebar/build.sh)" >&2; exit 1; }
[ -f "$runtime" ] || { echo "no $runtime (cargo build --release -p stillwater-wasm)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
python3 - "$runtime" "$seed/libstillwater_wasm.so" <<'PY'
import sys
b = open(sys.argv[1], "rb").read()
assert b"draw-mesh" in b
open(sys.argv[2], "wb").write(b.replace(b"draw-mesh", b"draw-mosh"))
PY
chmod 755 "$seed/libstillwater_wasm.so"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
run=/tmp/msc-rtupdate
q() { "\$MSC_BIN" msg plugin "\$@"; }
has() { if grep -qE -- "\$2" <<<"\$3"; then echo "PASS \$1"; else echo "FAIL \$1: \$(head -c 700 <<<"\$3")"; fi; }
shot() { sleep 0.8; touch \$run/shots/shot; "\$MSC_BIN" msg pointer 5 5 >/dev/null; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
settings() { "$settings" --page "\$1" >>\$run/settings.log 2>&1 & sp=\$!; sleep 4; }
shut() { kill \$sp 2>/dev/null; wait \$sp 2>/dev/null; sleep 0.6; }
mkdir -p "\$HOME/.local/share/stillwater/plugins"
cp -r "$tidebar" "\$HOME/.local/share/stillwater/plugins/"
for i in \$(seq 40); do q pkg list 2>/dev/null | grep -q tidebar && break; sleep 0.5; done
q pkg enable dev.example.tidebar >/dev/null; sleep 1
q barstyle ext-dev-example-tidebar-tide >/dev/null; sleep 2  # (not loaded, so not known to be too new, until it is chosen)
has "the older runtime refuses it, in words" 'made for a newer Stillwater' "\$(q pkg log dev.example.tidebar)"
has "no style of it" '^0\$' "\$(q barstyle list | grep -c tidebar)"
settings desktop#pluginbars; shot 1-refused; shut
cp "$runtime" "$seed/new"; mv -f "$seed/new" "$seed/libstillwater_wasm.so"
q reload >/dev/null; for i in \$(seq 20); do sleep 0.5; q barstyle list 2>/dev/null | grep -q tidebar && break; done
has "after the update and a reload its style is there" 'ext-dev-example-tidebar-tide' "\$(q barstyle list)"
q barstyle ext-dev-example-tidebar-tide >/dev/null; sleep 2
has "and it draws" 'draws=true' "\$(q pkg run dev.example.tidebar/state)"
q barstyle bottombar >/dev/null; sleep 1
settings desktop#pluginbars; shot 2-offered; shut
q reload >/dev/null; sleep 2
has "the same file again: still there" 'ext-dev-example-tidebar-tide' "\$(q barstyle list)"
python3 - "\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins.json" <<'PY'
import json, sys
j = json.load(open(sys.argv[1])); j["enabled"]["dev.example.tidebar"]["permissions"] = []
json.dump(j, open(sys.argv[1], "w"))
PY
sleep 2; settings plugins; shot 3-waits; shut
EOS
rm -rf /tmp/msc-rtupdate; mkdir -p /tmp/msc-rtupdate
STILLWATER_WASM_LIB="$seed/libstillwater_wasm.so" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-rtupdate/shots \
    "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n rtupdate -- "mkdir -p /tmp/msc-rtupdate/shots; bash $seed/drive.sh > /tmp/msc-rtupdate/answers.txt 2>&1" >/tmp/msc-rtupdate/run.log 2>&1 || true
cat /tmp/msc-rtupdate/answers.txt
