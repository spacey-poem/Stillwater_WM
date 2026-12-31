"""Run by spatial_apps.sh inside a headless session: PART."""
import json, math, os, re, signal, socket, struct, subprocess as sp, sys, threading, time, traceback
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
def windows():
    j = json.loads(msg("plugin", "windows") or "{}"); return [w for s in j.get("workspaces", []) for w in s["windows"]] + j.get("pip", []) + j.get("minimized", [])
def ids(app): return [w["id"] for w in windows() if w.get("app_id", w.get("appId")) == app]
def say(line, sec=.2):
    k = socket.socket(socket.AF_UNIX); k.connect(run + "/myshell-wm.sock"); k.sendall(line.encode() + b"\n"); k.settimeout(sec); b = b""
    try:
        while d := k.recv(65536): b += d
    except OSError: pass
    k.close(); return b.decode(errors="replace")
def start(*a, **env): return sp.Popen(a, env={**os.environ, **env}, stdout=open(f"{run}/apps.log", "a"), stderr=sp.STDOUT, start_new_session=True)
def quiet(name): return start(root + "/build/probe/window_probe", "60", PROBE_APP_ID=name, PROBE_TITLE=name)
def tone(path, *more, sec=60):  # left 400 Hz, right 1000 Hz
    sp.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-f", "lavfi", "-i", f"aevalsrc=0.25*sin(2*PI*400*t)|0.25*sin(2*PI*1000*t):s=48000:d={sec}", *more, path], check=True); return path

buf = bytearray()
rec = sp.Popen(["pw-record", "-P", "{ stream.capture.sink = true node.name = rec }", "--target", "test-out", "--rate", "48000", "--channels", "2", "--format", "f32", "--raw", "-"], stdout=sp.PIPE)
def read():
    while d := rec.stdout.read1(65536): buf.extend(d)
threading.Thread(target=read, daemon=True).start()
def heard():  # the app's left in each speaker, its right in each
    e = len(buf) // 8 * 8; n = R // 5; v = struct.unpack(f"<{n * 2}f", bytes(buf[max(0, e - n * 8):e])) if e >= n * 8 else [0] * n * 2
    def level(x, hz): return 2 * math.hypot(sum(s * math.cos(2 * math.pi * hz * i / R) for i, s in enumerate(x)), sum(s * math.sin(2 * math.pi * hz * i / R) for i, s in enumerate(x))) / n / .25
    return [round(level(v[c::2], hz), 2) for hz in (400, 1000) for c in (0, 1)]
