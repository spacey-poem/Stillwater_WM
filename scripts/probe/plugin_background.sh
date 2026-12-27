#!/usr/bin/env bash
# Background apps, headless (docs/plugins.md "Background apps"): Weathervane (sdk/examples/weathervane), an
# app part only, fetches from a server here, publishes a weather feed and quits; Driftdock (confined,
# feeds.read) reads it. Checks the interval run and the next one, the reading that outlives the process,
# then "run": "always": kept, the person's window over it, a reload of the interface layer, restarted after a
# kill, the permission taken back, the package off; and an app that tries to open a window from the background. Prints ok/FAIL lines; about 60 s.
#   scripts/probe/plugin_background.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
dock="$root/build/plugin-pkg/dev.example.driftdock"
vane="$root/build/plugin-pkg/dev.example.weathervane"
wasm="$root/build/plugin-runtime-test/app.wasm"
[ -f "$wasm" ] || { echo "no $wasm (crates/plugin-runtime/tests/run.sh)" >&2; exit 1; }
[ -x "$app" ] || { echo "no $app (make -C build stillwater-app)" >&2; exit 1; }
[ -f "$dock/shell.wasm" ] && [ -f "$vane/app.wasm" ] ||
    { echo "no $dock or $vane (sdk/examples/{layout-bar,weathervane}/build.sh build/plugin-pkg)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
out=/tmp/msc-background
rm -rf "$out"
mkdir -p "$out"

# The sample with this probe's server, and its settings pointing there.
cp -r "$vane" "$seed/vane"
rm -f "$seed/vane/SIGNATURE"  # its manifest is changed below
python3 - "$seed" <<'EOF2'
import json, sys
p = sys.argv[1] + "/vane/manifest.json"
m = json.load(open(p))
m["net"] = ["http://localhost:18767"]
for s in m["settings"]:
    if s["key"] == "server": s["default"] = "http://localhost:18767"
    if s["key"] == "every-seconds": s["default"] = 2
json.dump(m, open(p, "w"))
m["background"] = {"run": "always"}
json.dump(m, open(sys.argv[1] + "/always.json", "w"))
EOF2
# The runtime test's app opens its window at every activate.
mkdir "$seed/pushy"
cp "$wasm" "$seed/pushy/app.wasm"
cat >"$seed/pushy/manifest.json" <<'EOF2'
{ "id": "dev.example.pushy", "name": "Pushy", "version": "1", "sdk": "1", "parts": { "app": "app.wasm" },
  "permissions": ["background"], "background": { "run": "always" },
  "contributes": { "apps": [ { "id": "notes", "title": "Pushy", "windows": [ { "id": "main", "size": [300, 200] } ] } ] } }
EOF2
cat >"$seed/server.py" <<'EOF2'
import http.server
n = 0
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def do_GET(self):
        global n
        n += 1
        b = ('{"current_units":{"temperature_2m":"C"},"current":{"time":"t","temperature_2m":%d.5,'
             '"relative_humidity_2m":60,"is_day":1,"weather_code":61}}' % n).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)
http.server.HTTPServer(("127.0.0.1", 18767), H).serve_forever()
EOF2

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
python3 "$seed/server.py" & server=\$!
trap 'kill \$server' EXIT
q() { "\$MSC_BIN" msg plugin "\$@"; }
check() { if grep -q -- "\$2" <<<"\$3"; then echo "ok   \$1"; else echo "FAIL \$1: \$3"; fi; }
r=dev.example.driftdock p=dev.example.weathervane
feeds() { q pkg run \$r/feeds; }
info() { q pkg info \$p; }
# until TEXT COMMAND...: its answer once it has TEXT, or after 12 s
until_() { local t="\$1" a; shift; for _ in \$(seq 48); do a="\$("\$@")"; grep -q -- "\$t" <<<"\$a" && break; sleep 0.25; done; echo "\$a"; }
pid() { pgrep -u "\$(id -u)" -f "^$app --service \$p\$" | while read -r x; do
    tr '\0' '\n' <"/proc/\$x/environ" 2>/dev/null | grep -qx "XDG_RUNTIME_DIR=\$XDG_RUNTIME_DIR" && echo "\$x"; done; }
