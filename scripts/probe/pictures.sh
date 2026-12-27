#!/usr/bin/env bash
# The pictures the shell shows are decoded by stillwater-pictures (crates/pictures, Rust), never in the shell, headless
# (glue/picture_program.*). A notification brings each: PNG, JPEG, WebP and SVG are seen, broken ones refused; icons go there too; it goes
# when nothing asks for a while and comes back. Then a stand-in for it: missing, dying, hanging, saying nonsense, a file that is too short or
# could shrink: that picture isn't there, the interface goes on, and the real one works again. And over a reload.
#   [SPLIT=1] scripts/probe/pictures.sh [PLUGIN.so]
here="$(cd "$(dirname "$0")/../.." && pwd)"
rig=/tmp/msc-pictures-rig
if [ -z "${MSC_BIN:-}" ]; then
    rm -rf "$rig"; mkdir -m 700 "$rig" || exit 1
    ln "$here/target/release/stillwater-core" "$rig/" 2>/dev/null || cp "$here/target/release/stillwater-core" "$rig/"
    ln -s "$here/target/release/stillwater-pictures" "$rig/"
    export MSC_CORE="$rig/stillwater-core"
    if [ -n "${SPLIT:-}" ]; then  # the interface's own process looks beside itself
        for f in stillwater-interface librelay.so; do cp "$here/build/split/$f" "$rig/"; done
        ln -s "$here/target/release/stillwater-capture" "$rig/"; export SPLIT_DIR="$rig"
    fi
fi
. "$here/scripts/probe/in_session.sh" pictures 100 "sleep 200" "$@"
run=/tmp/msc-pictures P="$rig/stillwater-pictures"
pics() { "$core" msg plugin pictures; }
n() { sed -E "s/.*$1 ([0-9]+).*/\1/" <<<"$(pics)"; }
python3 -I - "$rig" <<'PY'
import sys
from PIL import Image
d = sys.argv[1]
for i, (name, colour) in enumerate({"a.png": (255, 0, 200), "b.jpg": (255, 60, 0), "c.webp": (0, 220, 60), "e.png": (90, 0, 255), "f.png": (0, 255, 230), "g.png": (255, 240, 0)}.items()):
    Image.new("RGB", (300, 300), colour).save(f"{d}/{name}", **({"quality": 95} if name[0] == "b" else {"lossless": True} if name[0] == "c" else {}))
open(d + "/d.svg", "w").write('<svg xmlns="http://www.w3.org/2000/svg" width="90" height="90"><rect width="90" height="90" fill="#0a50ff"/></svg>')
good = open(d + "/a.png", "rb").read()
open(d + "/cut.png", "wb").write(good[:40]); open(d + "/junk.jpg", "wb").write(b"\xff\xd8\xff\xe0" + bytes(range(256)) * 9)
open(d + "/bomb.png", "wb").write(good[:16] + b"\x7f\xff\xff\xff" * 2 + good[24:])
for k in range(9): open(f"{d}/x{k}.png", "wb").write(good + bytes([k]))
PY
cat >"$rig/seen.py" <<'PY'
import sys
from PIL import Image
want = tuple(int(sys.argv[2][i:i + 2], 16) for i in (0, 2, 4))
print(sum(c for c, p in Image.open(sys.argv[1]).convert("RGB").getcolors(1 << 24) if max(abs(a - b) for a, b in zip(p, want)) < 14))
PY
note() { notify-send -t 3000 -h "string:image-path:$rig/$1" "$1" "a picture"; sleep "${2:-1}"; }
seen() { note "$1"; grim "$run/$1.shot.png"; local k; k=$(python3 -I "$rig/seen.py" "$run/$1.shot.png" "$2"); [ "$k" -gt 400 ] && echo "PASS $1 is seen" || echo "FAIL $1 is seen: $k px of it"; "$core" msg plugin notify clear >/dev/null 2>&1; }
refused() { local a; a=$(n refused); note "$1" "${3:-0.8}"; [ "$(n refused)" -gt "$a" ] && echo "PASS $2" || echo "FAIL $2: $(pics)"; }
for _ in $(seq 80); do pics 2>/dev/null | grep -q '^pictures' && break; sleep 0.25; done; sleep 3
o=$(pics); echo "$o"; has "none runs before it is needed" "programs$" "$o"
for d in "$run/home/.local/share/applications" "$run/data/applications"; do
    mkdir -p "$d"; printf '[Desktop Entry]\nType=Application\nName=Shape\nExec=true\nIcon=%s/d.svg\n' "$rig" >"$d/org.example.Shape.desktop"
done
sleep 1.5; "$here/build/probe/hosted_probe" 5 org.example.Shape@0 >/dev/null 2>&1 & sleep 4
has "an app's icon in the bar goes there" "asked [1-9]" "$(pics)"; grim "$run/icon.png"
k=$(python3 -I "$rig/seen.py" "$run/icon.png" 0a50ff); [ "$k" -gt 200 ] && echo "PASS and is seen" || echo "FAIL and is seen: $k px"; sleep 3
echo "--- what is good, what isn't"
seen a.png ff00c8; seen b.jpg ff3c00; seen c.webp 00dc3c; seen d.svg 0a50ff
refused cut.png "a cut file"; refused junk.jpg "junk"; refused bomb.png "one that promises too much"
has "it stands after those" "programs [0-9]+" "$(pics)"
echo "--- it in trouble"
fake() {
    printf '#!/usr/bin/python3 -I\nimport array, os, socket, time, fcntl\ns = socket.socket(fileno=0)\ndef give(line, size, seal):\n    f = os.memfd_create("x", 3); os.ftruncate(f, size)\n    if seal: fcntl.fcntl(f, 1033, 2)\n    s.sendmsg([line], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", [f]))])\ns.recvmsg(256, 64)\n%s\n' "$1" >"$rig/new"
    chmod 755 "$rig/new"; mv "$rig/new" "$P"; for p in $(sed 's/.*programs//' <<<"$(pics)"); do kill -9 "$p"; done; sleep 0.2
}
fake 'raise SystemExit'; refused x0.png "it dies"
fake 's.send(b"picture many few")'; refused x1.png "nonsense"
fake 'give(b"picture 4000 4000", 4096, 1)'; refused x2.png "a file that is too short"
fake 'give(b"picture 20 20", 4096, 0)'; refused x3.png "one that could shrink"
fake 's.send(b"picture 20 20")'; refused x4.png "no file"
fake 'time.sleep(60)'; refused x5.png "it hangs: given up" 2.5
rm "$P"; for p in $(sed 's/.*programs//' <<<"$(pics)"); do kill -9 "$p"; done; note x6.png
has "missing: the interface goes on" "generation" "$("$core" msg plugin status)"
ln -s "$here/target/release/stillwater-pictures" "$P"; sleep 1.5
seen e.png 5a00ff
kill -9 $(sed 's/.*programs//' <<<"$(pics)"); seen f.png 00ffe6
"$core" msg plugin reload >/dev/null; sleep 3; seen g.png fff000
for _ in $(seq 60); do pics | grep -q 'programs$' && break; sleep 0.5; done; has "at rest it goes" "programs$" "$(pics)"
c=$(pgrep -o -f "^$rig/stillwater-core"); left=$(for q in "$c" $(pgrep -P "$c"); do pgrep -P "$q" -f 'stillwater-pictures$'; done | xargs -r ps -o pid=,stat=,args= -p)
has "nobody left behind" "^$" "$left"
hasnt "the interface never fell" "panicked|stack backtrace" "$(cat "$run/core.log")"
grep -c "pictures:" "$run/core.log"
echo finished
"$core" msg quit >/dev/null