def side(h): l, r = h[0] + h[2], h[1] + h[3]; return round((r - l) / max(.01, l + r), 2)  # -1 left .. 1 right
def plain(h): return h[0] > .4 and h[3] > .4 and max(h[1], h[2]) < .03
def hears(what, f, sec=5): h = until(lambda: (lambda h: h if f(h) else None)(heard()), sec); check(what, h, f"{h or heard()}, to the {side(h or heard())}")
def gap(since):  # the longest silence, ms
    v = memoryview(bytes(buf[since:len(buf) // 8 * 8])).cast("f"); most = n = 0
    for i in range(0, len(v) - 1, 2): n = n + 1 if abs(v[i]) + abs(v[i + 1]) < 1e-4 else 0; most = max(most, n)
    return round(most * 1000 / R)
def placed(app, why="its process"):
    s = until(lambda: next((l for l in st() if (w := ids(app)) and any(f"window={i} ({why})" in l for i in w) and " placed" in l), None), 10)
    check("the sound is its window's", s, s or f"{st()} {windows()}"); return s

def film():
    from gi.repository import Gio, GLib
    N, P = "org.myshell.Player", "/org/myshell/Player"
    clip = tone(run + "/film.mkv", "-f", "lavfi", "-i", "color=0x208040:size=640x360:rate=30:duration=60", "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-c:a", "flac")
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    call = lambda m, sig, *a: bus.call_sync(N, P, N, m, GLib.Variant(sig, a), None, 0, 15000, None)
    call("Open", "(a{sv})", {"videoUrl": GLib.Variant("s", "file://" + clip), "title": GLib.Variant("s", "Film"), "identity": GLib.Variant("s", "Probe"), "volume": GLib.Variant("d", 100.)})
    def box():
        for l in msg("plugin", "pip").splitlines():
            w = l.split()
            if "sw.dev.stillwater.player.player" in w: return [*map(int, w[3:7])]
    until(box); s = until(lambda: next((l for l in st() if "(its process)" in l and " placed" in l), None), 10); check("the sound is the player's window's", s, s or st())
    hears("at the bottom right: from the right", lambda h: side(h) > .5)
    last = None
    while (now := box()) != last: last = now; time.sleep(.5)
    x, y, w, h = box(); cx, cy = x + w // 2, y + h // 3
    msg("pointer", cx, cy); time.sleep(.3); msg("pointer", cx, cy, "press"); time.sleep(.1); msg("pointer", cx - 8, cy); time.sleep(.4)  # (the player asks to be moved)
    for i in range(1, 11): msg("pointer", cx - (x - 20) * i / 10, cy - 100 * i / 10); time.sleep(.03)
    b = until(lambda: (lambda b: b if b and b[0] < 60 else None)(box()), 2); check("the window went along", b, b or box())
    hears("dragged to the left, still in the hand: from the left", lambda h: side(h) < -.5, 2)
    msg("pointer", cx - (x - 20), cy - 100, "release"); time.sleep(.5); hears("let go there: from the left", lambda h: side(h) < -.5)
    m = len(buf) // 8 * 8; msg("plugin", "reload"); time.sleep(3); g = gap(m); check("a reload is not heard", g < 5, f"{g} ms silent"); hears("and it is where it was", lambda h: side(h) < -.5)
    call("SetFullscreen", "(b)", True); hears("full screen: as the film has it", plain)
    call("SetFullscreen", "(b)", False); hears("and back at its place", lambda h: side(h) < -.5)

def files():
    a = tone(home + "/one.wav"); exe = root + "/build/tools/files-neo/stillwater-files-neo"; app = None
    start(exe, "--details", a); until(windows); first = windows()[0]; app = first.get("app_id", first.get("appId")); time.sleep(2.5)  # (its player is made once the page shows)
    msg("realkey", 57)  # Space
    placed(app); hears("one window filling the screen: as the file has it", plain)
    quiet("org.probe.quiet"); time.sleep(1); hears("another window beside it: from its half", lambda h: abs(side(h)) > .2); was = side(heard())
    start(exe, home); until(lambda: len(ids(app)) == 2); say(f"FOCUS_WINDOW {first['id']}"); time.sleep(1.2)
    s = next(iter(st()), ""); check("another window of Files: still the first one's", f"window={first['id']} " in s, s)
    say(f"MINIMIZE_WINDOW {first['id']}"); hears("minimized: in the middle, muffled", lambda h: abs(side(h)) < .3 and max(h[1], h[2]) < .03 and .15 < h[3] < h[0] < .8)
    say(f"RESTORE_WINDOW {first['id']}"); hears("restored: its half again", lambda h: abs(side(h) - was) < .1)

def music():
    lib = home + "/Music"; os.makedirs(lib)
    for n in (1, 2): tone(f"{lib}/{n}.flac", "-metadata", f"title=Tide {n}", "-metadata", "artist=Probe", "-metadata", "album=Tides")
    cfg = os.environ["XDG_CONFIG_HOME"] + "/stillwater"; os.makedirs(cfg, exist_ok=True)
    json.dump({"enabled": {"dev.stillwater.music": {"permissions": ["files", "media"], "folders": {"music": {"path": lib, "access": "read"}}}}}, open(cfg + "/plugins.json", "w"))
    exe, app = root + "/build/tools/app-host/stillwater-app", "sw.dev.stillwater.music.music"
    sp.run([root + "/build/libs/plugins/stillwater-pkg", "install", root + "/build/plugin-pkg/Music.swapp"], capture_output=True)
    m = lambda *a: start(exe, "dev.stillwater.music", "music", *a)
    m(); until(lambda: "scan done" in open(run + "/apps.log").read(), 15); m("play-all")
    placed(app); hears("its window fills the screen: as the song has it", plain)
    quiet("org.probe.quiet"); time.sleep(1); hears("another window beside it: its half", lambda h: abs(side(h)) > .2); was = side(heard())
    k = len(buf) // 8 * 8; say(f"CLOSE_WINDOW {ids(app)[0]}"); until(lambda: not ids(app)); hears("its window closed, it plays on: as the song has it", plain)
    g = gap(k); check("which is not heard", g < 5, f"{g} ms silent")
    s = next(iter(st()), ""); check("it is nobody's window's", "window=0 (no window)" in s and "as it is" in s, s)
    i = say("GET_SPATIAL"); check("Settings says so", "Plays in the background" in i, re.sub(r".*SPATIAL_INFO", "", i, flags=re.S)[:300])
    k = len(buf) // 8 * 8; m(); until(lambda: ids(app)); placed(app); hears("opened again: from its window", lambda h: abs(side(h)) > .2)
    g = gap(k); check("without a break", g < 5, f"{g} ms silent")

try: msg("plugin", "spatial", "on"); {"film": film, "files": files, "music": music}[sys.argv[1]]()
except Exception: print("FAIL it went through", traceback.format_exc().replace("\n", " | "))
rec.kill()
print("finished", flush=True)
