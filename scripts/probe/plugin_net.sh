#!/usr/bin/env bash
# Network access (docs/plugins.md "Access"; WIT sdk/wit/http.wit), headless: the runtime test's app
# as dev.stillwater.apptest with the net permission. Its manifest lists "http://localhost:18765",
# "api.example.com", "http://127.0.0.1:18765" and four test names; plugins.json approves all but
# 127.0.0.1 (as if an update added it). A local server (python) answers on 127.0.0.1:18765. Each start with
# "http <METHOD|allowed|cancel> <url> [body] [Name:value]..." is handed to the running app, which logs
# the answer (app.log); a request's result comes to setting-changed("http:<id>") and is taken once.
# It checks: allowed() against the approved list; a GET; hosts and ports not on the list refused;
# a redirect inside the list followed, one out of it refused, a redirect loop stopped; an answer over
# 16 MiB refused; where a name may land (STILLWATER_TEST_RESOLVE pins test names to this computer or
# its local-network address): a lan: name on this computer refused, on the local network allowed, an
# internet name on the local network refused before connecting, a lan: https name let through; a
# POST with a header echoed; headers the host owns and a GET body refused; a cancelled request never
# told; the ninth request at once refused; Settings' Websites section and the consent card listing
# each host (screenshots). Answers in /tmp/msc-plugin-net/.
# BROKER=1: the same through a network broker of its own (docs/network.md; build/system), the names pinned at its dialer; answers
# in /tmp/msc-plugin-net-broker/, with what the broker logged. The app is confined then.
#   [BROKER=1] scripts/probe/plugin_net.sh [PLUGIN.so]
# Needs build/plugin-runtime-test/app.wasm (crates/plugin-runtime/tests/run.sh),
# build/tools/app-host/stillwater-app, build/tools/settings/stillwater-settings, python3.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/ext/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
settings="$root/build/tools/settings/stillwater-settings"
wasm="$root/build/plugin-runtime-test/app.wasm"
[ -x "$app" ] || { echo "no $app (ninja -C build stillwater-app)" >&2; exit 1; }
[ -f "$wasm" ] || { echo "no $wasm (crates/plugin-runtime/tests/run.sh)" >&2; exit 1; }
name=plugin-net${BROKER:+-broker}
port=18765; [ -n "${BROKER:-}" ] && port=18775
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
pkg="$seed/dev.stillwater.apptest"
mkdir -p "$pkg"
cp "$wasm" "$pkg/app.wasm"
cat >"$pkg/manifest.json" <<'EOF'
{
  "id": "dev.stillwater.apptest",
  "name": "App test",
  "version": "0.1.0",
  "sdk": "1",
  "parts": { "app": "app.wasm" },
  "permissions": ["net"],
  "net": ["http://localhost:18765", "api.example.com", "http://127.0.0.1:18765",
          "lan:http://own.example.test:18765", "lan:http://home.example.test:18765",
          "https://split.example.test:18765", "lan:https://split2.example.test:18765"],
  "contributes": {
    "apps": [
      { "id": "notes", "title": "Notes", "icon": "edit_note",
        "windows": [ { "id": "main", "kind": "popout", "size": [420, 520], "minSize": [300, 220] } ] }
    ]
  }
}
EOF
cat >"$seed/server.py" <<'EOF'
import http.server, socketserver, sys, time
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, code, body=b"", ctype="text/plain", extra=()):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in extra: self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD": self.wfile.write(body)
    def do_GET(self):
        p = self.path
        if p == "/hello.txt": self.send(200, b"hello from the local server")
        elif p == "/redir-ok": self.send(302, extra=[("Location", "/hello.txt")])
        elif p == "/redir-out": self.send(302, extra=[("Location", "https://example.com/")])
        elif p == "/redir-port": self.send(301, extra=[("Location", "http://localhost:18766/")])
        elif p == "/loop": self.send(302, extra=[("Location", "/loop")])
        elif p == "/big": self.send(200, b"x" * (17 << 20), "application/octet-stream")
        elif p == "/slow": time.sleep(4); self.send(200, b"slow")
        else: self.send(404, b"no such page")
    do_HEAD = do_GET
    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(n)
        self.send(201, b"got " + body + b" x-test=" + self.headers.get("X-Test", "").encode(), "application/json")
