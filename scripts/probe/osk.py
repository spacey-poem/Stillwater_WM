"""What osk.sh does with the on-screen keyboard: PART ROOT OUT, inside its session."""
import json
import os
import re
import socket
import subprocess as sp
import sys
import time

part, root, out = sys.argv[1:4]
core = os.environ["MSC_BIN"]
run = os.environ["XDG_RUNTIME_DIR"]


def msg(*a):
    return sp.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout


sock = socket.socket(socket.AF_UNIX)
sock.connect(os.environ.get("MYSHELL_CORE_SOCKET") or f"{run}/myshell-core-{os.environ['WAYLAND_DISPLAY']}.sock")


def tell(**req):
    sock.sendall((json.dumps(req) + "\n").encode())
    sock.recv(65536)


wm = socket.socket(socket.AF_UNIX)
wm.connect(f"{run}/myshell-wm.sock")
wm.sendall(b"HELLO probe 0\n")


def ipc(line):
    wm.sendall((line + "\n").encode())
    time.sleep(0.3)


def check(name, ok, said=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else f": {str(said)[-600:]}"), flush=True)


def until(f, secs=4.0):
    end = time.time() + secs
    while time.time() < end:
        if v := f():
            return v
        time.sleep(0.1)
    return f()


def shot(name):
    """The whole monitor, the keyboard too (captures leave it out)."""
    d = f"{out}/shots"
    for f in os.listdir(d):
        os.unlink(f"{d}/{f}")
    msg("pointer", 5, 5), msg("pointer", 6, 6)
    open(f"{d}/shot", "w").close()
    until(lambda: any(f.endswith(".png") for f in os.listdir(d)), 3)
    time.sleep(0.15)
    for f in os.listdir(d):
        if f.endswith(".png"):
            os.rename(f"{d}/{f}", f"{out}/{name}.png")


def grab(name):
    sp.run(["timeout", "5", "grim", f"{out}/{name}.png"])


def touch(what, i=0, x=0, y=0):
    tell(type="test_touch", what=what, id=i, x=round(float(x), 1), y=round(float(y), 1))


def slide(x, y, dx, dy, steps=8, i=0):
    touch("down", i, x, y)
    for s in range(1, steps + 1):
        touch("move", i, x + dx * s / steps, y + dy * s / steps)
        time.sleep(0.015)
    touch("up", i)


def windows():
    return json.loads(msg("plugin", "windows"))


def window(app):
    return next((w for s in windows()["workspaces"] for w in s["windows"] if w["app_id"] == app), None)


def box(app):
    w = window(app)
    return w["x"], w["y"], w["width"], w["height"]


def launcher():
    return re.search(r"^start \d+,", msg("plugin", "skiabar", "state"), re.M)


class Keyboard:
    """What the shell says of it: where it is, each key's place on the monitor and what it shows."""

    def __init__(self):
        lines = msg("plugin", "osk").splitlines()
        self.where, self.keys, self.off = lines[0] if lines else "", {}, 0
        if m := re.match(r"(\w+) (-?\d+),(-?\d+) (\d+)x(\d+)", self.where):
            self.edge, self.box = m[1], tuple(map(int, m.groups()[1:]))
            self.off = self.box[2] if self.edge == "left" else 0  # (its px start where the room it takes ends)
            self.down_ = self.box[3] if self.edge == "top" else 0
        for l in lines[1:]:
            _, code, x, y, face, *state = l.split(" ")
            self.keys.setdefault(int(code), (int(x) + self.off, int(y) + self.down_, face, state))

    def down(self, code, i=0):
        touch("down", i, *self.keys[code][:2])

    def tap(self, *codes, i=0):
        for c in codes:
            self.down(c, i)
            time.sleep(0.03)
            touch("up", i)
            time.sleep(0.05)


FN, HIDE = 0x1000, 0x1001
touch("cancel")


class Probe:
    def __init__(self, app, **env):
        self.log, self.app = f"{out}/{app}.log", app
        self.p = sp.Popen([f"{root}/build/probe/key_probe", "100"], stdout=open(self.log, "w"), env={**os.environ, "PROBE_APP_ID": app, **env})
        until(lambda: window(app))
        time.sleep(0.8)

    def heard(self, f, wait=0.25):
        n = len(open(self.log).read())
        f()
        time.sleep(wait)
        return [re.sub(r"^key ", "", l) for l in open(self.log).read()[n:].splitlines() if l.startswith("key ")]


def up(secs=1.5):
    return until(lambda: Keyboard().where != "closed", secs)


def gone(secs=2):
    return until(lambda: Keyboard().where == "closed", secs)


