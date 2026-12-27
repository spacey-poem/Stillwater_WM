#!/usr/bin/env bash
# Screenshots and recordings, headless: what the editor and the recorder hand to stillwater-capture (crates/capture/src/still.rs,
# record.rs; glue/screenshot_glue.cpp, screencast_glue.cpp) and what comes of it.
#   the screen: saved as the core itself draws it; a window: into its app's folder, a second one beside the first; a crop: those
#   pixels; what is drawn on it: there, and nowhere else; the clipboard; text recognition
#   a recording: its size, rate, length and picture; one over a reload; one with sound where there is none (said why); no ffmpeg
#   the program missing, hung, or naming a file outside the folder: said so, the interface goes on
# Pictures stay in /tmp/msc-screenshots/home.
#   [SPLIT=1] scripts/probe/screenshots.sh [PLUGIN.so]
here="$(cd "$(dirname "$0")/../.." && pwd)"
rig=/tmp/msc-screenshots-rig
if [ -z "${MSC_BIN:-}" ]; then
    rm -rf "$rig"; mkdir -m 700 "$rig" "$rig/shots" || exit 1
    ln "$here/target/release/stillwater-core" "$rig/" 2>/dev/null || cp "$here/target/release/stillwater-core" "$rig/"
    ln -s "$here/target/release/stillwater-capture" "$rig/"
    export MSC_CORE="$rig/stillwater-core" MYSHELL_CORE_HEADLESS_SHOTS="$rig/shots"
fi
. "$here/scripts/probe/in_session.sh" screenshots 100 "sleep 200" "$@"
run=/tmp/msc-screenshots
shot() { "$core" msg plugin shot "$@"; }
cast() { "$core" msg plugin cast "$@"; }
notes() { cat "$run/notes" 2>/dev/null; }
wait_for() { local what=$1; shift; for _ in $(seq 60); do o="$("$@")"; grep -qE -- "$what" <<<"$o" && break; sleep 0.25; done; echo "$o"; }
printf '#!/bin/sh\necho "$*" >>%s/notes\n' "$run" >"$run/bin/notify-send"; chmod +x "$run/bin/notify-send"
cat >"$rig/px.py" <<'P'
# same A B | part A B x y w h (B is that part of A) | drawn A B x y w h (they differ, only there) | like A B x y w h (B looks like that part of A)
import sys, numpy as np
from PIL import Image
what, a, b, *box = sys.argv[1:]
a, b = (np.asarray(Image.open(p).convert("RGB")).astype(int) for p in (a, b))
x, y, w, h = map(int, box or (0, 0, a.shape[1], a.shape[0]))
if what in ("part", "like"): a = a[y:y + h, x:x + w]
if a.shape != b.shape: sys.exit(print("sizes", a.shape, b.shape))
d = np.abs(a - b).max(2)
if what == "drawn":
    inside = (d[y:y + h, x:x + w] > 40).sum(); d[y:y + h, x:x + w] = 0
    print("yes" if inside > 200 and not d.any() else f"no: {inside} inside, {(d > 0).sum()} outside")
elif what == "like": print("yes" if d.mean() < 6 else f"no: {d.mean()} apart")
else: print("yes" if (d > 1).mean() < 0.0005 else f"no: {(d > 1).sum()} px apart")
P
px() { python3 -I "$rig/px.py" "$@" 2>&1; }
saved() { sed -n 's/^saved //p' <<<"$1"; }
for _ in $(seq 80); do shot 2>/dev/null | grep -q '^screenshot' && break; sleep 0.25; done
"$here/build/tools/settings/stillwater-settings" --page permissions >"$run/settings.log" 2>&1 &
sleep 5

echo "--- the screen"
"$core" msg pointer 5 5 >/dev/null; sleep 0.5
touch "$rig/shots/shot"; for _ in $(seq 20); do ls "$rig"/shots/*.png >/dev/null 2>&1 && break; sleep 0.1; done; sleep 0.3
shot screen >/dev/null; has "the screen in the editor" "editor open" "$(wait_for 'editor open' shot)"
o=$(shot save); has "saved under Desktop" "/Pictures/Screenshots/Desktop/[0-9_-]+\.png$" "$o"; S=$(saved "$o")
has "as the core draws it" "^yes" "$(px same "$(ls "$rig"/shots/*.png | head -1)" "$S")"
shot close >/dev/null; sleep 0.4

echo "--- a window"
o=$(shot window); echo "$o"; read -r W H <<<"$(sed -E 's/.*open ([0-9]+)x([0-9]+) .*/\1 \2/' <<<"$o")"
o=$(shot save); A=$(saved "$o"); has "in its app's folder" "/Screenshots/[A-Za-z][^/]*/[0-9_-]+\.png$" "$o"; hasnt "not Desktop's" "/Desktop/" "$o"
has "its size" "^$W $H$" "$(python3 -Ic 'import sys; from PIL import Image; print(*Image.open(sys.argv[1]).size)' "$A")"
o=$(shot save); B=$(saved "$o"); [ -n "$B" ] && [ "$A" != "$B" ] && echo "PASS a second one beside it" || echo "FAIL a second one beside it: $A $B"
has "the same picture" "^yes" "$(px same "$A" "$B")"
shot rect 200 150 500 300 >/dev/null; shot text 220 360 harbour lights >/dev/null
D=$(saved "$(shot save)"); has "what is drawn on it is there, and only there" "^yes" "$(px drawn "$A" "$D" 180 130 700 320)"
shot crop 100 80 640 400 >/dev/null; C=$(saved "$(shot save)")
has "a crop is that part, drawings too" "^yes" "$(px part "$D" "$C" 100 80 640 400)"
shot copy >/dev/null; timeout 3 wl-paste -t image/png >"$run/clip.png"; has "on the clipboard, the same" "^yes" "$(px same "$C" "$run/clip.png")"
shot crop 0 0 $W $H >/dev/null; shot ocr >/dev/null
has "its text is read" "ocr: .*[Pp]ermission" "$(wait_for '[Pp]ermission|ocr error' shot | tr '\n' ' ')"
shot close >/dev/null; sleep 0.4

