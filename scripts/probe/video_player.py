"""Run by video_player.sh inside a headless session: ROOT CORE PART."""
import json, os, subprocess, sys, time, traceback
from gi.repository import Gio, GLib
from PIL import Image
root, core, part = sys.argv[1:]
run = os.environ["XDG_RUNTIME_DIR"]
NAME, PATH = "org.myshell.Player", "/org/myshell/Player"
for s in sorted(os.listdir(run)):
    if s.startswith("wayland-") and not s.endswith(".lock"): os.environ["WAYLAND_DISPLAY"] = s

def msg(*a): return subprocess.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout.strip()
def check(what, ok, got=""): print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {got}"), flush=True)
def spin(seconds):
    loop = GLib.MainLoop(); GLib.timeout_add(int(seconds * 1000), loop.quit); loop.run()
def until(f, seconds=8):
    end = time.time() + seconds
    while time.time() < end:
        if (v := f()): return v
        spin(.1)
    return f()

class Owner:
    """An app that has something played."""
    def __init__(self):
        self.bus = Gio.DBusConnection.new_for_address_sync(os.environ["DBUS_SESSION_BUS_ADDRESS"], Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
        self.heard, self.all = {}, []
        self.bus.signal_subscribe(None, NAME, None, PATH, None, 0, self.on)
    def on(self, c, s, p, i, member, params, *_):
        a = params.unpack()
        if a and a[0] == self.bus.get_unique_name():
            self.heard[member] = a[1:]
            if member != "PositionChanged": self.all.append((member, *a[1:]))
    def call(self, method, sig=None, *args, timeout=15000):
        return self.bus.call_sync(NAME, PATH, NAME, method, GLib.Variant(sig, args) if sig else None, None, 0, timeout, None)
    def open(self, path, name="Film", **more):
        self.heard, self.all = {}, []
        o = {"videoUrl": GLib.Variant("s", "file://" + path), "title": GLib.Variant("s", name), "subtitle": GLib.Variant("s", "What it is about"),
             "identity": GLib.Variant("s", "Probe"), "mpvOptions": GLib.Variant("as", ["ao=null"])}
        o.update(more)
        self.call("Open", "(a{sv})", o)
    def pos(self): return self.heard.get("PositionChanged", (0,))[0]
    def info(self, **v): self.call("SetInfo", "(s)", json.dumps(v))
    def gone(self): self.bus.close_sync(None)

look = Gio.bus_get_sync(Gio.BusType.SESSION, None)
def there(): return look.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", GLib.Variant("(s)", (NAME,)), None, 0, 2000, None).unpack()[0]
def pid(): return look.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID", GLib.Variant("(s)", (NAME,)), None, 0, 2000, None).unpack()[0]
def film():
    """The film's window: id, x, y, w, h (None: there is none)."""
    for l in msg("plugin", "pip").splitlines():
        w = l.split()
        if "sw.dev.stillwater.player.player" in w and "video" in w: return [int(w[0]), *map(int, w[3:7])]
def windows():
    j = json.loads(msg("plugin", "windows") or "{}")
    return [w for s in j.get("workspaces", []) for w in s["windows"]] + j.get("pip", []) + j.get("minimized", [])
def focused(): return next((w["id"] for w in windows() if w.get("focused")), 0)
def shot(name):
    p = f"{run}/{name}.png"; subprocess.run(["grim", p], capture_output=True); return Image.open(p).convert("RGB")
def to(x, y): msg("pointer", x, y); spin(.06)
def click(x, y): to(x, y); msg("pointer", x, y, "press"); spin(.05); msg("pointer", x, y, "release"); spin(.15)
def double(x, y):
    to(x, y)
    for how in ("press", "release", "press", "release"): msg("pointer", x, y, how)
    spin(.15)
def drag(x, y, x2, y2):
    to(x, y); msg("pointer", x, y, "press"); to(x + (8 if x2 > x else -8), y); spin(.3)
    for i in range(1, 9): to(x + (x2 - x) * i / 8, y + (y2 - y) * i / 8)
    msg("pointer", x2, y2, "release"); spin(.4)
def key(code): msg("realkey", code); spin(.2)
def settled(f=film):
    last = None
    for _ in range(40):
        now = f()
        if now and now == last: return now
        last = now; spin(.15)
    return last
def controls(f):
    """Where the player's controls are (Sizes in packages/player/src/lib.rs): the seek bar's ends and height, the row under it, the buttons' size, the top's."""
    _, x, y, w, h = f
    pad, top, b, play, gap = (12, 6, 32, 44, 10) if w < 440 else (28, 20, 44, 88, 20) if w > 860 else (16, 10, 32, 64, 14)
    return dict(x1=x + pad + play + gap, x2=x + w - pad, bar=y + h - pad - b - 10, row=y + h - pad - b // 2, b=b, play=x + pad + play // 2,
                top=y + top + b // 2, close=x + w - top - b // 2)
def near(c, want, d=24): return all(abs(a - b) <= d for a, b in zip(c, want))

GREEN, BLUE = (32, 128, 64), (40, 60, 160)
def clip(name, color, size, seconds=60):
    p = f"{run}/{name}.mp4"
    subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-y", "-f", "lavfi", "-i", f"color=0x{'%02x%02x%02x' % color}:size={size}:rate=30:duration={seconds}", "-f", "lavfi", "-i", f"sine=440:duration={seconds}",
                    "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv420p", "-g", "30", "-c:a", "aac", "-shortest", p], check=True)
    return p
