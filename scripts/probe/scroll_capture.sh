#!/usr/bin/env bash
# Scroll capture, headless (glue/scroll_capture_glue.cpp, the core's window_probe.rs, libs/vision):
# scroll_probe windows (a sidebar and title band that stay, a panel with sticky bars that scrolls)
# captured with `msg plugin scrollcap app:scrollprobe X Y`; the PNG compared with the probe's own
# dump of its content, pixel for pixel.
#   a  light page, 2400 px: the whole of it (a last step that doesn't go the whole way)
#   b  dark page, a blinking caret (damage all the time): the whole of it, the caret's columns aside
#   c  the cap (1000 rows): stops there (plus the area's own still bottom rows, if any)
#   d  a point on the sidebar: "not scrollable here"
#   e  started 700 px down: it goes to the top first, the whole page, and back to 700 after
#   h  2D (PROBE_WIDE: sideways too), started at 200,300: the whole of it (the header above), back at 200,300
#   i  sideways only (no taller than its view): the whole width
#   f  cancel: `scrollcap cancel` stops it, nothing saved
#   g  a client that scales the scroll x12 (Chrome): calibrated, the whole page, no axis_stop (no fling), back at 0
# Answers in /tmp/msc-scroll-capture/answers.txt (PASS/FAIL lines).
#   scripts/probe/scroll_capture.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/scroll_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/compare.py" <<'EOP'
# compare.py PNG PPM [skip_x0 skip_x1]: the PNG equals the PPM (columns skip_x0..x1 left out)?
# SLACK_ROWS=N: the PNG may lack up to N of the PPM's last rows if they are plain (a margin the area's
# edge left out).
import struct, sys, zlib
def png(path):
    d = open(path, "rb").read(); i = 8; idat = b""; w = h = 0
    while i < len(d):
        n, t = struct.unpack(">I4s", d[i:i + 8]); c = d[i + 8:i + 8 + n]; i += 12 + n
        if t == b"IHDR": w, h = struct.unpack(">II", c[:8]); bpp = 4 if c[9] == 6 else 3
        elif t == b"IDAT": idat += c
    raw = zlib.decompress(idat); s = w * bpp; out = []; prev = bytearray(s); p = 0
    for _ in range(h):
        f = raw[p]; line = bytearray(raw[p + 1:p + 1 + s]); p += 1 + s
        for x in range(s):
            a = line[x - bpp] if x >= bpp else 0; b = prev[x]; cc = prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - cc), abs(a - cc), abs(a + b - 2 * cc)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else cc)) & 255
        out.append(bytes(line[k] for k in range(s) if k % bpp < 3)); prev = line
    return w, h, out
def ppm(path):
    d = open(path, "rb").read(); parts = d.split(b"\n", 3); w, h = map(int, parts[1].split())
    body = parts[3]; return w, h, [body[y * w * 3:(y + 1) * w * 3] for y in range(h)]
import os
gw, gh, g = png(sys.argv[1]); ww, wh, want = ppm(sys.argv[2])
slack = int(os.environ.get("SLACK_ROWS", "0"))
if gw == ww and wh - slack <= gh < wh and all(len(set(want[y][k:k + 3] for k in range(0, len(want[y]), 3))) == 1 for y in range(gh, wh)):
    want = want[:gh]; wh = gh
s0, s1 = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (0, 0)
if (gw, gh) != (ww, wh): print(f"size {gw}x{gh} want {ww}x{wh}"); sys.exit(1)
bad = sum(1 for y in range(gh) for x in range(gw) if not (s0 <= x < s1) and g[y][x * 3:x * 3 + 3] != want[y][x * 3:x * 3 + 3])
print(f"{gw}x{gh}, {bad} pixels differ"); sys.exit(1 if bad else 0)
EOP

