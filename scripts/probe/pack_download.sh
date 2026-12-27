#!/usr/bin/env bash
# What a language pack lists to download (docs/plugins.md "Downloads"), headless, on the German pack with a server of our own in
# place of the real one: Settings' card, Download with the right file, one that is another, one that isn't there, a way to an
# address without encryption, one into the local network, Cancel on the way, the update of a pack, Remove; and the daemon, which
# loads the pack afresh each time. PASS/FAIL lines; pictures in /tmp/msc-pack-download/.
#   scripts/probe/pack_download.sh [PLUGIN.so]
# Needs build/ with -DMYSHELL_DEV_OVERRIDES=ON, packages/lang-de-de/build.sh, packages/fetch-downloads.sh packages/lang-de-de, openssl.
set -u
here="$(cd "$(dirname "$0")/../.." && pwd)"
id=dev.stillwater.lang.de-de
if [ -z "${MSC_BIN:-}" ]; then
    for p in "build/plugin-pkg/$id/manifest.json" "build/pack-downloads/$id/dictionary/words.dic"; do
        [ -f "$here/$p" ] || { echo "no $p (packages/lang-de-de/build.sh, packages/fetch-downloads.sh packages/lang-de-de)" >&2; exit 1; }
    done
fi
. "$here/scripts/probe/in_session.sh" pack-download 100 true "$@"
run=/tmp/msc-pack-download w="$XDG_RUNTIME_DIR/w"; mkdir -p "$w/www" "$w/system"
export XDG_DATA_HOME="$HOME/.local/share" STILLWATER_SYSTEM_PLUGINS="$w/system"
export MYSHELL_KIT_PARTIAL=0  # its partial repaints go wrong in a headless session: pictures would show old pieces
conf="$XDG_CONFIG_HOME/stillwater"; mkdir -p "$conf"
m() { "$core" msg "$@"; }