W, H = 1280, 800
TILE = (0.5, 0.52)  # of the shortcuts' popout
if part == "dock":
    a, b = Probe("probe.a"), Probe("probe.b")
    was = box("probe.a"), box("probe.b")
    check("closed as shipped", Keyboard().where == "closed", Keyboard().where)
    # Its tile among the shortcuts: tapped one after the other till it is there.
    msg("plugin", "skiabar", "shortcuts"); time.sleep(0.7)
    m = re.search(r"open at (-?\d+),(-?\d+) (\d+)x(\d+)", msg("plugin", "skiabar", "shortcuts"))
    sx, sy, sw, sh = map(int, m.groups())
    shot("shortcuts")
    touch("down", 0, sx + sw * TILE[0], sy + sh * TILE[1]); touch("up")
    time.sleep(1)
    k = Keyboard()
    shot("right")
    check("the shortcut brings it up", k.where != "closed", k.where)
    msg("plugin", "osk", "open"); time.sleep(0.6)
    k = Keyboard()
    x, y, w, h = k.box
    check("at the right edge, as high as the screen", k.edge == "right" and x + w == W and (y, h) == (0, H), k.where)
    now = box("probe.a"), box("probe.b")
    check("the windows make room", all(r[0] + r[2] <= x for r in now) and now != was, (was, now, k.where))
    # Its rows go from left to right, the space bar's at the edge; a row runs from the bottom up.
    ks = k.keys
    check("turned: its bottom row along the edge", ks[2][0] < ks[16][0] < ks[30][0] < ks[44][0] < ks[57][0], ks)
    check("and a row runs upwards", ks[16][1] > ks[17][1] > ks[25][1], ks)
    heard = b.heard(lambda: k.tap(30))
    check("it types", heard == ["30 down", "30 up"], heard)
    # Full screen is what is left.
    msg("key", "0x1008ffb8"); time.sleep(1)
    shot("full")
    f = next((w for s in windows()["workspaces"] for w in s["windows"] if w.get("fullscreen")), None)
    check("full screen is what is left", f and f["width"] == x and f["height"] == H, f)
    msg("key", "0x1008ffb8"); time.sleep(0.8)
    # What is captured is what is left, the keyboard isn't in it.
    grab("captured")
    from PIL import Image
    im = Image.open(f"{out}/captured.png").size
    s = im[1] / H
    check("a capture is what is left", abs(im[0] / s - x) < 2 or abs(im[0] / s - W) < 2, im)
    ipc("SET_INPUT osk_left 1"); time.sleep(0.9)
    k = Keyboard()
    shot("left")
    check("at the left edge", k.edge == "left" and k.box[0] == -k.box[2], k.where)
    ks = k.keys
    check("turned the other way", ks[2][0] > ks[16][0] > ks[57][0] and ks[16][1] < ks[17][1], ks)
    heard = b.heard(lambda: k.tap(30, 48))
    check("it types there too", heard == ["30 down", "30 up", "48 down", "48 up"], heard)
    k.tap(HIDE); time.sleep(0.9)
    shot("closed")
    check("its own key puts it away", Keyboard().where == "closed", Keyboard().where)
    check("and the windows are back", (box("probe.a"), box("probe.b")) == was, (was, box("probe.a"), box("probe.b")))
elif part == "upright":
    a = Probe("probe.a")
    msg("plugin", "osk", "open"); time.sleep(0.7)
    ipc("SET_MONITOR_TRANSFORM headless 90"); time.sleep(1.6)
    k = Keyboard()
    shot("upright")
    x, y, w, h = k.box
    check("at the bottom of an upright screen", k.edge == "bottom" and (x, w) == (0, H) and y + h == W, k.where)
    r = box("probe.a")
    check("the window over it", r[1] + r[3] <= y, (r, k.where))
    heard = a.heard(lambda: k.tap(16, 57))
    check("it types", heard == ["16 down", "16 up", "57 down", "57 up"], heard)
    ipc("SET_MONITOR_TRANSFORM headless normal"); time.sleep(1.6)
    k = Keyboard()
    shot("back")
    check("and back at the side", k.edge == "right" and k.box[3] == H and k.box[0] + k.box[2] == W, k.where)
