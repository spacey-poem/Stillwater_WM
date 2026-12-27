#!/usr/bin/env bash
# The screenshot editor's zoom, headless, on a tall picture (a scroll capture of scroll_probe, 1096x2400), in
# parallel sessions (1:1 and SCALES' others):
#   handles  the crop's corner dots are whole where the picture meets the stage's edge
#   zoom     Ctrl+wheel at the pointer (what is under it stays), the bar's buttons, + - 0 1
#   scroll   the wheel, Shift+wheel sideways, a middle-button drag
#   crop     a crop drawn zoomed in lands on the pixels under the pointer; dragged past the edge the picture
#            scrolls on, so the crop grows past the view; Save writes just that
# Pictures: fit.png, in.png, whole.png, crop.png in /tmp/msc-shot-zoom-<scale>/.
#   [SCALES="1 1.5"] scripts/probe/shot_zoom.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/scroll_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
cat >"$seed/drive.py" <<'EOP'
import os, re, socket, subprocess, sys, time, glob
run, probe, scale = sys.argv[1], sys.argv[2], float(sys.argv[3])
M = os.environ["MSC_BIN"]
from PIL import Image
def msg(*a): return subprocess.run([M, "msg", *map(str, a)], capture_output=True, text=True).stdout.strip()
def ed(*a): return msg("plugin", "shot", *a)
def check(name, ok, said=""): print(("PASS " if ok else "FAIL ") + name + ("" if ok else f" ({said})"), flush=True)
def at(x, y): msg("pointer", x, y); time.sleep(.05)
def press(x, y, b="press"): msg("pointer", x, y, b); time.sleep(.05)
def click(x, y): at(x, y); press(x, y); press(x, y, "release"); time.sleep(.15)
def key(code, up=None): msg("realkey", code, *([up] if up else [])); time.sleep(.08)
def state():
    s = ed(); n = lambda k: list(map(float, re.findall(r"[-\d]+", re.search(k + r" ([-\d]+,[-\d]+ \d+x\d+)", s)[1])))
    return dict(s=s, pct=int(re.search(r"zoom (\d+)%", s)[1]), pic=n("picture"), stage=n("stage"), crop=n("crop"), bar=n("zoombar"))
def shot(name):
    time.sleep(.5); open(run + "/shots/shot", "w").close()
    for _ in range(40):
        time.sleep(.1)
        g = glob.glob(run + "/shots/*.png")
        if g: break
    time.sleep(.3); os.rename(g[0], f"{run}/{name}.png")
    return Image.open(f"{run}/{name}.png").convert("RGB")
def image(st, x, y): k = st["pct"] / 100 / scale; return ((x - st["pic"][0]) / k, (y - st["pic"][1]) / k)

for _ in range(120):
    if ed().startswith("screenshot editor"): break
    time.sleep(.25)
time.sleep(1.5)
p = subprocess.Popen([probe, "80"], env={**os.environ, "PROBE_CONTENT": "2400", "PROBE_DUMP": run + "/a.ppm"}, stdout=subprocess.DEVNULL)
time.sleep(2)
cap = lambda *a: msg("plugin", "scrollcap", *a)
cap("ui", "pick"); at(420, 330); time.sleep(.3)
click(420, 330)
for _ in range(150):
    time.sleep(.2)
    if cap("status").startswith("idle"): break
time.sleep(.5)
if scale != 1:
    c = socket.socket(socket.AF_UNIX); c.connect(run + "/myshell-wm.sock"); c.sendall(f"HELLO test {os.getpid()}\nSET_SCALE {scale}\n".encode()); time.sleep(1.5); c.close()
ed("crop", 0, 0, 99999, 99999)
key(11); key(11)   # 0 twice: whole, then as it opened
s = state(); print(s["s"])
W, H = map(int, re.search(r"open (\d+)x(\d+)", s["s"]).groups())
at(5, 5)
for _ in range(80): msg("axis", -48, -120)
s = state(); sx, sy, sw, sh = s["stage"]; fit = s["pct"]
im = shot("fit"); px = lambda x, y: im.getpixel((round(x * scale), round(y * scale)))
# The top corners' dots: alike left and right of the corner, above and below it.
for name, cx in (("left", s["pic"][0]), ("right", s["pic"][0] + s["pic"][2])):
    dots = [px(cx + dx, s["pic"][1] + dy) for dx, dy in ((-2.5, 0), (2.5, 0), (0, -2.5), (0, 2.5))]
    check("handle-" + name, all(max(abs(a - b) for a, b in zip(d, dots[1])) < 30 for d in dots), dots)