temp() { grep -o 'temperature=[0-9]*' <<<"\$1" | cut -d= -f2; }
plugins="\${XDG_DATA_HOME:-\$HOME/.local/share}/stillwater/plugins"
list="\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins.json"
mark="\$XDG_RUNTIME_DIR/stillwater/background/\$p"
file="\$XDG_RUNTIME_DIR/stillwater/feeds/\$p.json"
mkdir -p "\$plugins"; cp -r "$dock" "\$plugins/"; cp -r "$seed/vane" "\$plugins/\$p"; cp -r "$seed/pushy" "\$plugins/dev.example.pushy"
for i in \$(seq 40); do q pkg list 2>/dev/null | grep -q \$p && break; sleep 0.5; done
{
q pkg enable \$r >/dev/null
check "nothing yet" "feeds=0" "\$(feeds)"
q pkg enable \$p >/dev/null
a=\$(until_ "feeds=1" feeds)
check "interval: the bar reads what the app fetched" "weather\[\$p|Weathervane\]condition=rain,temperature=1.5,place=Berlin,humidity=60,night=false" "\$a"
i=\$(until_ "min, waiting" info)
check "interval: one run, ended by itself" "background: every 30 min, waiting, runs=1 last=0" "\$i"
check "interval: no process left" "^\$" "\$(pid)"
check "interval: its reading stays" "temperature=1.5" "\$(feeds)"
touch -d '31 minutes ago' "\$mark"
check "interval: the next run" "temperature=2.5" "\$(until_ temperature=2.5 feeds)"
q pkg disable \$p >/dev/null
check "off: the feed is gone" "feeds=0" "\$(until_ feeds=0 feeds)"
check "off: its file too" "gone" "\$([ -e "\$file" ] && echo there || echo gone)"
cp "$seed/always.json" "\$plugins/\$p/manifest.json"
q pkg enable \$p >/dev/null
b=\$(until_ "feeds=1" feeds)
one=\$(until_ "[0-9]" pid)
check "always: running" "background: always, running" "\$(info)"
check "always: it goes on reading" "temperature=\$((\$(temp "\$b") + 1))" "\$(until_ "temperature=\$((\$(temp "\$b") + 1))" feeds)"
"$app" \$p weathervane 2>/dev/null
wins() { "\$MSC_BIN" msg windows | grep -o "sw\.dev\.example\.[a-z]*\.[a-z]*" | sort -u; }
check "the person opens it: a window" "weathervane" "\$(until_ weathervane wins)"
check "the person opens it: the same process" "^\$one\$" "\$(pid)"
"\$MSC_BIN" msg plugin reload >/dev/null; sleep 7
check "reload: the same process" "^\$one\$" "\$(pid)"
check "reload: still its supervisor's" "background: always, running" "\$(info)"
kill -9 \$one
check "killed: its reading stays" "feeds=1" "\$(feeds)"
two=\$(until_ "[0-9]" pid)
check "killed: started again" "[0-9]" "\$two"
sed -i 's/, *"background"//; s/"background", *//' "\$list"
check "permission taken back: off" "background: off" "\$(until_ "background: off" info)"
check "permission taken back: no process" "^\$" "\$(until_ "^\$" pid)"
q pkg enable dev.example.pushy >/dev/null
check "a window from the background: refused" "always, running" "\$(until_ "always, running" q pkg info dev.example.pushy)"
sleep 1.5
check "a window from the background: none" "none" "\$(wins | grep pushy || echo none)"
"$app" dev.example.pushy notes 2>/dev/null
check "a window when the person opens it" "pushy" "\$(until_ pushy wins)"
q pkg disable \$p >/dev/null
check "off again" "feeds=0" "\$(until_ feeds=0 feeds)"
echo done
} >$out/answers.txt 2>&1
EOS
env STILLWATER_APP_BIN="$app" "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n background -C "$seed" -- "bash $seed/drive.sh" >"$out/run.log" 2>&1 || true
cat "$out/answers.txt"
! grep -q FAIL "$out/answers.txt" && grep -q '^done' "$out/answers.txt"
