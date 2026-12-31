"""Run by spatial_live.sh inside a headless session: PART."""
import json, os, re, socket, subprocess as sp, sys, threading, time, traceback
import numpy as np
root, core, run, home, R = os.environ["ROOT"], os.environ["MSC_BIN"], os.environ["XDG_RUNTIME_DIR"], os.environ["HOME"], 48000
for s in sorted(os.listdir(run)):
    if s.startswith("wayland-") and not s.endswith(".lock"): os.environ["WAYLAND_DISPLAY"] = s
def check(what, good, saw=""): print(("PASS " if good else "FAIL ") + what + f" ({saw})", flush=True)
def msg(*a): return sp.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout.strip()
def until(f, sec=8):
    end = time.time() + sec
    while time.time() < end:
        if v := f(): return v
        time.sleep(.1)
    return f()
def st(): return msg("plugin", "spatial").splitlines()[1:]
def pointer(x, y, what=None): msg("pointer", round(x, 1), round(y, 1), *([what] if what else []))
def pips():  # id -> box
    out = {}
    for l in msg("plugin", "pip").splitlines():
        if m := re.search(r"(\d+)\D.*?(-?\d+) (-?\d+) (\d+) (\d+)", l): out[int(m[1])] = [int(v) for v in m.groups()[1:]]
    return out

buf, came = bytearray(), []  # came: (bytes so far, when)
rec = sp.Popen(["pw-record", "-P", "{ stream.capture.sink = true node.name = rec }", "--target", "test-out", "--rate", "48000", "--channels", "2", "--format", "f32", "--raw", "-"], stdout=sp.PIPE)
def read():
    while d := rec.stdout.read1(65536): buf.extend(d); came.append((len(buf), time.monotonic()))