class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True
S(("0.0.0.0", 18765), H).serve_forever()
EOF

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-$name
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
h() { "$app" dev.stillwater.apptest notes http "\$@" >>\$run/app.log 2>&1; sleep 0.5; }
said() { grep -a "http " \$run/app.log | sed 's/^.*apptest[^ ]* //' | tail -\${1:-1}; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/.local/share/stillwater/plugins"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
printf '{"enabled": {"dev.stillwater.apptest": {"permissions": ["net"], "net": ["http://localhost:18765", "api.example.com", "lan:http://own.example.test:18765", "lan:http://home.example.test:18765", "https://split.example.test:18765", "lan:https://split2.example.test:18765"]}}}\n' >"\$cfg/stillwater/plugins.json"
# DNS as the address rules see it (tests only): own -> this computer; the others -> its local-network address.
lanip=\$(ip -4 -o addr show scope global | awk '{ sub("/.*", "", \$4); print \$4 }' | grep -E '^(10\.|192\.168\.|172\.(1[6-9]|2[0-9]|3[01])\.)' | head -1)
export STILLWATER_TEST_RESOLVE="own.example.test:18765:127.0.0.1,home.example.test:18765:\$lanip,split.example.test:18765:\$lanip,split2.example.test:18765:\$lanip"
if [ -n "${BROKER:-}" ]; then
    pins=()
    for p in \${STILLWATER_TEST_RESOLVE//,/ }; do pins+=(--pin "\${p%%:*}=\${p##*:}"); done
    unset STILLWATER_TEST_RESOLVE
    "$root/build/system/stillwater-net-dialer" --socket "$seed/dialer.sock" "\${pins[@]}" & dialer=\$!
    "$root/build/system/stillwater-netd" --socket "$seed/net.sock" --dialer "$seed/dialer.sock" --state "$seed" --managed "$seed/none" --storaged "$seed/none" 2>/dev/null & netd=\$!
    export STILLWATER_NET_SOCKET="$seed/net.sock"
fi
python3 "$seed/server.py" & srv=\$!
sleep 15
: >\$run/app.log
"$app" dev.stillwater.apptest notes >>\$run/app.log 2>&1 &
sleep 4
{
echo "--- allowed(): the approved list only (127.0.0.1 is listed but not approved)"
h allowed http://localhost:18765/x; said
h allowed https://api.example.com/v1; said
h allowed http://api.example.com/v1; said
h allowed http://127.0.0.1:18765/x; said
h allowed https://evil.example.com/; said
echo "--- a GET: the answer comes to setting-changed, taken once"
h GET http://localhost:18765/hello.txt; sleep 1; said 2
echo "--- not on the list: another port, another host, the unapproved one"
h GET http://localhost:18766/; said
h GET https://example.com/; said
h GET http://127.0.0.1:18765/hello.txt; said
echo "--- redirects: inside the list followed; out of it, to another port, and a loop: refused"
h GET http://localhost:18765/redir-ok; sleep 1; said 2
h GET http://localhost:18765/redir-out; sleep 1; said 2
h GET http://localhost:18765/redir-port; sleep 1; said 2
h GET http://localhost:18765/loop; sleep 1.5; said 2
echo "--- where a name may land (local-network address: \$lanip)"
echo "lan: name on this computer: refused before connecting"
h GET http://own.example.test:18765/hello.txt; sleep 1; said 2
echo "lan: name on the local network: allowed"
h GET http://home.example.test:18765/hello.txt; sleep 1; said 2
echo "internet name (no lan:) on the local network: refused before connecting (no TLS tried)"
h GET https://split.example.test:18765/hello.txt; sleep 1; said 2
echo "lan: https name on the local network: let through (then TLS fails: the server is plain HTTP)"
h GET https://split2.example.test:18765/hello.txt; sleep 1.5; said 2
echo "--- an answer over 16 MiB"
h GET http://localhost:18765/big; sleep 3; said 2
echo "--- a POST with a body and a header; HEAD; a 404"
h POST http://localhost:18765/echo hi X-Test:42; sleep 1; said 2
h HEAD http://localhost:18765/hello.txt; sleep 1; said 2
h GET http://localhost:18765/nope; sleep 1; said 2
echo "--- headers the host owns, a GET with a body, a method it doesn't know"
h GET http://localhost:18765/hello.txt "" Host:evil.example.com; said
h GET http://localhost:18765/hello.txt body; said
h TRACE http://localhost:18765/hello.txt; said
echo "--- cancelled: never told"
h GET http://localhost:18765/slow; said
id=\$(said | sed -n 's/.*sent id=\([0-9]*\).*/\1/p')
h cancel \$id; said
sleep 5
grep -a "http \$id ok" \$run/app.log || echo "(nothing told for \$id)"
echo "--- nine at once: the ninth refused"
for i in 1 2 3 4 5 6 7 8 9; do "$app" dev.stillwater.apptest notes http GET http://localhost:18765/slow >>\$run/app.log 2>&1 & sleep 0.05; done
sleep 2
said 9
sleep 6
echo "answered: \$(grep -a 'status=200 url=http://localhost:18765/slow' \$run/app.log | wc -l) (8 expected)"
"$settings" --page plugins/dev.stillwater.apptest >>\$run/settings.log 2>&1 & sp=\$!
sleep 4
} >>\$run/answers.txt 2>&1
shot settings
{
kill \$sp 2>/dev/null; sleep 1
echo "--- turned off, then its switch in Settings: the consent card lists each host"
printf '{"enabled": {}}\n' >"\$cfg/stillwater/plugins.json"
"$settings" --page plugins >>\$run/settings.log 2>&1 & sp=\$!
sleep 4
m pointer \${SW_X:-1069} \${SW_Y:-145}; sleep 0.3; m pointer \${SW_X:-1069} \${SW_Y:-145} press; sleep 0.1; m pointer \${SW_X:-1069} \${SW_Y:-145} release; sleep 1
} >>\$run/answers.txt 2>&1
shot consent
{
if [ -n "${BROKER:-}" ]; then
    echo "--- the broker's log"
    python3 -c 'import socket,json,sys
s=socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b"RECENT\n"); q=b""
while x:=s.recv(65536): q+=x
for r in reversed(json.loads(q)): print(r["who"], r["host"], r["port"], r["result"])' "$seed/net.sock" | sort | uniq -c
fi
kill \$sp \$srv \${netd:-} \${dialer:-} 2>/dev/null
echo "--- the app's lines"
grep -a "http " \$run/app.log | sed 's/^.*apptest[^ ]* //'
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

sed -i "s/18765/$port/g; s/18766/$((port + 1))/g" "$pkg/manifest.json" "$seed/server.py" "$seed/drive.sh"
rm -rf /tmp/msc-$name
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-$name/shots \
    "$root/scripts/headless-shell.sh" -t 140 -s true -p "$plugin" -n $name -C "$seed" -- "mkdir -p /tmp/msc-$name/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-$name/answers.txt"