cat >"$seed/drive.sh" <<EOS2
#!/bin/bash
set -u
run=/tmp/msc-scroll-capture
cap() { "\$MSC_BIN" msg plugin scrollcap "\$@"; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
# Waits for the capture to end; its result line in \$run/\$1.txt.
waitcap() { for i in \$(seq 1 150); do s=\$(cap status); case "\$s" in idle*) echo "\$s" >\$run/\$1.txt; return;; esac; sleep 0.2; done; echo "timeout" >\$run/\$1.txt; }
png() { sed -n 's/.*saved \(.*\.png\).*/\1/p' \$run/\$1.txt; }
probe() { local name=\$1; shift; env "\$@" PROBE_DUMP=\$run/\$name.ppm "$probe" 60 >\$run/\$name.log 2>&1 & sleep 2.5; }
done_probe() { pkill -f "$probe" ; sleep 1; }
sleep 14
{
echo "--- a. light, the whole page"
probe a PROBE_CONTENT=2400
cap app:scrollprobe 300 200 | tee \$run/a-start.txt
waitcap a; cat \$run/a.txt
check a-saved 'grep -q "saved .*the end" \$run/a.txt'
check a-pixels 'python3 $seed/compare.py "\$(png a)" \$run/a.ppm'
done_probe

echo "--- b. dark, a blinking caret"
probe b PROBE_CONTENT=1800 PROBE_DARK=1 PROBE_BLINK=1
cap app:scrollprobe 300 200 >/dev/null
waitcap b; cat \$run/b.txt
check b-saved 'grep -q "saved .*the end" \$run/b.txt'
check b-pixels 'python3 $seed/compare.py "\$(png b)" \$run/b.ppm 38 44'
done_probe

echo "--- c. the cap"
probe c PROBE_CONTENT=4000
cap app:scrollprobe 300 200 1000 >/dev/null
waitcap c; cat \$run/c.txt
check c-capped 'grep -qE "saved .*x10[0-9][0-9], the cap" \$run/c.txt'
done_probe

echo "--- d. the sidebar doesn't scroll"
probe d
cap app:scrollprobe 60 200 >/dev/null
waitcap d; cat \$run/d.txt
check d-not-scrollable 'grep -q "not scrollable here" \$run/d.txt'
done_probe

echo "--- e. started down the page"
probe e PROBE_CONTENT=2000 PROBE_START=0,700
cap app:scrollprobe 300 200 50000 >/dev/null
waitcap e; cat \$run/e.txt; sleep 1.5
check e-pixels 'grep -q "saved" \$run/e.txt && python3 $seed/compare.py "\$(png e)" \$run/e.ppm'
check e-restored '[ "\$(tail -1 \$run/e.log)" = "offset 700" ]'
done_probe

echo "--- h. 2D, started at 200,300"
probe h PROBE_CONTENT=1500 PROBE_WIDE=1400 PROBE_START=200,300
cap app:scrollprobe 300 200 >/dev/null
waitcap h; cat \$run/h.txt; sleep 2.5
check h-saved 'grep -q "saved .*the end" \$run/h.txt'
check h-pixels 'python3 $seed/compare.py "\$(png h)" \$run/h.ppm'
check h-mode 'grep -q "\"mode\":\"2d\"" "\$(png h | sed "s/png\$/json/")"'
check h-restored '[ "\$(tail -1 \$run/h.log)" = "offset 200,300" ]'
check h-no-stop '! grep -q "^stop" \$run/h.log'
done_probe

echo "--- i. sideways only"
probe i PROBE_CONTENT=1 PROBE_WIDE=1700 PROBE_GAIN=12
cap app:scrollprobe 300 200 >/dev/null
waitcap i; cat \$run/i.txt; sleep 2.5
check i-saved 'grep -q "saved .*x.*the end" \$run/i.txt'
check i-pixels 'SLACK_ROWS=2 python3 $seed/compare.py "\$(png i)" \$run/i.ppm'
check i-mode 'grep -q "\"mode\":\"sideways\"" "\$(png i | sed "s/png\$/json/")"'
check i-restored '[ "\$(tail -1 \$run/i.log)" = "offset 0,0" ]'
done_probe

echo "--- g. a client that scales the scroll (x12, as Chrome does): no fling"
probe g PROBE_CONTENT=2400 PROBE_GAIN=12
cap app:scrollprobe 300 200 >/dev/null
waitcap g; cat \$run/g.txt; sleep 1.5
check g-pixels 'grep -q "saved .*the end" \$run/g.txt && python3 $seed/compare.py "\$(png g)" \$run/g.ppm'
check g-no-stop '! grep -q "^stop" \$run/g.log'
check g-restored '[ "\$(tail -1 \$run/g.log)" = "offset 0" ]'
done_probe

echo "--- f. cancelled"
probe f PROBE_CONTENT=20000
cap app:scrollprobe 300 200 >/dev/null; sleep 1.5
"\$MSC_BIN" msg plugin scrollcap cancel >/dev/null
waitcap f; cat \$run/f.txt
check f-cancelled 'grep -q "cancelled, nothing saved" \$run/f.txt && ! grep -q "saved /" \$run/f.txt'
done_probe
} >\$run/answers.txt 2>&1
EOS2
chmod +x "$seed/drive.sh"
rm -rf /tmp/msc-scroll-capture; mkdir -p /tmp/msc-scroll-capture
MYSHELL_CORE_TEST_INPUT=1 "$root/scripts/headless-shell.sh" -t 170 -s true -p "$plugin" -n scroll-capture -C "$seed" -- "bash $seed/drive.sh" || true
echo "answers: /tmp/msc-scroll-capture/answers.txt"
grep -E "^(PASS|FAIL)" /tmp/msc-scroll-capture/answers.txt 2>/dev/null || true