# The server, by a certificate of its own. `mode` says what it does with the dictionary's larger file.
name=dictionaries.example.com
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=Probe CA" -keyout "$w/ca.key" -out "$w/ca.pem" 2>/dev/null
openssl req -newkey rsa:2048 -nodes -subj "/CN=$name" -keyout "$w/key.pem" -out "$w/req.pem" 2>/dev/null
printf 'subjectAltName=DNS:%s\nbasicConstraints=CA:FALSE\n' "$name" >"$w/ext"
openssl x509 -req -in "$w/req.pem" -CA "$w/ca.pem" -CAkey "$w/ca.key" -days 2 -extfile "$w/ext" -out "$w/cert.pem" 2>/dev/null
cp "$here/build/pack-downloads/$id/dictionary/"words.* "$w/www/"
cat >"$w/server.py" <<'PY'
import http.server, ssl, sys, time
w, name = sys.argv[1:3]
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        mode = open(w + "/mode").read().strip()
        print(self.path, mode, self.headers.get("User-Agent"), flush=True)
        big = self.path.endswith("words.dic")
        try:
            if big and mode == "missing": return self.send_error(404)
            if big and mode in ("plain", "moved"):
                self.send_response(302)
                self.send_header("Location", f"http://{name}:{port}/x/words.dic" if mode == "plain" else "/moved/words.dic")
                self.send_header("Content-Length", "0"); self.end_headers()
                if mode == "moved": open(w + "/mode", "w").write("ok")
                return
            data = open(w + "/www/" + self.path.rsplit("/", 1)[1], "rb").read()
            if big and mode == "other": data = data[:-1] + b"?"
            if big and mode == "longer": data += b"more"
            self.send_response(200); self.send_header("Content-Length", str(len(data))); self.end_headers()
            if big and mode == "cut": data = data[:len(data) // 2]
            for i in range(0, len(data), 65536):
                self.wfile.write(data[i:i + 65536])
                if mode == "slow": time.sleep(0.15)
        except OSError: pass
    def log_message(self, *a): pass
s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
port = s.server_address[1]
c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(w + "/cert.pem", w + "/key.pem")
s.handle_error = lambda *a: None  # one that turned away
s.socket = c.wrap_socket(s.socket, server_side=True)
open(w + "/port", "w").write(str(port))
s.serve_forever()
PY
echo slow >"$w/mode"
python3 "$w/server.py" "$w" "$name" >"$w/asked" 2>&1 & server=$!
for _ in $(seq 50); do [ -s "$w/port" ] && break; sleep 0.1; done
port="$(cat "$w/port")"
export STILLWATER_TEST_RESOLVE="$name:$port:127.0.0.1" STILLWATER_TEST_CA="$w/ca.pem" STILLWATER_TEST_LOCAL=1
cp -r "$here/build/plugin-pkg/$id" "$w/system/"; rm "$w/system/$id/SIGNATURE"
sed -i "s#https://raw.githubusercontent.com/[^\"]*\.\(aff\|dic\)#https://$name:$port/words.\1#" "$w/system/$id/manifest.json"
echo "{\"enabled\":{\"$id\":{\"permissions\":[]}}}" >"$conf/plugins.json"
echo "{\"activeInput\":\"$id/de-qwertz\"${LOCALE:+,\"uiLanguage\":\"$id/de_DE\"}}" >"$conf/languages.json"
"$here/build/tools/autocorrect/myshell-autocorrect" >"$w/daemon.log" 2>&1 & daemon=$!

at="$XDG_DATA_HOME/stillwater/plugin-downloads/$id"
nudge() { m pointer 5 300 >/dev/null; sleep 0.1; m pointer 6 301 >/dev/null; }
shot() { nudge; sleep 0.3; grim "$run/$1.png"; }
press() { m pointer $1 $2 >/dev/null; sleep 0.2; m pointer $1 $2 press >/dev/null; sleep 0.1; m pointer $1 $2 release >/dev/null; }
settings() { "$here/build/tools/settings/stillwater-settings" --page "plugins/$id" >>"$run/settings.log" 2>&1 & sp=$!; sleep 3.5; }
button() { press ${BUTTON:-1048 333}; }
ok() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1: $(ls -A "$at" "$at/dictionary" 2>&1 | tr '\n' ' ') $(tail -2 "$w/asked" | tr '\n' ' ')"; fi; }
till() { for _ in $(seq ${3:-40}); do eval "$2" && break; sleep 0.1; done; ok "$1" "$2"; }
loads() { grep -c 'loaded corrector' "$w/daemon.log"; }
whole() { cmp -s "$w/www/words.dic" "$at/dictionary/words.dic" && cmp -s "$w/www/words.aff" "$at/dictionary/words.aff"; }
asked() { grep -c "words.dic $1" "$w/asked"; }

for _ in $(seq 80); do m plugin ping >/dev/null 2>&1 && break; sleep 0.25; done; sleep 1
settings; shot offered
ok "nothing is fetched by itself" '[ ! -s "$w/asked" ] && [ ! -e "$at" ]'
till "the pack works without it" '[ $(loads) = 1 ]'
button; till "asked for: it comes" '[ $(asked slow) = 1 ]'; sleep 2; shot coming
button; sleep 1.5; ok "cancelled: nothing is kept" '[ ! -e "$at" ]'; shot cancelled
for mode in other longer cut missing plain; do
    echo $mode >"$w/mode"; button; till "$mode: tried" "[ \$(asked $mode) = 1 ]"; sleep 0.5
    ok "$mode: nothing is kept" '[ ! -e "$at" ]'; shot $mode
done
ok "never asked for without encryption" '! grep -q "/x/" "$w/asked"'
ok "the daemon had nothing to load again" '[ $(loads) = 1 ]'
echo moved >"$w/mode"; button; till "the right file, by a detour: kept" whole; shot kept
till "the daemon loads the pack with it" '[ $(loads) = 2 ]'
ok "a plain name for the program that asks" '! grep words "$w/asked" | grep -qv "StillwaterSettings/1.0$"'
# The pack's next version wants another file: the old one stays in use until it's there.
echo "# newer" >>"$w/www/words.aff"
sum="$(sha256sum "$w/www/words.aff" | cut -d' ' -f1)" size="$(stat -c %s "$w/www/words.aff")"
kill $sp; wait $sp 2>/dev/null
python3 - "$w/system/$id/manifest.json" "$sum" "$size" <<'PY'
import json, sys
m = json.load(open(sys.argv[1])); f = m["downloads"][0]["files"][0]; f["sha256"], f["size"] = sys.argv[2], int(sys.argv[3]); json.dump(m, open(sys.argv[1], "w"))
PY
settings; shot outdated
ok "an update waits for the person" '[ -s "$at/dictionary/words.aff" ] && ! whole'
button; till "updated" whole
till "and loaded" '[ $(loads) = 3 ]'
button; till "removed" '[ ! -e "$at/dictionary" ]'
till "and the pack goes on without" '[ $(loads) = 4 ]'
kill $sp; wait $sp 2>/dev/null
# A server that isn't who it says.
n=$(grep -c words "$w/asked"); STILLWATER_TEST_CA=/etc/hostname settings; button; sleep 1.5; shot stranger
ok "a server that can't prove who it is" '[ ! -e "$at/dictionary" ] && [ $(grep -c words "$w/asked") = $n ]'
kill $sp; wait $sp 2>/dev/null
# A name that leads to this computer.
unset STILLWATER_TEST_LOCAL; n=$(grep -c words "$w/asked"); settings; button; sleep 1.5; shot local
ok "an address of our own isn't asked" '[ $(grep -c words "$w/asked") = $n ] && [ ! -e "$at/dictionary" ]'
kill -0 $daemon && echo "PASS the daemon lived through it" || echo "FAIL the daemon ended"
kill $sp $daemon $server
cp "$w/daemon.log" "$w/asked" "$run/"
echo finished
"$core" msg quit