mx, my = round(sx + sw * .6), round(sy + sh * .4)
at(mx, my); b = image(state(), mx, my)
key(29, "press")
for _ in range(4): msg("axis", -48, -120)
s = state(); a = image(s, mx, my)
check("ctrl-wheel-in", s["pct"] > fit * 1.5, (fit, s["pct"]))
check("anchor", abs(a[0] - b[0]) < W * .01 + 3 and abs(a[1] - b[1]) < 12, (a, b))
key(29, "release")
y0 = s["pic"][1]; msg("axis", 48, 120); check("wheel-scrolls", state()["pic"][1] == y0 - 48 and state()["pct"] == s["pct"], state())
s = state()
for _ in range(3): click(s["bar"][0] + 8 + 2 * 36 + 60 - 18, s["bar"][1] + 26)
s = state(); check("button-in", s["pic"][2] > sw + 100, s)
x0 = s["pic"][0]; key(42, "press"); msg("axis", 48, 120); key(42, "release")
check("shift-wheel-sideways", abs(state()["pic"][0] - (x0 - 48)) <= 1, (x0, state()["pic"]))
s = state(); at(mx, my); ed("middle", "press"); at(mx - 60, my - 40); ed("middle", "release"); at(mx, my)
t = state(); check("middle-drag", (t["pic"][0], t["pic"][1]) == (s["pic"][0] - 60, s["pic"][1] - 40) and t["crop"] == s["crop"], (s["pic"], t["pic"]))
shot("in")

# A crop under the pointer, then past the edge.
s = state(); x1, y1, x2, y2 = sx + 60, sy + 60, sx + 260, sy + 200
at(x1, y1); press(x1, y1); at(x2, y2); press(x2, y2, "release"); c = state()["crop"]
w0, w1 = image(s, x1, y1), image(s, x2, y2); e = 2 + W * .01
check("crop-exact", all(abs(p - q) < e + abs(q) * .01 for p, q in zip((c[0], c[1], c[0] + c[2], c[1] + c[3]), (*w0, *w1))), (c, w0, w1))
edge = sy + sh + 24
at(x2, y2); press(x2, y2); at(x2, edge); time.sleep(1.2); g = state()["crop"]; press(x2, edge, "release"); t = state()
check("edge-scrolls", t["pic"][1] < s["pic"][1] - 200 and g[3] * t["pct"] / 100 / scale > sh and g[0] == c[0] and g[1] == c[1], (s["pic"], t["pic"], c, g))
time.sleep(.3); check("edge-stops", state()["pic"] == t["pic"], state())
at(mx, my); shot("crop")
key(11); s = state(); check("fit-key", s["pct"] == fit, s)
im = shot("cropfit")
key(11); s = state(); check("whole", s["pic"][3] <= sh + 1 and s["pct"] < fit, s); shot("whole")
key(2); s = state(); check("one-to-one", s["pct"] == 100, s)
key(12); check("minus", state()["pct"] < 100, state()); key(13); check("plus", state()["pct"] == 100, state())
key(13); key(13)
click(s["bar"][0] + s["bar"][2] - 8 - 18, s["bar"][1] + 26); check("button-fit", state()["pct"] == fit, state())
for _ in range(30): click(s["bar"][0] + 8 + 2 * 36 + 60 - 18, s["bar"][1] + 26) if state()["pct"] < 800 else None
check("most", state()["pct"] == 800, state())
check("crop-kept", state()["crop"] == t["crop"], (state()["crop"], t["crop"]))
png = ed("save").removeprefix("saved "); png = os.path.expanduser(png)
c = list(map(int, t["crop"])); got = Image.open(png).convert("RGB"); want = Image.open(run + "/a.ppm").convert("RGB")
check("saved-size", got.size == (c[2], c[3]), (got.size, c))
if want.size == (W, H): check("saved-pixels", got.tobytes() == want.crop((c[0], c[1], c[0] + c[2], c[1] + c[3])).tobytes())
key(1); time.sleep(.3); check("closes", ed().startswith("screenshot editor closed"), ed())
p.kill()
EOP
one() {
    local name=shot-zoom-$1 run=/tmp/msc-shot-zoom-$1
    MYSHELL_NO_SHELL=1 MYSHELL_CORE_TEST_INPUT=1 MYSHELL_CORE_HEADLESS_SHOTS=$run/shots \
        "$root/scripts/headless-shell.sh" -t 100 -s true -p "$plugin" -n "$name" -- \
        "mkdir -p $run/shots; python3 $seed/drive.py $run $probe $1 >$run/answers.txt 2>&1; \"\$MSC_BIN\" msg quit" >/dev/null 2>&1 || true
}
bad=0
for s in ${SCALES:-1 1.5}; do one "$s" & done
wait
for s in ${SCALES:-1 1.5}; do
    echo "--- scale $s"
    grep -E "^(PASS|FAIL)|Error" "/tmp/msc-shot-zoom-$s/answers.txt" || { echo "no answers"; bad=1; }
    grep -qE "^FAIL|Error" "/tmp/msc-shot-zoom-$s/answers.txt" && bad=1
    grep -q "^PASS closes" "/tmp/msc-shot-zoom-$s/answers.txt" || bad=1
done
exit $bad