echo "--- recordings"
o=$(wait_for 'encoder [a-z]' cast); has "an encoder" "encoder (libx264|libopenh264|h264_vaapi|mpeg4)" "$o"
grim -g "220,120 600x320" "$run/region.png"; cast begin >/dev/null; cast region 200 100 640 360 >/dev/null
cast record >/dev/null; sleep 4; o=$(cast); has "it says its file" "recording .* file /.*/Screencasts/[^/]+/[0-9_-]+\.mp4" "$o"
cast stop >/dev/null; has "it is told" "Recording saved" "$(wait_for 'Recording' notes)"
V=$(sed -n 's/.*Recording saved //p' "$run/notes" | tail -1)
probe() { ffprobe -v error -select_streams v -show_entries stream=codec_name,width,height,avg_frame_rate:format=duration -of csv=p=0 "$1" | tr '\n' ' '; }
o=$(probe "$V"); echo "$V: $o"; has "640x360, 30 a second" ",640,360,30/1" "$o"; has "as long as it took" " [34]\.[0-9]+ $" "$o"
ffmpeg -v error -y -ss 2 -i "$V" -frames:v 1 -vf crop=600:320:20:20 "$run/frame.png"; has "with what was on the screen" "^yes" "$(px like "$run/region.png" "$run/frame.png")"
: >"$run/notes"; cast begin >/dev/null; cast region 200 100 641 361 >/dev/null; cast record >/dev/null; sleep 1.5
"$core" msg plugin reload >/dev/null; sleep 3; has "over a reload it goes on" "recording .* file /" "$(wait_for 'recording' cast)"
cast stop >/dev/null; has "and is saved" "Recording saved" "$(wait_for 'Recording' notes)"
V=$(sed -n 's/.*Recording saved //p' "$run/notes" | tail -1); o=$(probe "$V"); echo "$o"; has "whole, an odd size made even" ",642,362,30/1 [3-9]\." "$o"
: >"$run/notes"; cast begin >/dev/null; cast region 200 100 640 360 >/dev/null; has "sound asked for" " audio" "$(cast audio)"; cast record >/dev/null; sleep 2; cast stop >/dev/null
has "no sound here: said why" "Recording failed .*[a-z]" "$(wait_for 'Recording' notes)"; notes
P="$rig/stillwater-capture"; mkdir "$rig/v"
has "no ffmpeg: said so" "failed ffmpeg is not installed" "$(PATH=/nonexistent "$P" record libx264 64 64 30 0 "$rig/v" now x </dev/null)"
has "and no file left" "^$" "$(find "$rig/v" -type f)"
has "no encoder then" "^1$" "$(PATH=/nonexistent "$P" encoders >/dev/null; echo $?)"

if [ "${MSC_SPLIT:-0}" != 1 ]; then
echo "--- its program in trouble"
fake() { printf '#!/usr/bin/python3 -I\nimport socket, time\ns = socket.socket(fileno=0); s.recvmsg(16384, 64)\n%s\n' "$1" >"$rig/new"; chmod 755 "$rig/new"; mv "$rig/new" "$P"; }
shot window >/dev/null
rm "$P"; has "missing" "^not saved" "$(shot save)"
fake 's.send(b"saved ../../../evil.png")'; has "a file outside the folder" "^not saved" "$(shot save)"
fake 's.send(b"saved \xff\n/x")'; has "nonsense" "^not saved" "$(shot save)"
fake 's.send(b"copied"); time.sleep(1)'; shot copy >/dev/null; has "no picture with it" "editor open" "$(shot)"
fake 'time.sleep(60)'; has "it doesn't answer" "^not saved" "$(shot save)"
fi
hasnt "the interface never fell" "panicked|crash" "$(grep -iE 'panicked|crash' "$run/core.log" | grep -v 'crash.log')"
has "nobody left behind" "^$" "$(pgrep -f "^ffmpeg .*$run" ; for p in $(command pgrep -x stillwater-capt); do [ "$(ps -o stat= -p $p)" = Z ] && echo "zombie $p"; done)"
echo finished
"$core" msg quit >/dev/null
