#!/usr/bin/env bash
# Verifies Phase 1 & Phase 2 additions headless:
#   - http::send_cached, http::cache_bytes, http::clear_cache (disk cache hits vs server misses)
#   - media::set_stream_queue + lazy media:need-url + media::update_stream + gapless advance + MPRIS
#   - controls::media_tile_selectable, controls::seek_slider, controls::toast painting
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
app="$root/build/tools/app-host/stillwater-app"
wasm="$root/build/plugin-runtime-test/app.wasm"
for f in "$app" "$wasm" "$plugin"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
command -v ffmpeg >/dev/null || { echo "no ffmpeg" >&2; exit 1; }

seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

ffmpeg -nostdin -loglevel error -y -f lavfi -i "sine=frequency=440:duration=4" "$seed/t1.mp3"
ffmpeg -nostdin -loglevel error -y -f lavfi -i "sine=frequency=660:duration=4" "$seed/t2.mp3"
ffmpeg -nostdin -loglevel error -y -f lavfi -i "color=c=0x4488cc:s=128x128" -frames:v 1 "$seed/cover.png"

pkg="$seed/dev.stillwater.apptest"
mkdir -p "$pkg"
cp "$wasm" "$pkg/app.wasm"
cat >"$pkg/manifest.json" <<'EOF'
{
  "id": "dev.stillwater.apptest",
  "name": "Stream test",
  "version": "0.1.0",
  "sdk": "1",
  "parts": { "app": "app.wasm" },
  "permissions": ["net", "media"],
  "net": ["http://127.0.0.1:18767"],
  "contributes": {
    "apps": [
      { "id": "notes", "title": "Stream test", "icon": "music_note",
        "windows": [ { "id": "main", "kind": "window", "size": [720, 480], "minSize": [320, 240] } ] }
    ]
  }
}
EOF

cat >"$seed/server.py" <<EOS
import http.server, os, socketserver
hits = {"cache": 0, "t1": 0, "t2": 0}
class H(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send_bytes(self, code, data, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def do_GET(self):
        if self.path == "/cached.txt":
            hits["cache"] += 1
            self.send_bytes(200, f"cached-payload-{hits['cache']}".encode(), "text/plain")
        elif self.path == "/t1.mp3":
            hits["t1"] += 1
            self.send_bytes(200, open("$seed/t1.mp3", "rb").read(), "audio/mpeg")
        elif self.path == "/t2.mp3":
            hits["t2"] += 1
            self.send_bytes(200, open("$seed/t2.mp3", "rb").read(), "audio/mpeg")
        elif self.path == "/cover.png":
            self.send_bytes(200, open("$seed/cover.png", "rb").read(), "image/png")
        elif self.path == "/hits":
            self.send_bytes(200, f"cache={hits['cache']} t1={hits['t1']} t2={hits['t2']}".encode(), "text/plain")
        else:
            self.send_bytes(404, b"nope", "text/plain")
class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True
S(("127.0.0.1", 18767), H).serve_forever()
EOS

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -euo pipefail
run=/tmp/msc-plugin-stream
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$cfg/stillwater" "\$HOME/.local/share/stillwater/plugins"
cp -r "$pkg" "\$HOME/.local/share/stillwater/plugins/"
printf '{"enabled": {"dev.stillwater.apptest": {"permissions": ["net", "media"], "net": ["http://127.0.0.1:18767"]}}}\n' >"\$cfg/stillwater/plugins.json"

python3 "$seed/server.py" & srv=\$!
trap 'kill \$srv 2>/dev/null || true' EXIT
export STILLWATER_MEDIA_AO=null
sleep 4
: >"\$run/app.log"

"$app" dev.stillwater.apptest notes ui-test >>"\$run/app.log" 2>&1 &
sleep 3

# 1. HTTP disk cache
"$app" dev.stillwater.apptest notes http-cached http://127.0.0.1:18767/cached.txt 120 >>"\$run/app.log" 2>&1
sleep 1
"$app" dev.stillwater.apptest notes http-cached http://127.0.0.1:18767/cached.txt 120 >>"\$run/app.log" 2>&1
sleep 1
"$app" dev.stillwater.apptest notes http-cached size >>"\$run/app.log" 2>&1
sleep 0.5
hits_after_cache=\$(curl -s http://127.0.0.1:18767/hits)
"$app" dev.stillwater.apptest notes http-cached clear >>"\$run/app.log" 2>&1
sleep 0.5

# 2. Streaming queue + lazy media:need-url + gapless advance + MPRIS
"$app" dev.stillwater.apptest notes stream http://127.0.0.1:18767/t1.mp3 http://127.0.0.1:18767/t2.mp3 http://127.0.0.1:18767/cover.png >>"\$run/app.log" 2>&1
sleep 2
bus=org.mpris.MediaPlayer2.sw_dev_stillwater_apptest
status1=\$(busctl --user get-property \$bus /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player PlaybackStatus 2>&1)
meta1=\$(busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Metadata 2>&1)
sleep 4.5
meta2=\$(busctl --user --json=short get-property \$bus /org/mpris/MediaPlayer2 org.mpris.MediaPlayer2.Player Metadata 2>&1)
hits_end=\$(curl -s http://127.0.0.1:18767/hits)

{
  echo "hits_after_cache: \$hits_after_cache"
  echo "status1: \$status1"
  echo "meta1: \$meta1"
  echo "meta2: \$meta2"
  echo "hits_end: \$hits_end"
  echo "--- app.log ---"
  cat "\$run/app.log"
} >"\$run/answers.txt"
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-plugin-stream
STILLWATER_APP_BIN="$app" "$root/scripts/headless-shell.sh" -t 55 -s true -p "$plugin" -n plugin-stream -C "$seed" -- "bash $seed/drive.sh"
cat /tmp/msc-plugin-stream/answers.txt