green, wide = clip("green", GREEN, "640x360"), clip("wide", BLUE, "960x400")
key_log = open(f"{run}/keys.log", "w")
def app(): # where the person types
    subprocess.Popen([root + "/build/probe/key_probe", "60"], stdout=key_log, stderr=subprocess.STDOUT, env={**os.environ, "PROBE_APP_ID": "probe.typed"})
    return until(lambda: next((w["id"] for w in windows() if w.get("appId", w.get("app_id")) == "probe.typed"), 0))
def typed(): key_log.flush(); return open(f"{run}/keys.log").read()

def window():
    mine = app(); check("the app one types in has the keyboard", mine and until(lambda: focused() == mine), (mine, focused()))
    check("no player before anything is played", not there())
    o = Owner(); t = time.time(); o.open(green, "A green film")
    f = until(film); check("the film's window comes", f, msg("plugin", "pip"))
    check("it plays", until(lambda: o.pos() > 1), o.all); print(f"first second after {time.time() - t:.1f} s")
    f = settled(); check("in the film's shape", f and abs(f[3] / f[4] - 16 / 9) < .02, f)
    im = shot("window-playing"); W, H = im.size
    check("at the bottom right", f and f[1] + f[3] > W - 90 and f[2] + f[4] > H - 120, (f, im.size))
    mid = im.getpixel((f[1] + f[3] // 2, f[2] + f[4] // 2)); check("the picture shows", near(mid, GREEN), mid)
    edges = [im.getpixel(p) for p in ((f[1] + 1, f[2] + f[4] // 2), (f[1] + f[3] - 2, f[2] + f[4] // 2), (f[1] + f[3] // 2, f[2] + f[4] - 3))]
    check("up to its edges", all(c[1] > 2 * c[0] and c[1] > 1.4 * c[2] and c[1] > 25 for c in edges), edges)
    check("the keyboard stays where it was", focused() == mine, (mine, focused()))
    n = len(typed()); key(30); check("typing goes on there", len(typed()) > n, typed()[-200:])
    cx, cy = f[1] + f[3] // 2, f[2] + f[4] // 3
    click(cx, cy); check("a click pauses", until(lambda: o.heard.get("PausedChanged") == (True,), 3), o.all)
    check("nor does the click take the keyboard", focused() == mine, focused())
    spin(.6); im2 = shot("window-paused"); dark = im2.getpixel((f[1] + f[3] // 2, f[2] + f[4] - 4))
    check("the controls are over it", sum(dark) < sum(GREEN) * .7, dark)
    spin(.4); click(cx, cy); check("and plays again", until(lambda: o.heard.get("PausedChanged") == (False,), 3), o.all)
    # Carried and sized.
    drag(cx, cy, cx - 300, cy - 200); g = settled()
    check("dragged, it moves", g and -302 < g[1] - f[1] < -285 and -202 < g[2] - f[2] < -190 and g[3:] == f[3:], (f, g))
    paused = o.heard.get("PausedChanged"); check("which is no click", paused == (False,), paused)
    drag(g[1] + 3, g[2] + 3, g[1] - 157, g[2] - 87); h = settled()
    check("its corner sizes it, the shape kept", h and h[3] > g[3] + 100 and abs(h[3] / h[4] - 16 / 9) < .02, (g, h))
    check("the other corner where it was", h and abs(h[1] + h[3] - g[1] - g[3]) <= 2 and abs(h[2] + h[4] - g[2] - g[4]) <= 2, (g, h))
    spin(.4); im = shot("window-larger"); c = im.getpixel((h[1] + h[3] // 2, h[2] + h[4] // 2 - 60)); check("the picture with it", near(c, GREEN), c)
    # The app's own words: a button, a subtitle, chapters.
    f = h; cx, cy = f[1] + f[3] // 2, f[2] + f[4] // 3
    o.info(heading="A green film", subtitle="Season 1", actions=[{"id": "like", "icon": "thumb_up", "label": "Like", "checked": False}],
           chapters=[{"start": 0, "title": "Opening"}, {"start": 20, "title": "The middle"}, {"start": 40, "title": "The end"}], description="All of it is green.", channel="Probe pictures")
    spin(.3); to(cx, cy); spin(.5); k = controls(f); click(k['close'] - 2 * k['b'], k['top'])
    check("the app's button tells the app", until(lambda: any(a[0] == "Action" and a[1] == "like" for a in o.all), 3), o.all)
    at = lambda r: k["x1"] + (k["x2"] - k["x1"]) * r
    to(at(.5), k["bar"]); spin(1.5); shot("window-seek")
    click(at(.75), k["bar"]); check("the seek bar seeks", until(lambda: 44 < o.pos() < 50, 3), o.pos())
    # The fill: solid to the pointer behind the film, faint from there to the film; back when the pointer leaves.
    spin(1.2); to(at(.3), k["bar"]); spin(.6); im = shot("window-back"); px = [sum(im.getpixel((int(at(r)), k["bar"]))) for r in (.15, .5, .95)]
    check("pointing back, the solid part draws back", px[0] > 700 and px[2] + 60 < px[1] < 650, px)
    to(cx, cy); spin(.6); im = shot("window-left"); px = sum(im.getpixel((int(at(.5)), k["bar"]))); check("and returns", px > 700, px)
    p = o.pos(); left = k["x1"] - 6 + k["b"] // 2
    click(left, k["row"]); check("10 s back", until(lambda: p - 11 < o.pos() < p - 7, 3), (p, o.pos()))
    p = o.pos(); click(left + k["b"], k["row"]); check("10 s on", until(lambda: p + 9 < o.pos() < p + 13, 3), (p, o.pos()))
    click(k["play"], k["bar"]); check("the play button pauses", until(lambda: o.heard.get("PausedChanged") == (True,), 3), o.all)
    click(k["play"], k["bar"]); check("and plays", until(lambda: o.heard.get("PausedChanged") == (False,), 3), o.all)
    speed = k["x2"] + 6 - k["b"] - 20; click(speed, k["row"]); spin(.5); shot("window-speed"); click(speed, k["row"])
    click(k["close"] - k["b"], k["top"]); spin(.5); shot("window-panel")
    o.call("Seek", "(d)", 5.0); check("so does the app", until(lambda: 4.5 < o.pos() < 9, 3), o.pos())
    click(f[1] + 60, cy); spin(.2)  # closes the panel
    # The interface goes and comes back under it.
    at = o.pos(); who = pid(); msg("plugin", "reload"); spin(2.5)
    check("an interface reload doesn't stop it", o.pos() > at + 1.5 and pid() == who, (at, o.pos()))
    check("nor move it", settled() == h, (h, film()))
    check("the keyboard is where it was", focused() == mine, focused())
    # Another shape.
    spin(.3); i = film(); print('after the reload', msg('plugin', 'pip'))
    p2 = {"videoUrl": GLib.Variant("s", "file://" + wide), "title": GLib.Variant("s", "A wide film"), "mpvOptions": GLib.Variant("as", ["ao=null"])}
    o.call("Load", "(a{sv})", p2)
    check("the next film's shape", until(lambda: (f := film()) and abs(f[3] / f[4] - 2.4) < .03, 5), film())
    i = settled(); spin(.3); im = shot("window-wide"); c = im.getpixel((i[1] + i[3] // 2, i[2] + i[4] // 2)); check("and picture", near(c, BLUE), c)
    to(i[1] + i[3] // 2, i[2] + i[4] // 2); k = controls(i); click(k['close'], k['top'])
    check("its close button: the app hears of it", until(lambda: o.heard.get("Closed") == ("user",), 3), o.all)
    check("the window goes", until(lambda: not film(), 3), film())

def small():
    """The controls with a queue and subtitles, in a middling, a small and the smallest window, and while a film loads."""
    import socket
    o = Owner(); o.open(green, "A film with quite a long name to it"); until(lambda: o.pos() > .5); f = settled()
    o.info(actions=[{"id": "like", "icon": "thumb_up", "label": "Like", "checked": True}, {"id": "later", "icon": "bookmark", "label": "Later", "checked": False}],
           subtitles=[{"name": "English", "url": ""}, {"name": "Deutsch", "url": ""}], chapters=[{"start": 0, "title": "Opening"}, {"start": 20, "title": "The middle"}])
    o.call("SetNeighbours", "(sss)", json.dumps({"title": "The one before"}), json.dumps({"title": "The one after", "subtitle": "Episode 5"}), "")
    drag(f[1] + 3, f[2] + 3, f[1] - 187, f[2] - 104); f = settled(); k = controls(f); first = k["x1"] - 6 + k["b"] // 2
    check("a middling window", f and 460 < f[3] < 620, f)
    click(first + 3 * k["b"], k["row"]); check("next, after the 10 s buttons", until(lambda: any(a[0] == "NextRequested" for a in o.all), 3), o.all)
    spin(.5); shot("small-next")
    to(k["close"] - 2 * k["b"], k["top"]); click(k["close"] - 2 * k["b"], k["top"]); spin(.5); shot("small-subtitles")
    click(k["close"] - 2 * k["b"], k["top"])
    for want in (320, 200):
        drag(f[1] + 3, f[2] + 3, f[1] + 3 + f[3] - want, f[2] + 3 + f[4] - want * 9 // 16); f = settled(); k = controls(f)
        check(f"{want} px wide", f and abs(f[3] - want) < 8, f)
        to(f[1] + f[3] // 2, f[2] + f[4] // 2); spin(.6); shot(f"small-{want}")
        p = o.pos(); click(k["x1"] - 6 + k["b"] * 3 // 2, k["row"]); check("10 s on there too", until(lambda: o.pos() > p + 9, 3), (p, o.pos()))
    drag(f[1] + 3, f[2] + 3, f[1] - 277, f[2] - 155); settled()
    dead = socket.create_server(("127.0.0.1", 0)) # takes the call and says nothing
    o.open(green, "Not here yet", videoUrl=GLib.Variant("s", f"http://127.0.0.1:{dead.getsockname()[1]}/film.mp4")); f = settled()
    k = controls(f); to(f[1] + f[3] // 2, f[2] + f[4] // 3); spin(1); im = shot("small-loading"); d = 88 if f[3] > 860 else 64 if f[3] >= 440 else 44
    ring = lambda im: [im.getpixel((int(k["play"] + (d / 2 + 4.5) * x), int(k["bar"] + (d / 2 + 4.5) * y))) for x, y in ((1, 0), (0, 1), (-1, 0), (0, -1), (.7, .7), (-.7, .7), (-.7, -.7), (.7, -.7))]
    lit = 0
    for _ in range(4): lit += any(sum(c) > 330 for c in ring(shot("small-loading")))
    check("a ring round the play button while it loads", lit >= 3, ring(im))
    o.call("Close")

def full():
    mine = app(); until(lambda: focused() == mine)
    o = Owner(); o.open(green); until(lambda: o.pos() > .5); f = settled()
    im = shot("full-before"); W, H = im.size
    o.call("SetFullscreen", "(b)", True); fs = lambda: next((w for w in windows() if w["id"] == f[0]), {})
    spin(1.2); im = shot("full-on")
    pts = [im.getpixel(p) for p in ((5, 5), (W - 6, 5), (5, H // 2), (W // 2, H // 2 - 80), (W - 6, H // 2))]
    check("full screen: all of it", all(c[1] > 2 * c[0] and c[1] > 1.4 * c[2] and c[1] > 25 for c in pts), pts)
    check("it has the keyboard then", until(lambda: focused() == f[0], 3), (f[0], focused()))
    n = len(typed()); key(57); check("Space pauses", until(lambda: o.heard.get("PausedChanged") == (True,), 3), o.all)
    key(57); check("and plays", until(lambda: o.heard.get("PausedChanged") == (False,), 3), o.all)
    a = o.pos(); key(106); check("Right: 10 s on", until(lambda: o.pos() > a + 9, 3), (a, o.pos()))
    check("the app got none of them", "57" not in typed()[n:] and len(typed()) == n, typed()[n:])
    to(W // 2, H // 2 - 200); spin(.5); shot("full-controls"); spin(3.2); im = shot("full-quiet")
    c = im.getpixel((W // 2, H - 5)); check("the controls go when the pointer rests", near(c, GREEN), c)
    key(1); check("Escape: small again", until(lambda: o.heard.get("FullscreenChanged") == (False,), 3), o.all)
    check("where it was", settled() == f, (f, film()))
    check("the keyboard goes back", until(lambda: focused() == mine, 3), (mine, focused()))
    x, y = f[1] + f[3] // 2, f[2] + f[4] // 3
    double(x, y); check("a double click: full screen", until(lambda: o.heard.get("FullscreenChanged") == (True,), 3), o.all)
    check("and not paused", until(lambda: o.heard.get("PausedChanged") == (False,), 3), o.all)
    o.call("Load", "(a{sv})", {"videoUrl": GLib.Variant("s", "file://" + wide), "fullscreen": GLib.Variant("b", True), "mpvOptions": GLib.Variant("as", ["ao=null"])})
    spin(4); im = shot("full-wide"); top, c = im.getpixel((W // 2, 6)), im.getpixel((W // 2, H // 2 - 100))
    check("a wide film has black over it", sum(top) < 30 and near(c, BLUE), (top, c))
    to(W // 2, H - 14); k = controls((0, 0, 0, W, H)); click(k['x2'] + 6 - k['b'] * 3 // 2, k['row']); spin(1); im = shot("full-filled"); to(W // 2, H // 2 - 100); spin(3.5); im = shot("full-filled-quiet"); c = im.getpixel((W // 2, 6))
    check("or fills the screen", near(c, BLUE), c)
    msg("plugin", "reload"); spin(2)
    check("an interface reload leaves it full screen", near(shot("full-reloaded").getpixel((W // 2, H // 2)), BLUE), film())
    o.gone(); check("its app gone: closed", until(lambda: not film(), 4), film())
    check("the keyboard goes back then too", until(lambda: focused() == mine, 3), (mine, focused()))

def life():
    a, b = Owner(), Owner(); a.open(green, "One"); until(lambda: a.pos() > .5); first = pid()
    b.open(wide, "Two"); check("a second app takes it over", until(lambda: b.pos() > .5) and a.heard.get("Closed") == ("taken",), (a.all, b.all))
    check("one window, one process", pid() == first and len([w for w in windows() if "player" in json.dumps(w)]) == 1, windows())
    a.call("SetPaused", "(b)", True); spin(.5); check("the first can't steer it any more", b.heard.get("PausedChanged") != (True,), b.all)
    os.kill(first, 9); check("the player dies: its window goes", until(lambda: not film(), 4), film())
    b.open(green, "Again"); check("and the next one plays", until(lambda: b.pos() > .5) and pid() != first, b.all)
    b.call("Close"); check("closed by its app", until(lambda: not film(), 4), film())
    check("which isn't told of it", "Closed" not in b.heard, b.all)
    second = pid(); b.open(green, "Soon after"); check("the same process while it is there", until(lambda: b.pos() > .5) and pid() == second, (second, pid()))
    b.call("Close"); check("then it ends by itself", until(lambda: not there(), 9), there())
    check("all of it", until(lambda: not os.path.exists(f"/proc/{second}"), 3), second)
    b.open(run + "/none.mp4", "Nothing"); check("a film that isn't there: failed", until(lambda: "Failed" in b.heard, 8), b.all)
    b.call("Close"); until(lambda: not there(), 9)
    # A package that only says it is the player.
    d = f"{run}/home/.local/share/stillwater/plugins/dev.example.player"; os.makedirs(d)
    j = json.load(open(root + "/packages/player/manifest.json")); j["id"] = "dev.example.player"; json.dump(j, open(d + "/manifest.json", "w"))
    subprocess.run(["cp", root + "/build/plugin-pkg/dev.stillwater.player/app.wasm", d])
    conf = f"{run}/config/stillwater/plugins.json"; was = json.load(open(conf)) if os.path.exists(conf) else {}
    now = json.loads(json.dumps(was)); now.setdefault("enabled", {})["dev.example.player"] = {"permissions": []}; json.dump(now, open(conf, "w")); spin(1)
    r = subprocess.run(["timeout", "6", root + "/build/tools/app-host/stillwater-app", "dev.example.player", "player"], capture_output=True, text=True, env={**os.environ, "STILLWATER_WASM_LIB": root + "/target/release/libstillwater_wasm.so"})
    check("a stranger's package is no player", not there() and "loaded in" in r.stderr, r.stderr[-300:])
    # Turned off.
    now = json.loads(json.dumps(was)); now.get("enabled", {}).pop("dev.stillwater.player", None); json.dump(now, open(conf, "w")); spin(1.5)
    try: b.open(green); said = "no error"
    except GLib.Error as e: said = e.message
    check("turned off: the app is told that there is no player", said != "no error", said)

def mpris():
    name, at, player = "org.mpris.MediaPlayer2.stillwater_video", "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player"
    def has(): return look.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", GLib.Variant("(s)", (name,)), None, 0, 2000, None).unpack()[0]
    def prop(key, face=player): return look.call_sync(name, at, "org.freedesktop.DBus.Properties", "Get", GLib.Variant("(ss)", (face, key)), None, 0, 3000, None).unpack()[0]
    def call(method, sig=None, *a): look.call_sync(name, at, player, method, GLib.Variant(sig, a) if sig else None, None, 0, 3000, None)
    def is_(key, want): return until(lambda: prop(key) == want, 3)
    check("not there before a stream", not has())
    o = Owner(); more = {"title": GLib.Variant("s", "Probe Movie"), "subtitle": GLib.Variant("s", "S1 E2 · The Test"), "thumb": GLib.Variant("s", "https://image.example/poster.jpg"),
        "appId": GLib.Variant("s", "sw.dev.stillwater.watchlist.watchlist"), "identity": GLib.Variant("s", "Watchlist")}
    o.open(green, **more); until(lambda: o.pos() > 1)
    check("there with one", has())
    who = [prop(k, "org.mpris.MediaPlayer2") for k in ("Identity", "DesktopEntry")]
    check("named after the app", who == ["Watchlist", "sw.dev.stillwater.watchlist.watchlist"], who)
    m = prop("Metadata"); check("what plays", m.get("xesam:title") == "Probe Movie" and m.get("xesam:artist") == ["S1 E2 · The Test"] and m.get("mpris:artUrl") == "https://image.example/poster.jpg" and 59 <= m.get("mpris:length", 0) / 1e6 <= 61, m)
    check("playing, can seek", prop("PlaybackStatus") == "Playing" and prop("CanSeek"))
    a = prop("Position"); spin(1.5); check("the position moves", 1e6 < prop("Position") - a < 2.5e6, (a, prop("Position")))
    dump = msg("plugin", "uiservice", "dump"); check("the bar's media reader sees it", "Probe Movie" in dump, dump[:600])
    call("Pause"); check("Pause", is_("PlaybackStatus", "Paused")); a = prop("Position"); spin(1); check("it stands still", abs(prop("Position") - a) < 2e5)
    call("PlayPause"); check("PlayPause", is_("PlaybackStatus", "Playing"))
    call("Pause"); is_("PlaybackStatus", "Paused"); call("Play"); check("Play", is_("PlaybackStatus", "Playing"))
    seeks = []; look.signal_subscribe(None, player, "Seeked", at, None, 0, lambda *a: seeks.append(a[5].unpack()[0]))
    call("SetPosition", "(ox)", m["mpris:trackid"], 25_000_000); check("SetPosition", until(lambda: 24.5e6 < prop("Position") < 28e6, 3), prop("Position"))
    call("Seek", "(x)", -10_000_000); check("Seek", until(lambda: 14.5e6 < prop("Position") < 18e6, 3), prop("Position"))
    check("both told", until(lambda: len(seeks) >= 2, 2), seeks)
    look.call_sync(name, at, "org.freedesktop.DBus.Properties", "Set", GLib.Variant("(ssv)", (player, "Volume", GLib.Variant("d", .4))), None, 0, 3000, None)
    check("the volume", until(lambda: abs(prop("Volume") - .4) < .02, 3), prop("Volume"))
    call("Stop"); check("Stop: the app hears of it", until(lambda: o.heard.get("Closed") == ("user",), 3), o.all); check("the name goes", until(lambda: not has(), 3))
    o.open(green, mprisName=GLib.Variant("s", "org.mpris.MediaPlayer2.sw_probe")); until(lambda: o.pos() > .5); check("an app with its own: none", not has())
    o.open(green, identity=GLib.Variant("s", "")); until(lambda: o.pos() > .5); check("an app with no name: Video", until(has, 3) and prop("Identity", "org.mpris.MediaPlayer2") == "Video")
    # What one stream is sent with is no other's.
    import http.server, threading
    asked = []
    class H(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a): super().__init__(*a, directory=run)
        def log_message(self, *a): pass
        def do_GET(self): asked.append(dict(self.headers.items())); super().do_GET()
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
    web = GLib.Variant("s", f"http://127.0.0.1:{srv.server_port}/green.mp4")
    o.open(green, videoUrl=web, mpvOptions=GLib.Variant("as", ["ao=null", "http-header-fields=X-Secret: one", "referrer=http://one.example/"])); until(lambda: o.pos() > .5)
    check("a stream's own headers are sent", asked and all(a.get("X-Secret") == "one" and a.get("Referer") == "http://one.example/" for a in asked), asked)
    asked.clear(); o.open(green, videoUrl=web); until(lambda: o.pos() > .5)
    check("and not with the next one", asked and all("X-Secret" not in a and not a.get("Referer") and a.get("Host") for a in asked), asked)
    o.gone(); check("its app gone: gone", until(lambda: not has(), 4))

try: {"window": window, "full": full, "small": small, "life": life, "mpris": mpris}[part]()
except Exception: print("FAIL " + part + " broke off: " + traceback.format_exc().replace("\n", " | "))
print("finished", flush=True)