elif part == "menu":
    a = Probe("probe.a")
    was = box("probe.a")

    def rows():
        """The open menu's rows, from the top."""
        m = until(lambda: re.search(r"^oskmenu (-?\d+),(-?\d+) (\d+)x(\d+)", msg("plugin", "skiabar", "state"), re.M), 2)
        if not m:
            return None
        time.sleep(0.5)
        x, y, w, h = map(int, m.groups())
        return [(x + w / 2, y + 21 + 36 * i) for i in range(3)]

    def click(x, y, *which):
        msg("pointer", int(x), int(y)); time.sleep(0.12)
        for how in ("press", "release"):
            msg("pointer", int(x), int(y), how, *which)
        time.sleep(0.3)

    def button():
        """Its icon on the bar."""
        r = msg("plugin", "skiabar", "target", "sc:keyboard").split()
        if len(r) >= 4 and r[0].lstrip("-").isdigit():
            x, y, w, h = map(int, r[:4])
            return x + w / 2, y + h / 2

    shut = lambda: "oskmenu shut" in msg("plugin", "skiabar", "state")
    # Among the shortcuts: a right click on its tile.
    m = re.search(r"open at (-?\d+),(-?\d+) (\d+)x(\d+)", msg("plugin", "skiabar", "shortcuts"))
    time.sleep(0.8)
    sx, sy, sw, sh = map(int, m.groups())
    click(sx + sw * TILE[0], sy + sh * TILE[1], "right")
    r = rows()
    shot("menu")
    check("a right click on its tile: the menu", r and Keyboard().where == "closed", r)
    click(*r[1])
    check("Left picked: the menu is gone, no keyboard by itself", shut() and Keyboard().where == "closed", Keyboard().where)
    msg("plugin", "osk", "open"); time.sleep(0.9)
    k = Keyboard()
    check("and that is where it comes", k.edge == "left", k.where)
    # On the bar, a finger held.
    msg("plugin", "osk", "close"); time.sleep(0.8)
    msg("plugin", "skiabar", "shortcuts"); time.sleep(0.8)
    # (Its tile's pin: the tile is 96 wide, 76 high, the pin in its top right corner.)
    col, row = int(TILE[0] * 3), int((sh * TILE[1] - 52) // 84)
    click(sx + 12 + col * 104 + 82, sy + 52 + row * 84 + 14); time.sleep(0.5)
    shot("pinned")
    msg("key", "0xff1b"); time.sleep(0.6)
    msg("plugin", "osk", "open"); time.sleep(0.9)
    k = Keyboard()
    b = button()
    check("on the bar", b, msg("plugin", "skiabar", "target", "sc:keyboard"))
    b = b[0] + (k.box[2] if k.edge == "left" else 0), b[1]
    touch("down", 0, *b); time.sleep(1); touch("up"); time.sleep(0.2)
    m = rows()
    shot("held")
    check("held with a finger: the menu", m, msg("plugin", "skiabar", "state")[-300:])
    m = [(x + k.box[2], y) for x, y in m]
    touch("down", 0, *m[2]); touch("up"); time.sleep(0.9)
    k = Keyboard()
    shot("floating")
    check("Floating: it floats", k.where.startswith("floating"), k.where)
    check("the windows have all the room", box("probe.a") == was, (was, box("probe.a")))
    click(*button(), "right")
    m = rows()
    shot("floating-menu")
    msg("key", "0xff1b"); time.sleep(0.4)
    check("Escape shuts the menu alone", m and shut() and Keyboard().where != "closed", (m, Keyboard().where))
    click(*button(), "right"); click(*rows()[0]); time.sleep(0.8)
    check("Right: docked again", Keyboard().edge == "right", Keyboard().where)
    click(*button())
    check("a click still puts it away", gone(), Keyboard().where)
    ipc("SET_MONITOR_TRANSFORM headless 90"); time.sleep(1.8)
    click(*button(), "right"); r = rows()
    shot("upright-menu")
    click(*r[1])
    msg("plugin", "osk", "open"); time.sleep(0.9)
    k = Keyboard()
    shot("top")
    check("an upright screen: Top", k.edge == "top" and k.box[2] == H and k.box[1] == -k.box[3], k.where)
    ks = k.keys
    check("upright there", ks[2][1] < ks[16][1] < ks[57][1] and ks[16][0] < ks[17][0], ks)
    h = a.heard(lambda: k.tap(16, 57))
    check("it types there", h == ["16 down", "16 up", "57 down", "57 up"], h)
    ipc("SET_MONITOR_TRANSFORM headless normal"); time.sleep(1.6)
    check("wide again: at its own side", Keyboard().edge == "right", Keyboard().where)
elif part == "type":
    a = Probe("probe.a")
    msg("plugin", "osk", "open"); time.sleep(0.8)
    k = Keyboard()
    check("keys say what they type", k.keys[30][2] == "a" and k.keys[2][2] == "1", k.keys)
    h = a.heard(lambda: k.tap(42, 30, 30))
    check("Shift for one key", h == ["42 down", "30 down", "30 up", "42 up", "30 down", "30 up"], h)
    k.tap(42); time.sleep(0.15)
    n = Keyboard()
    shot("shift")
    check("the keys show it", n.keys[30][2] == "A" and n.keys[3][2] == "@" and "next" in n.keys[42][3], n.keys)
    k.tap(42, 42, 42); time.sleep(0.15)
    check("twice: it stays", "locked" in Keyboard().keys[42][3], Keyboard().keys[42])
    h = a.heard(lambda: k.tap(30, 48, 42, 46))
    check("till it is tapped again", h == ["42 down", "30 down", "30 up", "42 up", "42 down", "48 down", "48 up", "42 up", "46 down", "46 up"], h)

    def held():
        k.down(29, 0)
        k.tap(46, 47, i=1)
        touch("up", 0)

    h = a.heard(held)
    check("Ctrl held by another finger", h == ["29 down", "46 down", "46 up", "47 down", "47 up", "29 up"], h)

    def thumbs():
        k.down(33, 0), k.down(36, 1)
        touch("up", 0), touch("up", 1)

    h = a.heard(thumbs)
    check("two thumbs", h == ["33 down", "36 down", "33 up", "36 up"], h)

    def long():
        k.down(14)
        time.sleep(0.6)
        shot("down")
        touch("up")

    h = a.heard(long)
    check("a key is down as long as the finger", h == ["14 down", "14 up"], h)
    h = a.heard(lambda: k.tap(FN, 14, FN, 105))
    check("Fn", h == ["111 down", "111 up", "102 down", "102 up"], h)
    h = a.heard(lambda: (k.tap(58), time.sleep(0.2)))
    n = Keyboard()
    check("Caps Lock", h == ["58 down", "58 up"] and n.keys[30][2] == "A" and n.keys[2][2] == "1", (h, n.keys))
    k.tap(58)
    # A mouse is a finger too, and takes no focus.
    x, y = k.keys[20][:2]

    def mouse():
        msg("pointer", x, y), msg("pointer", x, y, "press"), msg("pointer", x, y, "release")

    h = a.heard(mouse, 0.4)
    check("the mouse", h == ["20 down", "20 up"], h)
elif part == "german":
    a = Probe("probe.a")
    msg("plugin", "osk", "open"); time.sleep(0.8)
    k = Keyboard()
    shot("german")
    check("another layout: its letters, AltGr and the key beside Shift", k.keys.get(40, ("", "", ""))[2] == "ä" and 100 in k.keys and 86 in k.keys, k.keys)
    k.tap(100); time.sleep(0.15)
    check("AltGr's characters", Keyboard().keys[16][2] == "@", Keyboard().keys[16])
    h = a.heard(lambda: k.tap(16))
    check("and it is sent", h == ["100 down", "16 down", "16 up", "100 up"], h)
elif part == "shell":
    a = Probe("probe.a")
    msg("plugin", "osk", "open"); time.sleep(0.8)
    k = Keyboard()
    h = a.heard(lambda: (k.tap(125), time.sleep(0.1), k.tap(125), time.sleep(0.9)))
    check("Super twice is Super", h == ["125 down", "125 up"], h)
    h = a.heard(lambda: k.tap(31, 18, 20))
    time.sleep(0.6)
    shot("launcher")
    p = msg("plugin", "palette", "status")
    check("which opens the palette: typed into it, not closed by it, not into the app", 'box "set"' in p and h == [], (h, p))
    k.tap(1); time.sleep(0.6), k.tap(1); time.sleep(0.6)
    msg("plugin", "overlay", "test"); time.sleep(1)
    h = a.heard(lambda: k.tap(30, 48))
    shot("card"), grab("captured")
    check("a card has the keys", h == [], h)
    k.tap(1); time.sleep(0.9)
    h = a.heard(lambda: k.tap(30))
    check("Escape closed the card", h == ["30 down", "30 up"], h)
    # A finger on a key while the interface is loaded again: nothing stays down.
    h = a.heard(lambda: (k.down(30), time.sleep(0.2), msg("plugin", "reload"), time.sleep(2.5), touch("up")))
    check("a reload lets go of the key", h == ["30 down", "30 up"], h)
    n = Keyboard()
    shot("reload")
    check("and it is there again", n.where == k.where, n.where)
    h = a.heard(lambda: n.tap(48))
    check("typing on", h == ["48 down", "48 up"], h)
elif part == "float":
    a = Probe("probe.a")
    was = box("probe.a")
    ipc("SET_INPUT osk_float 1")
    msg("plugin", "osk", "open"); time.sleep(0.8)
    k = Keyboard()
    shot("float")
    x, y, w, h = k.box
    check("small, over the windows", k.edge == "floating" and w < 700 and box("probe.a") == was, (k.where, box("probe.a")))
    n = a.heard(lambda: k.tap(30))
    check("it types", n == ["30 down", "30 up"], n)
    slide(x + 100, y + 12, -200, -250); time.sleep(0.4)
    m = Keyboard()
    check("moved by its top", m.box == (x - 200, y - 250, w, h), (k.where, m.where))
    x, y, w, h = m.box
    slide(x + w - 16, y + 12, 120, -80); time.sleep(0.4)
    m = Keyboard()
    shot("bigger")
    check("resized by the corner", m.box == (x, y - 80, w + 120, h + 80), m.where)
    slide(x + w + 104, m.box[1] + 12, -900, 900); time.sleep(0.4)
    s = Keyboard()
    shot("small")
    check("not smaller than fingers are", s.box[2] >= 420 and s.box[3] >= 190, s.where)
    s.tap(HIDE); time.sleep(0.8)
    check("put away", Keyboard().where == "closed", Keyboard().where)
    msg("plugin", "reload"); time.sleep(2.5)
    msg("plugin", "osk", "open"); time.sleep(0.8)
    k = Keyboard()
    check("where it was left", k.box == s.box, (s.where, k.where))
    t = list(map(int, re.findall(r"-?\d+", msg("plugin", "skiabar", "target", "start"))[:4]))
    touch("down", 0, t[0] + t[2] / 2, t[1] + t[3] / 2); touch("up"); time.sleep(0.9)
    h = a.heard(lambda: k.tap(31, 18, 20), 0.6)
    shot("launcher")
    check("over the launcher, typed into it", launcher() and h == [], h)
elif part == "lock":
    a = Probe("probe.a")
    msg("plugin", "osk", "open"); time.sleep(0.8)
    k = Keyboard()
    k.down(30); time.sleep(0.2)
    h = a.heard(lambda: (ipc("LOCK"), time.sleep(3)))
    check("a key held as it locks goes up", h in (["30 up"], []), h)
    touch("up")
    shot("locked")
    h = a.heard(lambda: k.tap(48))
    check("nothing is typed there", h == [], h)
    for c in (19, 23, 34, 35, 20, 28):
        msg("realkey", c); time.sleep(0.05)
    time.sleep(2)
    shot("after")
    check("unlocked it is where it was", Keyboard().where == k.where, Keyboard().where)
    h = a.heard(lambda: k.tap(48))
    check("and types, with nothing held", h == ["48 down", "48 up"], h)
elif part == "settings":
    sp.Popen([f"{root}/build/tools/settings/stillwater-settings", "--page", "keys#screen_keyboard"], stdout=open(f"{out}/app.log", "w"), stderr=sp.STDOUT)
    time.sleep(4)
    msg("plugin", "osk", "open"); time.sleep(0.9)
    shot("settings")
    ipc("SET_INPUT osk_float 1"); time.sleep(3)
    shot("settings-float")
    check("floating", Keyboard().edge == "floating", Keyboard().where)


def app():
    sp.Popen([f"{root}/build/tools/autocorrect/myshell-autocorrect"], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    time.sleep(0.6)
    field = open(f"{out}/field.log", "w")
    sp.Popen([f"{root}/build/probe/field_probe", "100"], stdout=field)
    until(lambda: window("probe.field"))
    time.sleep(0.8)


def at(what):
    x, y, w, h = box("probe.field")
    return {"text": (x + 200, y + h * 0.25), "password": (x + 200, y + h * 0.75), "none": (x + w - 50, y + h * 0.5)}[what]


def tap(x, y):
    touch("down", 0, x, y); time.sleep(0.04); touch("up")


def click(x, y):
    for how in ("press", "release"):
        msg("pointer", int(x), int(y), how)


def heard(f):
    n = len(open(f"{out}/field.log").read())
    f(); time.sleep(0.25)
    return [l[4:] for l in open(f"{out}/field.log").read()[n:].splitlines() if l.startswith("key ")]


def never(secs=0.9):
    time.sleep(secs)
    return Keyboard().where == "closed"


if part == "auto":
    app()
    check("nothing yet", never(0.2), Keyboard().where)
    tap(*at("text"))
    check("a field touched: it comes", up() and "for-app" in Keyboard().where, Keyboard().where)
    time.sleep(0.7); shot("text"); k = Keyboard()
    h = heard(lambda: k.tap(30))
    check("and types into it", h == ["30 down", "30 up"], h)
    check("where keys look pressed", "quiet" not in k.where, k.where)
    tap(*at("password")); time.sleep(0.6)
    k = Keyboard()
    check("a password's: it stays, quiet", "quiet" in k.where, k.where)
    k.down(31); time.sleep(0.2); shot("secret-down"); touch("up"); time.sleep(0.2); shot("secret")
    from PIL import Image, ImageChops
    x, y, w, h = k.box
    d = ImageChops.difference(*(Image.open(f"{out}/{n}.png").convert("RGB").crop((x, y, x + w, y + h)) for n in ("secret-down", "secret"))).getbbox()
    check("a key held looks like all others", d is None, d)
    ipc("SET_INPUT osk_secret 1"); time.sleep(0.3)
    k.down(31); time.sleep(0.2); shot("shown"); touch("up")
    d = ImageChops.difference(*(Image.open(f"{out}/{n}.png").convert("RGB").crop((x, y, x + w, y + h)) for n in ("shown", "secret"))).getbbox()
    check("unless that is wanted", d is not None and "quiet" not in Keyboard().where, d)
    ipc("SET_INPUT osk_secret 0")
    tap(*at("none"))
    check("the field left: it goes", gone(), Keyboard().where)
    time.sleep(0.6); tap(*at("text")); up(); time.sleep(0.7)
    Keyboard().tap(HIDE)
    check("put away by hand", gone() and never(), Keyboard().where)
    msg("plugin", "reload"); time.sleep(2.5)
    check("nor does a reload bring it", Keyboard().where == "closed", Keyboard().where)
    time.sleep(0.4); tap(*at("text"))
    check("the same field touched again: there", up(), Keyboard().where)
    time.sleep(0.5); msg("plugin", "reload"); time.sleep(2.5)
    check("a reload keeps it", "for-app" in Keyboard().where, Keyboard().where)
    tap(*at("none"))
    check("and it still goes with the field", gone(), Keyboard().where)
    msg("plugin", "osk", "open"); time.sleep(0.8)
    tap(*at("text")); time.sleep(0.4); tap(*at("none")); time.sleep(1)
    check("one that was asked for stays", Keyboard().where != "closed", Keyboard().where)
    msg("plugin", "osk", "close"); time.sleep(0.8)
    x, y = at("text")
    msg("pointer", int(x), int(y)); click(x, y)
    check("the mouse: not as shipped", never(), Keyboard().where)
    x, y = at("none"); click(x, y); time.sleep(0.2)
    ipc("SET_INPUT osk_auto 2")
    x, y = at("text"); click(x, y)
    check("clicked too, if so chosen", up(), Keyboard().where)
    time.sleep(0.7); x, y = at("none"); click(x, y); gone(); time.sleep(0.6)
    ipc("SET_INPUT osk_auto 0"); tap(*at("text"))
    check("never, if so chosen", never(), Keyboard().where)
    ipc("SET_INPUT osk_auto 1"); tap(*at("none")); time.sleep(0.3)
    x, y = map(float, at("text"))
    for w, p in (("move", 0), ("down", 0.4), ("up", 0), ("gone", 0)):
        tell(type="test_pen", what=w, x=x, y=y, pressure=p); time.sleep(0.05)
    check("a pen", up(), Keyboard().where)
    time.sleep(0.6); tap(*at("none")); gone(); time.sleep(0.5)
    tap(*at("text")); up(); time.sleep(0.5); Keyboard().tap(HIDE); gone()
    b = Probe("probe.b"); time.sleep(0.3); b.p.kill(); time.sleep(0.4)
    check("the window has the keyboard again, nobody touched it", never(), Keyboard().where)
elif part == "fields":
    a = Probe("probe.a")
    msg("realkey", 125); time.sleep(1)
    check("the palette by a key: it stays away", never(0.4), Keyboard().where)
    shot("palette")
    for y in range(60, 330, 20):  # its box: from the top down, till one is it
        tap(W / 2, y); time.sleep(0.25)
        if Keyboard().where != "closed":
            break
    check("its box touched", up(0.6) and "for-shell" in Keyboard().where, (Keyboard().where, y))
    time.sleep(0.6); shot("palette-keys"); k = Keyboard()
    k.tap(31, 18, 20); time.sleep(0.3)
    check("typed into", 'box "set"' in msg("plugin", "palette", "status"), msg("plugin", "palette", "status")[:200])
    msg("realkey", 1); time.sleep(0.4); msg("realkey", 1)
    check("closed: it goes", gone(), Keyboard().where)
    time.sleep(0.5)
    msg("plugin", "polkit"); msg("plugin", "polkit", "test"); time.sleep(1)
    shot("card")
    check("a card by itself: not", never(0.3), Keyboard().where)
    for y in range(300, 560, 16):
        tap(W / 2 - 40, y); time.sleep(0.2)
        if Keyboard().where != "closed":
            break
    check("its password touched", up(0.6), y)
    time.sleep(0.7); shot("card-keys"); k = Keyboard()
    check("quiet there", "quiet" in k.where and "for-shell" in k.where, k.where)
    h = a.heard(lambda: k.tap(30, 48))
    check("no app hears it", h == [], h)
    shot("card-typed")
    msg("plugin", "polkit", "close")
    check("the card gone: it too", gone(), Keyboard().where)
elif part == "popouts":
    import shutil
    a, home = Probe("probe.a"), os.environ["HOME"] + "/.local/share/stillwater/plugins"
    hello, pool, tide = "dev.stillwater.hello", "dev.example.tidepool", "dev.example.tidebar"
    os.makedirs(home, exist_ok=True)
    for p in (hello, pool, tide):
        shutil.copytree(f"{root}/build/plugin-pkg/{p}", f"{home}/{p}")
    until(lambda: all(p in msg("plugin", "pkg", "list") for p in (hello, pool, tide)), 12)
    for p in (hello, pool):
        msg("plugin", "pkg", "enable", p)
    box = lambda s: tuple(map(int, re.search(r" at (-?\d+),(-?\d+) (\d+)x(\d+)", s).groups()))
    card = lambda: msg("plugin", "pkg", "popout")
    shut = lambda: " at " not in card()

    def open_(key, press=tap):
        until(lambda: re.match(r"-?\d+ -?\d+ [1-9]", msg("plugin", "skiabar", "target", key)), 6)
        x, y, w, h = map(int, msg("plugin", "skiabar", "target", key).split()[:4])
        msg("pointer", x + w // 2, y + h // 2) if press is click else None
        press(x + w // 2, y + h // 2)
        until(lambda: not shut(), 3); time.sleep(0.8)

    def spot(name, id=pool):  # a control of the popout, on the screen as it is now
        m = re.search(rf"\b{name}=(-?\d+),(-?\d+),(\d+),(\d+)", msg("plugin", "pkg", "run", f"{id}/state"))
        x, y, w, h = map(int, m.groups())
        bx, by, *_ = box(card())
        return bx + x + w / 2, by + y + h / 2

    # The host's own field: nothing asked of the plugin.
    open_(f"status:ext:{hello}/hello")
    check("a plugin's popout opened by a finger: nothing yet", not shut() and never(0.3), (Keyboard().where, card()))
    x, y, w, h = box(card()); tap(x + w / 2, y + h - 80)
    check("its field touched: it comes", up() and "for-shell" in Keyboard().where and not shut(), (Keyboard().where, card()))
    time.sleep(0.7); k = Keyboard()
    h = a.heard(lambda: k.tap(30, 48))
    time.sleep(0.2); shot("host-field")
    check("no app hears it, the popout is still there", h == [] and not shut(), (h, card()))
    x, y, w, h = box(card()); tap(x + w - 6, y + h - 6)
    check("a touch beside the field: it goes", gone() and not shut(), (Keyboard().where, card()))
    msg("realkey", 1); time.sleep(0.6)
    # A field egui draws: the bridge says where (controls.text-input).
    open_(f"status:ext:{pool}/pool")
    check("one that draws its field itself: nothing yet", not shut() and never(0.3), (Keyboard().where, card()))
    tap(*spot("button"))
    check("nor for a button in it", never(0.5), Keyboard().where)
    tap(*spot("field"))
    check("its field touched: it comes", up() and "for-shell" in Keyboard().where, Keyboard().where)
    time.sleep(0.7); Keyboard().tap(20, 23, 32, 18); time.sleep(0.3); shot("own-field")
    s = msg("plugin", "pkg", "run", f"{pool}/state")
    check("typed into", 'note="tide"' in s, s[:120])
    check("no key hidden there", "quiet" not in Keyboard().where, Keyboard().where)
    k = Keyboard(); x, y = k.keys[30][:2]
    msg("pointer", int(x), int(y)); click(x, y); time.sleep(0.3)
    s = msg("plugin", "pkg", "run", f"{pool}/state")
    check("by the mouse too, the popout stays", 'note="tidea"' in s and not shut(), (s[:120], card()))
    tap(*spot("secret")); time.sleep(0.6)
    check("a password's there: quiet", "quiet" in Keyboard().where, Keyboard().where)
    Keyboard().tap(30, 48); time.sleep(0.3); shot("own-secret")
    s = msg("plugin", "pkg", "run", f"{pool}/state")
    check("typed all the same", "secret=2" in s, s[:120])
    Keyboard().tap(HIDE)
    check("put away by hand", gone() and never() and not shut(), (Keyboard().where, card()))
    tap(*spot("field"))
    check("touched again: there", up(), Keyboard().where)
    time.sleep(0.6); msg("realkey", 1); time.sleep(0.2); msg("realkey", 1)
    check("the popout closed: it goes", gone() and shut(), (Keyboard().where, card()))
    time.sleep(0.5); open_(f"status:ext:{pool}/pool", click)
    x, y = spot("field"); msg("pointer", int(x), int(y)); click(x, y)
    check("the mouse: not as shipped", never(), Keyboard().where)
    msg("realkey", 1); msg("realkey", 1); time.sleep(0.6)
    # A bar's own launcher, whose search has the keyboard by itself.
    msg("plugin", "pkg", "enable", tide); msg("plugin", "barstyle", "ext-dev-example-tidebar-tide")
    until(lambda: "draws=true" in msg("plugin", "pkg", "run", f"{tide}/state"), 10); time.sleep(1)
    open_("start")
    check("a bar's own launcher: nothing yet", not shut() and never(0.3), (Keyboard().where, card()))
    pop = lambda: msg("plugin", "pkg", "run", f"{tide}/popout")
    at_ = re.search(r"\bsearch=(-?\d+),(-?\d+)", pop())  # (its middle)
    check("its search is found", at_, pop()[:300])
    if at_:
        bx, by, *_ = box(card())
        tap(bx + int(at_[1]), by + int(at_[2]))
        check("its search touched: it comes", up() and not shut(), (Keyboard().where, card()))
        time.sleep(0.7); Keyboard().tap(44, 44); time.sleep(0.4); shot("bar-launcher")
        check("and searches", "query 'zz'" in pop(), pop()[:200])
        msg("realkey", 1); time.sleep(0.2); msg("realkey", 1)
        check("closed: it goes", gone(), Keyboard().where)
elif part == "reader":
    path, log = "/tmp/msc-osk-said.sock", f"{out}/said.log"
    if os.path.exists(path): os.unlink(path)
    open(log, "w").close()
    sp.Popen([sys.executable, f"{root}/scripts/probe/speech_service.py", path, log])
    os.makedirs(os.environ["XDG_CONFIG_HOME"] + "/stillwater", exist_ok=True)
    open(os.environ["XDG_CONFIG_HOME"] + "/stillwater/speech.conf", "w").write("rate=20\nreader=1\n")
    app()
    said = lambda n=0: [l[4:] for l in open(log).read()[n:].splitlines() if l.startswith("SAY ")]
    until(lambda: said(), 14); time.sleep(1.5)

    def says(f, wait=0.7):
        n = len(open(log).read()); f(); time.sleep(wait)
        return said(n)

    s = says(lambda: (tap(*at("text")), up(), time.sleep(0.8)))
    k = Keyboard()
    check("said as it comes", "Keyboard" in s and "speaks" in k.where, (s, k.where))
    h, s = [], []
    h = heard(lambda: s.extend(says(lambda: k.down(30))))
    check("a finger on a key: said, not typed", s == ["a"] and h == [], (s, h))
    x, y = k.keys[31][:2]
    h = heard(lambda: s.extend(says(lambda: touch("move", 0, x, y))))
    check("moved to the next: that one", s[1:] == ["s"] and h == [], (s, h))
    h = heard(lambda: touch("up"))
    check("lifted: typed", h == ["31 down", "31 up"], h)
    h = heard(lambda: (k.down(30), time.sleep(0.1), touch("move", 0, 20, 400), time.sleep(0.1), touch("up")))
    check("lifted beside it: nothing", h == [], h)
    s = says(lambda: k.tap(42))
    check("Shift, and that it is on", s[-1:] == ["Shift, on"], s)
    s = says(lambda: k.tap(51))
    check("signs by their names", s and s[-1] in ("less than", "comma"), s)
    s = says(lambda: k.tap(14))
    check("Backspace", s == ["Backspace"], s)
    s = says(lambda: tap(*at("password")), 1)
    check("a password's: told that its keys aren't said", any("aren't said" in x for x in s), s)
    s = says(lambda: k.tap(18, 14))
    check("nor are they", "e" not in s and "Backspace" in s, s)
    s = says(lambda: (tap(*at("none")), gone(), time.sleep(0.5)))
    check("said as it goes", "Keyboard closed" in s, s)
elif part in ("lockkeys", "lockplain"):
    import threading
    path, asked = "/tmp/msc-osk-pin.sock", []
    pin = {"on": False}
    if os.path.exists(path): os.unlink(path)
    srv = socket.socket(socket.AF_UNIX); srv.bind(path); srv.listen(8)

    def serve():
        while True:
            c, _ = srv.accept()
            l = c.recv(400).decode().strip()
            w = l.split(" ")
            asked.append(l)
            ok = w[0] == "PIN" and pin["on"]
            c.sendall((("OK 4 3" if w[2:3] == ["?"] else "OK" if w[2:] == ["CHECK", "4821"] else "ERR auth") if ok else "ERR none").encode() + b"\n")
            c.close()

    threading.Thread(target=serve, daemon=True).start()
    logged = lambda: open(f"{out}/core.log", errors="replace").read()
    locked = lambda: logged().count("session locked") > logged().count("session unlocked")

    def lock():
        ipc("LOCK"); until(locked); time.sleep(1.5)

    class Lock:
        """The keyboard as the lock says it, in the test build's log."""
        def __init__(self, n):
            t = logged()
            i = [m.start() for m in re.finditer("stillwater-lock: keyboard ", t)]
            self.count = len(i)
            self.keys, self.where = {}, ""
            if len(i) > n:
                l = t[i[-1]:].splitlines()
                self.where = l[0][26:]
                for r in l[1:]:
                    m = re.search(r"key (\S+) (-?\d+) (-?\d+)$", r)
                    if not m: break
                    self.keys[m[1]] = (int(m[2]), int(m[3]))

        def tap(self, *ks):
            for k in ks:
                tap(*self.keys[str(k)]); time.sleep(0.08)

    seen = 0

    def comes(find, how=tap):
        """Taps down the middle from the bottom up till the field is it."""
        global seen
        for y in find:
            how(W / 2 - 60, y); time.sleep(0.3)
            l = Lock(seen)
            if l.where:
                seen = l.count
                time.sleep(0.8)
                return l
        return Lock(10 ** 6)

    rows = range(H - 60, H // 2, -22)
    if part == "lockplain":
        ipc("SET_INPUT osk_auto 2")
        lock(); shot("lock")
        l = comes(range(H - 60, H // 3, -22), click)
        shot("keys")
        check("without its drawing program, by the mouse: there", l.where.startswith("keys "), l.where)
        if l.keys:
            l.tap(19, 23, 34, 35, 20, 28)
            check("typed on: unlocked", until(lambda: not locked(), 5), "")
        time.sleep(1)
        ipc("SET_INPUT osk_top 1"); ipc("SET_MONITOR_TRANSFORM headless 90"); time.sleep(1.8)
        W, H = H, W
        lock()
        l = comes(range(H - 60, H // 3, -22)); shot("top")
        check("upright, at the top", l.where.startswith("keys 0,0 "), l.where)
        if l.keys:
            l.tap(19, 23, 34, 35, 20, 28)
            check("typed on there", until(lambda: not locked(), 5), "")
        sys.exit()
    lock(); shot("lock")
    l = comes(rows)
    shot("keys")
    check("its field touched: the lock's own keyboard, at the right", l.where.startswith("keys ") and l.keys.get("30", (0, 0))[0] > W * 0.6, l.where)
    check("the desktop's isn't there", Keyboard().where == "closed", Keyboard().where)
    if l.keys:
        l.tap(19, 23); time.sleep(0.3); shot("typed")
        l.tap(14, 14); time.sleep(0.2)
        l.tap(19, 23, 34, 35, 20); time.sleep(0.2); l.tap(28)
        check("typed on: unlocked", until(lambda: not locked(), 5), "")
    time.sleep(1.2)
    lock()

    def pen(x, y):
        for w, p in (("move", 0), ("down", 0.4), ("up", 0), ("gone", 0)):
            tell(type="test_pen", what=w, x=float(x), y=float(y), pressure=p); time.sleep(0.03)

    l = comes(rows, pen)
    check("a pen brings it", l.where != "", l.where)
    if l.keys:
        l.tap(4097); time.sleep(0.8); shot("hidden")
        check("put away: the field again", comes(rows).where != "", "")
    for c in (19, 23, 34, 35, 20, 28):
        msg("realkey", c); time.sleep(0.05)
    until(lambda: not locked()); time.sleep(1)
    pin["on"] = True
    lock(); shot("pin")
    l = comes(rows); shot("pad")
    check("a PIN: a number pad", l.where.startswith("pad "), (l.where, asked[-3:]))
    if l.keys:
        l.tap(1, "backspace", 4, 8, 2)
        time.sleep(0.2); shot("pad-typed")
        l.tap(1)
        check("the last digit unlocks", until(lambda: not locked(), 5), asked[-3:])
    time.sleep(1); pin["on"] = False
    ipc("SET_MONITOR_TRANSFORM headless 90"); time.sleep(1.6)
    W, H = H, W
    lock(); shot("upright")
    l = comes(range(H - 60, H // 2, -22)); shot("upright-keys")
    check("upright: at the bottom", l.where.startswith("keys 0,") and l.keys["57"][1] > l.keys["16"][1] > H * 0.55, l.where)
    if l.keys:
        l.tap(19, 23, 34, 35, 20, 28)
        check("typed on there", until(lambda: not locked(), 5), "")