threading.Thread(target=read, daemon=True).start()
def sound(frm=0, to=None): b = bytes(buf[frm // 8 * 8:(to or len(buf)) // 8 * 8]); return np.frombuffer(b, np.float32).reshape(-1, 2)
def levels(v):  # left's tone in each speaker, right's
    t = np.arange(len(v)) / R
    return [float(2 * abs(np.dot(v[:, c], np.exp(-2j * np.pi * hz * t))) / max(1, len(v)) / .25) for hz in (400, 1000) for c in (0, 1)]
def ends(h):  # where the app's left and its right are heard, -1..1
    return [round((h[1] - h[0]) / max(.02, h[0] + h[1]), 2), round((h[3] - h[2]) / max(.02, h[2] + h[3]), 2)]
def heard(): return ends(levels(sound(max(0, len(buf) - R // 10 * 8))))
def at(what, l, r, sec=3, e=.06):
    ok = lambda: (lambda h: h if abs(h[0] - l) < e and abs(h[1] - r) < e else None)(heard())
    h = until(ok, sec); check(what, h, f"{h or heard()}, wanted {l:.2f} {r:.2f}")
def x2(x): a = area(); return max(-1, min(1, (x - a[0] - a[2] / 2) / (a[2] / 2)))
_area = None
def area():  # what a window filling the screen has: 5 px in from what the bar leaves
    global _area
    if not _area: u = json.loads(msg("plugin", "windows"))["usable"]; _area = [u["x"] + 5, u["y"] + 5, u["width"] - 10, u["height"] - 10]
    return _area
TONE = '''
import ctypes, math, struct
P = ctypes.CDLL("libpulse-simple.so.0"); P.pa_simple_new.restype = ctypes.c_void_p
s = P.pa_simple_new(None, b"tone", 1, None, b"Tone", bytes(struct.pack("=iIB", 3, 48000, 2)), None, None, None)
b = b"".join(struct.pack("<hh", int(8192 * math.sin(2 * math.pi * 400 * i / 48000)), int(8192 * math.sin(2 * math.pi * 1000 * i / 48000))) for i in range(4800))
while P.pa_simple_write(ctypes.c_void_p(s), b, ctypes.c_size_t(len(b)), None) == 0: pass
'''
def app(name, plays=False, **env):  # a window that asks to be moved when it is pressed
    def child():
        if plays and os.fork() == 0: os.execvp("python3", ["python3", "-I", "-c", TONE])
    return sp.Popen([root + "/build/probe/key_probe", "60"], env={**os.environ, "PROBE_MOVE": "1", "PROBE_APP_ID": name, **env}, preexec_fn=child, stdout=sp.DEVNULL, stderr=sp.DEVNULL, start_new_session=True)
def ticks(pid): f = open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split(); return int(f[11]) + int(f[12])
def pid_of(comm):
    for p in os.listdir("/proc"):
        try:
            if p.isdigit() and open(f"/proc/{p}/comm").read().strip() == comm and f"XDG_RUNTIME_DIR={run}\0".encode() in open(f"/proc/{p}/environ", "rb").read(): return int(p)
        except OSError: pass
def core_pid():
    with socket.socket(socket.AF_UNIX) as s:
        s.connect(run + "/myshell-wm.sock"); return int.from_bytes(s.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12)[:4], "little")

def drag():
    app("org.probe.quiet"); time.sleep(1); app("org.probe.tone", True); until(lambda: any(" placed" in l for l in st()), 10); time.sleep(1.2)
    check("the core says where it is", any(" live" in l for l in st()), st())
    a = heard(); check("in its tile: the right half", a[1] > .95 and abs(a[0]) < .08, a)
    pointer(1400, 400); pointer(1400, 400, "press"); time.sleep(.1)
    for i in range(1, 6): pointer(1400 - i * 6, 400); time.sleep(.02)
    time.sleep(.8); at("carried: from the card, both its sides", x2(1370 - 64), x2(1370 + 64))
    for x in range(1370, 300, -50): pointer(x, 500); time.sleep(.012)
    pointer(300, 500); at("across the screen: along with it", x2(300 - 64), x2(300 + 64))
    pointer(960, 540); at("in the middle", x2(960 - 64), x2(960 + 64), 1)
    pointer(300, 540); time.sleep(.5); pointer(300, 540, "release"); time.sleep(1.5)
    h = heard(); check("dropped on the left: the left half, as wide as the tile", h[0] < -.95 and abs(h[1]) < .08, h)
    # From now on nothing moves: nothing is to be said
    a = st(); time.sleep(1); check("and it stays", st() == a and heard() == h, heard())

def lag():
    # (No browser: a window with a browser's name and title is one to the interface.)
    app("firefox", True, PROBE_TITLE="Picture-in-Picture"); box = until(lambda: list(pips().values()), 6)[0]
    until(lambda: any(" placed" in l for l in st()), 10); time.sleep(1.5)
    x, y, w, h = box; cx, cy = x + w / 2, y + h / 2
    check("a browser's picture-in-picture window has its sound", any("its picture-in-picture window" in l and " placed" in l for l in st()), st())
    global P
    P = pid_of("stw-spatial"); C = core_pid()
    a, b = ticks(P), ticks(C); time.sleep(5); rest = [(ticks(P) - a) / 5, (ticks(C) - b) / 5]
    pointer(cx, cy); pointer(cx, cy, "press"); time.sleep(.1); pointer(cx - 10, cy); time.sleep(.3)
    lo, hi = 330., 1590.
    def sway(sec):  # to and fro, evenly: where it was when, % of a core for the sound and for the core
        where, n = [], 0; pointer(960, cy); time.sleep(.5)
        a, b, t0 = ticks(P) if P else 0, ticks(C), time.monotonic()
        begun = len(buf)
        while (t := time.monotonic() - t0) < sec:
            x = (lo + hi) / 2 + (hi - lo) / 2 * np.sin(2 * np.pi * t / 1.7); before = time.monotonic(); pointer(x, cy); where.append(((before + time.monotonic()) / 2, x))
            n += 1; time.sleep(max(0, t0 + n * .01 - time.monotonic()))  # 100 a second, whatever the machine does
        return begun, where, [((ticks(P) if P else 0) - a) / sec, (ticks(C) - b) / sec]
    time.sleep(.5); since, where, moving = sway(8); stop = len(buf)
    costs = {True: [moving[1]], False: []}
    if not os.environ.get("LAG_ONLY"):
        keep, P = P, None
        for on in (False, True, False): msg("plugin", "spatial", "on" if on else "off"); time.sleep(1.2); costs[on].append(sway(6)[2][1])
        msg("plugin", "spatial", "on"); time.sleep(1)
    pointer(960, cy, "release")
    v = sound(since, stop); n = R // 100; pan = np.array([np.mean(ends(levels(v[i:i + n]))) for i in range(0, len(v) - n, n)])
    ends_at = np.array([(c, t) for c, t in came if since <= c]); when = np.interp(since + (np.arange(len(pan)) + .5) * n * 8, ends_at[:, 0], ends_at[:, 1])
    ts, xs = np.array(where).T; good = [np.corrcoef(pan, np.interp(when - d / 1000, ts, xs))[0, 1] for d in range(-60, 300)]
    late = int(np.argmax(good)) - 60; steps = float(np.abs(np.diff(pan)).max())
    said = f"{late} ms behind the pointer as recorded, alike {max(good):.4f}; % of a core at rest: the sound {rest[0]:.1f}, the core {rest[1]:.1f}; moving: {moving[0]:.1f}, {moving[1]:.1f}"
    if os.environ.get("LAG_ONLY"): return print(f"PASS another build: {said}; {steps:.3f} in 10 ms at most", flush=True)
    check("a window carried to and fro: its sound is with it", late < 45 and max(good) > .99, said)
    check("no jumps in it", steps < .12, f"{steps:.3f} in 10 ms at most")
    check("the sound costs next to nothing, moving or not", rest[0] < 4 and moving[0] < rest[0] + 2, said)
    with_, without = np.mean(costs[True]), np.mean(costs[False]); check("and the core no more than without", with_ < without + 4, f"% of a core for the same motion: followed {costs[True]}, not followed {costs[False]}")
    time.sleep(.6); a = heard(); time.sleep(1); check("let go: it stands where the window does", a == heard() and abs(np.mean(a)) < .05, a)

def page(kind):
    sp.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-f", "lavfi", "-i", "color=0x208040:size=640x360:rate=30:duration=60", "-f", "lavfi", "-i", "aevalsrc=0.25*sin(2*PI*400*t)|0.25*sin(2*PI*1000*t):s=48000:d=60", "-c:v", "libvpx", "-deadline", "realtime", "-cpu-used", "8", "-b:v", "200k", "-c:a", "libvorbis", "-shortest", home + "/film.webm"], check=True)
    open(home + "/film.html", "w").write('''<title>Night Ferry</title><style>body{margin:0;background:#222}video{width:100vw;height:100vh}</style><video id=v src=film.webm loop autoplay></video>
<script>navigator.mediaSession.metadata=new MediaMetadata({title:"Night Ferry"});document.onclick=()=>v.requestPictureInPicture&&v.requestPictureInPicture()</script>''')
    url = f"file://{home}/film.html"
    if kind == "chrome": a = ["google-chrome", f"--user-data-dir={home}/chrome", "--no-first-run", "--no-default-browser-check", "--ozone-platform=wayland", "--autoplay-policy=no-user-gesture-required", "--password-store=basic", f"--app={url}"]
    else:
        os.makedirs(home + "/ff", exist_ok=True); open(home + "/ff/user.js", "w").write("".join(f'user_pref("{k}", {v});\n' for k, v in {
            "media.autoplay.default": "0", "media.autoplay.blocking_policy": "0", "browser.aboutwelcome.enabled": "false", "datareporting.policy.dataSubmissionEnabled": "false", "browser.shell.checkDefaultBrowser": "false",
            "media.videocontrols.picture-in-picture.keyboard-controls.enabled": "true", "termsofuse.bypassNotification": "true"}.items()))
        a = ["firefox", "--profile", home + "/ff", "--no-remote", url]
    sp.Popen(a, stdout=open(run + "/browser.log", "w"), stderr=sp.STDOUT, env={**os.environ, "MOZ_ENABLE_WAYLAND": "1"}, start_new_session=True)
    s = until(lambda: next((l for l in st() if " placed" in l), None), 20); check("the page plays, from its window", s, s or st()); app("org.probe.quiet"); time.sleep(1.5); was = heard()
    own = re.search(r"window=(\d+)", s or "window=0")[1]
    pointer(500, 500); time.sleep(.2); pointer(500, 500, "press"); time.sleep(.05); pointer(500, 500, "release"); time.sleep(.5)
    if kind == "firefox" and not pips(): msg("plugin", "focus", own); [msg("realkey", c, d) for c, d in ((29, "press"), (42, "press"), (27, "press"), (27, "release"), (42, "release"), (29, "release"))]
    p = until(pips, 6); check("its picture-in-picture window", p, p or msg("plugin", "windows")[:900])
    if not p: return
    i, box = next(iter(p.items())); s = until(lambda: next((l for l in st() if f"window={i} " in l and " live" in l), None), 5); check("what it plays is that window's now", s, s or st())
    while (n := pips().get(i)) != box: box = n; time.sleep(.4)
    x, y, w, h = box; at("and is heard from there", x2(x), x2(x + w))
    cx, cy = x + w / 2, y + h * .3; pointer(cx, cy); time.sleep(.4); pointer(cx, cy, "press"); time.sleep(.1)
    for k in range(1, 21): pointer(cx - (x - 40) * k / 20, cy - k * 10); time.sleep(.02)
    time.sleep(.3); n = pips()[i]; check("dragged by the browser's own move", n[0] < 200, n); at("in the hand: from where it is", x2(n[0]), x2(n[0] + n[2]), 1.5)
    pointer(cx - (x - 40), cy - 200, "release"); time.sleep(.5)
    k = socket.socket(socket.AF_UNIX); k.connect(run + "/myshell-wm.sock"); k.sendall(f"CLOSE_WINDOW {i}\n".encode()); until(lambda: not pips(), 5)
    s = until(lambda: next((l for l in st() if f"window={own} " in l), None), 5); check("closed: its page's again", s, s or st())

time.sleep(2.5)  # (the shell comes up)
try: {"drag": drag, "lag": lag, "chrome": lambda: page("chrome"), "firefox": lambda: page("firefox")}[sys.argv[1]]()
except Exception: print("FAIL the probe itself: " + traceback.format_exc().replace("\n", " | "), flush=True)
rec.kill(); print("finished", flush=True)
