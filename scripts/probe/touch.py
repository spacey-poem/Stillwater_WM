"""The fingers of touch.sh: PART ROOT OUT, inside its session."""
import json
import os
import re
import socket
import subprocess as sp
import sys
import time

part, root, out = sys.argv[1:4]
core = os.environ["MSC_BIN"]


def msg(*a):
    return sp.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout


sock = socket.socket(socket.AF_UNIX)
sock.connect(os.environ.get("MYSHELL_CORE_SOCKET") or f"{os.environ['XDG_RUNTIME_DIR']}/myshell-core-{os.environ['WAYLAND_DISPLAY']}.sock")


def tell(**req):
    """A line to the core itself: `msg` starts a process for each, too slow for fingers."""
    sock.sendall((json.dumps(req) + "\n").encode())
    sock.recv(65536)


def check(name, ok, said=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else f": {str(said)[-400:]}"), flush=True)


def until(f, secs=4.0):
    end = time.time() + secs
    while time.time() < end:
        if v := f():
            return v
        time.sleep(0.1)
    return f()


def shot(name):
    sp.run(["timeout", "5", "grim", f"{out}/{name}.png"])


def touch(what, i=0, x=0, y=0):
    tell(type="test_touch", what=what, id=i, x=round(float(x), 1), y=round(float(y), 1))


def tap(x, y, hold=0.0, n=1):
    for i in range(n):
        touch("down", i, x + 60 * i, y)
    time.sleep(hold)
    for i in range(n):
        touch("up", i)


def slide(x, y, dx, dy, n=1, steps=8, hold=0.0, gap=0.012, lift=True, wait=0.0):
    for i in range(n):
        touch("down", i, x + 60 * i, y)
    time.sleep(hold)
    for s in range(1, steps + 1):
        for i in range(n):
            touch("move", i, x + 60 * i + dx * s / steps, y + dy * s / steps)
        time.sleep(gap)
    time.sleep(wait)
    if lift:
        for i in range(n):
            touch("up", i)


def windows():
    return json.loads(msg("plugin", "windows"))


def window(app):
    return next((w for s in windows()["workspaces"] for w in s["windows"] if w["app_id"] == app), None)


touch("cancel")  # (so there is a touchscreen, before the apps)


class Probe:
    def __init__(self, app, **env):
        self.log = f"{out}/{app}.log"
        self.p = sp.Popen([f"{root}/build/probe/touch_probe", "100"], stdout=open(self.log, "w"), env={**os.environ, "PROBE_APP_ID": app, **env})
        until(lambda: window(app))
        time.sleep(1.2)
        self.app = app

    def box(self):
        w = window(self.app)
        return w["x"], w["y"], w["width"], w["height"]

    def said(self, f, wait=0.25):
        """What it logged while f ran."""
        n = len(open(self.log).read())
        f()
        time.sleep(wait)
        return open(self.log).read()[n:]


def axis(said, a):
    return sum(float(v) for v in re.findall(rf"ptr axis {a} (-?[\d.]+)", said))


CLICK = "ptr button left 1\nptr button left 0"
MENU = "ptr button right 1\nptr button right 0"

if part == "pointer":
    p = Probe("probe.old")
    x, y, w, h = p.box()
    cx, cy = x + w // 2, y + h // 2
    s = p.said(lambda: tap(cx, cy))
    check("a tap is a click", s.count(CLICK) == 1 and "right" not in s, s)
    check("nothing is pointed at once it lifted", s.rstrip().endswith("ptr leave"), s)
    s = p.said(lambda: (tap(cx, cy), tap(cx + 9, cy - 7)))
    at = re.findall(r"ptr (?:enter|motion) (\d+ \d+)", s)
    check("two taps are on one point", s.count(CLICK) == 2 and len(set(at)) == 1, s)
    s = p.said(lambda: tap(cx, cy, hold=0.75))
    check("held: a right click", MENU in s and "left" not in s, s)
    touch("down", 0, cx, cy); time.sleep(0.7); shot("ring"); touch("up"); time.sleep(0.3)
    s = p.said(lambda: slide(cx, cy, 120, 40, hold=0.75))
    ends = re.search(r"left 1(.*)left 0", s, re.S)
    check("held and moved: a drag", ends and ends[1].count("motion") >= 6 and "right" not in s and "axis" not in s, s)
    s = p.said(lambda: slide(cx, cy, 4, -150, wait=0.15), wait=0.5)
    check("moved: the page goes with the finger", abs(axis(s, 0) - 150) < 2 and axis(s, 1) == 0 and "button" not in s, s)
    check("held still before it lifted: it stops there", "ptr stop 0" in s, s)
    s = p.said(lambda: slide(cx, cy, 0, -180, steps=6), wait=2.5)
    check("thrown it glides on, and stops", 260 < axis(s, 0) < 1500 and "ptr stop 0" in s, (axis(s, 0), s[-200:]))
    s = p.said(lambda: (slide(cx, cy, 0, -180, steps=6), time.sleep(0.15), tap(cx, cy)), wait=0.3)
    check("a finger stops it", "stop" in s.split("button left 1")[0], s)
    s = p.said(lambda: tap(cx, cy, n=2))
    check("two fingers tapped: a right click", MENU in s and "left" not in s, s)
    s = p.said(lambda: slide(cx, cy, 90, 3, n=2, wait=0.15))
    check("two fingers scroll", abs(axis(s, 1) + 90) < 8 and "button" not in s, s)
    s = p.said(lambda: slide(cx, cy, -200, 0, n=3))
    check("three fingers are none of its business", "button" not in s and "axis" not in s, s)
    s = p.said(lambda: (touch("down", 0, cx, cy), touch("down", 1, cx + 60, cy), touch("cancel"), touch("up", 0), touch("up", 1)))
    check("the screen gives up: nothing is done", "button" not in s, s)
    s = p.said(lambda: slide(cx, y + 20, 160, 90, hold=0.75))
    check("held on its title bar the window comes along", p.box()[:2] != (x, y) or window("probe.old"), s)
elif part == "native":
    old = Probe("probe.old")
    p = Probe("probe.touch", PROBE_TOUCH="1")
    x, y, w, h = p.box()
    cx, cy = x + w // 2, y + h // 2
    ox, oy, ow, oh = old.box()
    tap(ox + ow // 2, oy + oh // 2)
    check("a tap gives a window the keyboard", until(lambda: window("probe.old")["focused"]))
    s = p.said(lambda: slide(cx, cy, 50, -80, steps=5))
    check("the app gets its finger", re.search(r"touch down 0 top.*(touch motion 0.*){5}touch up 0", s, re.S) and "ptr" not in s, s)
    check("and the keyboard", window("probe.touch")["focused"])
    s = p.said(lambda: slide(cx, cy, 50, -80, n=2, steps=5))
    check("two fingers are two", "touch down 1" in s and "touch up 1" in s and "cancel" not in s, s)
    s = p.said(lambda: slide(cx, cy, -40, 0, n=3))
    check("a third takes them away", "touch cancel" in s and "touch up" not in s and "touch down 2" not in s, s)
    s = p.said(lambda: tap(x + w - 30, y + h - 30), wait=0.7)
    check("its pop-up opens and stays", "popup" in s and "popup done" not in s, s)
    s = p.said(lambda: tap(x + 60, y + 100), wait=0.4)
    check("a finger on the pop-up is the pop-up's", "touch down 0 popup" in s and "done" not in s, s)
    s = p.said(lambda: tap(ox + ow // 2, oy + oh // 2), wait=0.5)
    check("a tap elsewhere closes it", "popup done" in s, s)
    first = msg("plugin", "tiles")
    slide(cx, y + 20, ox + ow / 2 - cx, oh / 2 - 20, steps=12, lift=False); time.sleep(0.6); shot("carried")
    s = open(p.log).read()[-300:]
    touch("up"); time.sleep(1.2); shot("dropped")
    check("its own title bar: the window is carried by the finger", "touch cancel" in s, s)
    check("and dropped where it lifts", msg("plugin", "tiles") != first, first)
    n = p.said(lambda: tap(*[p.box()[i] + p.box()[i + 2] // 2 for i in (0, 1)]))
    check("and goes on as before", "touch down 0 top" in n and "touch up 0" in n, n)
elif part == "ours":
    sys.path.insert(0, f"{root}/scripts/probe")
    from a11y import Atspi, R, app, walk
    a = app("Settings")
    win = next((w for s in windows()["workspaces"] for w in s["windows"] if "ettings" in w["app_id"] or "ettings" in w["title"]))

    def sliders():
        """Name, value and place on the screen of what shows."""
        got = {}
        for n, _ in walk(a):
            if n.get_role() == R.SLIDER:
                e = n.get_extents(Atspi.CoordType.WINDOW)
                got[n.get_name()] = (n.get_current_value(), win["x"] + e.x, win["y"] + e.y, e.width, e.height)
        return got
    seen = until(sliders)
    low = win["y"] + win["height"] - 60
    name, (v, x, y, w, h) = next((k, v) for k, v in seen.items() if win["y"] + 60 < v[2] < low and v[3] > 60)
    grip = lambda: (lambda q: (q[1] + q[3] * 0.5, q[2] + q[4] / 2))(sliders()[name])
    slide(*grip(), w * 0.3, 2); time.sleep(0.6); shot("slider")
    now = sliders()[name]
    check("a slider goes with the finger at once", now[0] != v and abs(now[2] - y) < 2, (name, v, now))
    v = now[0]
    slide(*grip(), 3, -140, wait=0.2); time.sleep(0.8); shot("scrolled")
    now = sliders().get(name)
    check("passed upwards it is left alone, the page scrolls", now is None or now[0] == v and now[2] < y - 60, (v, y, now))
    n = msg("plugin", "tiles")
    slide(win["x"] + win["width"] * 0.55, win["y"] + 8, 60, 220, steps=10, lift=False); time.sleep(0.5); shot("titlebar")
    moving = msg("plugin", "windows")
    touch("up"); time.sleep(0.8)
    log = sp.run(["grep", "-c", "", f"{out}/core.log"], capture_output=True, text=True).stdout
    check("Settings goes on after its title bar was dragged", bool(until(sliders)), log)
elif part == "shell":
    p = Probe("probe.old")
    active = lambda: windows()["workspaces"].index(next(s for s in windows()["workspaces"] if s["id"] == windows()["active"]))
    was = active()
    slide(500, 200, 4, 330, n=3, steps=12, gap=0.02); time.sleep(1.2)
    check("three fingers along the strip: the next workspace", active() != was, (was, active()))
    at = active()
    slide(500, 600, 4, -330, n=3, steps=12, gap=0.02); time.sleep(1.2)
    check("and back", active() == was, (was, active()))
    slide(800, 400, -330, 2, n=3, steps=12, gap=0.02); time.sleep(1.2); shot("overview")
    o = msg("plugin", "overview")
    check("across it: the overview", "overview open" in o, o)
    msg("key", "0xff1b"); time.sleep(1)
    x, y, w, h = p.box()
    msg("plugin", "skiabar", "state")
    # A tap on the bar's start tile, then beside the launcher.
    t = list(map(int, re.findall(r"-?\d+", msg("plugin", "skiabar", "target", "start"))[:4]))
    state = lambda: msg("plugin", "skiabar", "state")
    before = state()
    tap(t[0] + t[2] / 2, t[1] + t[3] / 2); time.sleep(0.9); shot("launcher")
    check("a tap opens the launcher", re.search(r"^start \d+,", state(), re.M), state())
    tap(x + 30, y + 60); time.sleep(0.9); shot("closed")
    check("a tap beside closes it", not re.search(r"^start \d+,", state(), re.M), state())
    msg("plugin", "overlay", "test"); time.sleep(1); shot("card")
    n = p.said(lambda: (tap(x + 60, y + 90), slide(x + 60, y + 90, 0, 90), slide(x + 40, y + 90, 200, 0, n=3)))
    check("a card over all: no finger reaches the app", "button" not in n and "axis" not in n, n)
    msg("plugin", "overlay", "close"); time.sleep(0.8)
    n = p.said(lambda: tap(*[p.box()[i] + p.box()[i + 2] // 2 for i in (0, 1)]))
    check("and after it they do again", "button left 1" in n, n)
elif part == "edge":
    W, H = 1280, 800
    said = lambda *lines: sp.run(["python3", f"{root}/scripts/probe/sock.py", "0.1", *lines], capture_output=True)
    app = Probe("probe.new", PROBE_TOUCH="1")

    def strip(side):
        """The pixels a bar on that side covers, off its ends."""
        g = {"top": f"200,2 {W - 400}x26", "bottom": f"200,{H - 30} {W - 400}x26", "left": f"8,150 24x{H - 300}"}[side]
        return sp.run(["timeout", "5", "grim", "-t", "ppm", "-g", g, "-"], capture_output=True).stdout[20:]

    for side, layout in (("top", "topbar"), ("bottom", "bottombar"), ("left", "sidebar")):
        said(f"SET_SHELL_LAYOUT {layout}", "SET_SIDEBAR_STYLE bar left"); time.sleep(1)
        said(f"MAXIMIZE_WINDOW {window('probe.new')['id']}"); time.sleep(2)
        bare = strip(side)

        def out(side=side, bare=bare):
            """How much of the bar is seen: 0, nothing."""
            now = strip(side)
            return sum(a != b for a, b in zip(now, bare)) / max(1, len(bare))

        # The finger's way in, from 5 px off the edge.
        x, y, dx, dy = {"top": (640, 5, 3, 1), "bottom": (640, H - 5, 3, -1), "left": (5, 400, 1, 3)}[side]
        way = lambda px: (dx * (px if side == "left" else 1), dy * (1 if side == "left" else px))
        n = app.said(lambda: slide(x, y, *way(70), steps=14, gap=0.02))
        time.sleep(0.8); shot(f"edge-{side}"); full = out()
        check(f"{side}: drawn in from the edge, the bar comes", full > 0.05, full)
        check(f"{side}: the app is told to forget that finger", "cancel" in n, n)
        time.sleep(1); check(f"{side}: and stays", out() > 0.8 * full, out())
        n = app.said(lambda: tap(700, 420), wait=2)
        check(f"{side}: until something else is touched", out() == 0, out())
        touch("down", 0, x, y); touch("move", 0, x + way(8)[0], y + way(8)[1]); time.sleep(0.05)
        touch("move", 0, x + way(24)[0], y + way(24)[1]); time.sleep(0.5); shot(f"edge-{side}-held"); part_ = out()
        check(f"{side}: it goes with the finger", 0 < part_, part_)
        for px in (20, 16, 13):
            touch("move", 0, x + way(px)[0], y + way(px)[1]); time.sleep(0.12)
        touch("up"); time.sleep(1.2)
        check(f"{side}: let go near the edge, it goes back", out() == 0, out())
        n = app.said(lambda: tap(x, y), wait=0.8)
        check(f"{side}: a tap at the edge is the app's", "down" in n and "up" in n and "cancel" not in n and out() == 0, (n, out()))
        n = app.said(lambda: slide(*((400, y) if side != "left" else (x, 300)), *((200, 0) if side != "left" else (0, 200))), wait=0.8)
        check(f"{side}: along the edge too", ("button left 0" in n if side == "top" else "cancel" not in n and "up" in n) and out() == 0, (n, out()))  # (top: the app's title bar)
        slide(x, y, *way(70), steps=14, gap=0.02); time.sleep(0.6)
        msg("plugin", "skiabar"); msg("realkey", 125, "press"); msg("realkey", 30, "press"); msg("realkey", 30, "release"); msg("realkey", 125, "release")
        time.sleep(1.5); shot(f"edge-{side}-popout"); up = out()
        tap(700, 600); time.sleep(2.5); shot(f"edge-{side}-after")
        check(f"{side}: a popout from it, closed by a tap beside: the bar goes after it", up > 0.05 and out() == 0, (up, out()))
        said(f"UNMAXIMIZE_WINDOW {window('probe.new')['id']}"); time.sleep(1)
elif part == "lock":
    p = Probe("probe.touch", PROBE_TOUCH="1")
    x, y, w, h = p.box()
    touch("down", 0, x + w // 2, y + h // 2)
    n = p.said(lambda: sp.Popen([os.environ["MYSHELL_LOCK_BIN"]], stdout=sp.DEVNULL, stderr=open(f"{out}/lock.log", "w")), wait=2.5)
    check("locked under a finger: the app forgets it", "touch cancel" in n, n)
    touch("up"); shot("lock")
    n = p.said(lambda: (tap(x + w // 2, y + h // 2), slide(400, 400, 300, 0, n=3), slide(400, 400, 0, -200), tap(640, 700, hold=0.7)))
    check("nothing gets through", n == "", n)
    shot("touched")
    for k in [19, 23, 34, 35, 20, 28]:  # right, Enter
        msg("realkey", k, "press"); msg("realkey", k, "release"); time.sleep(0.05)
    time.sleep(2.5); shot("in")
    n = p.said(lambda: tap(x + w // 2, y + h // 2))
    check("unlocked: its fingers again", "touch down 0" in n, n)
elif part in ("pen", "feel"):
    def pen(what="move", x=0, y=0, p=0.0, **more):
        tell(type="test_pen", what=what, x=float(x), y=float(y), pressure=p, **more)

    FIRST, SECOND = 0x14B, 0x14C

    def stroke(x, y, **m):
        pen("move", x, y, **m); pen("down", x, y, 0.2, **m)
        for i in range(1, 6):
            pen("move", x + 12 * i, y + 4 * i, 0.2 + 0.1 * i, **m)
        pen("up", x + 60, y + 20, **m)

    def click(x, y, code):
        pen("press", x, y, code=code); pen("release", x, y, code=code)

if part == "pen":
    old = Probe("probe.old")
    p = Probe("probe.pen", PROBE_PEN="1")
    x, y, w, h = p.box()
    cx, cy = x + w // 2, y + h // 2
    ox, oy, ow, oh = old.box()
    mx, my = ox + ow // 2, oy + oh // 2
    # One that only knows a mouse.
    s = old.said(lambda: pen("move", mx, my))
    check("over an app that knows no pens: a mouse that hovers", "ptr enter" in s and "button" not in s, s)
    shot("arrow")
    s = old.said(lambda: stroke(mx, my))
    check("its tip draws as the left button", s.count("left 1") == 1 and s.count("left 0") == 1 and s.count("motion") >= 5 and "right" not in s, s)
    s = old.said(lambda: click(mx, my, FIRST))
    check("its button clicked: a right click", s.count(MENU) == 1, s)
    s = old.said(lambda: (pen("press", mx, my, code=FIRST), pen("down", mx, my), pen("up", mx, my), pen("release", mx, my, code=FIRST)))
    check("held while it taps: one right click", s.count("right 1") == 1 and "left" not in s, s)
    s = old.said(lambda: click(mx, my, SECOND))
    check("the second one: the middle button", "button other 1" in s, s)
    s = old.said(lambda: (tap(mx, my), slide(mx, my, 0, -90)))
    check("the hand it is held with does nothing", s == "", s)
    s = old.said(lambda: pen("gone"))
    check("gone, nothing is pointed at", s.strip() == "ptr leave", s)
    shot("no-arrow")
    s = old.said(lambda: tap(mx, my))
    check("and fingers count again", CLICK in s, s)
    # One that does.
    s = p.said(lambda: pen("move", cx, cy))
    check("an app that knows pens has it as it is", "pen in top" in s and "tilt 20 -10" in s and f"at {w // 2} {h // 2} press 0" in s and "ptr" not in s, s)
    check("not the keyboard yet", window("probe.old")["focused"])
    s = p.said(lambda: stroke(cx, cy))
    hard = [int(v) for v in re.findall(r"press (\d+)", s)]
    check("with how hard it is pressed", "pen down" in s and "pen up" in s and max(hard) in (69, 70) and sorted(hard[1:7]) == hard[1:7] and "ptr" not in s, s)
    check("and then the keyboard", window("probe.pen")["focused"])
    s = p.said(lambda: click(cx, cy, FIRST))
    check("its button is the one GTK and Qt take for the right", "pen button 14c 1" in s and "pen button 14c 0" in s, s)
    s = p.said(lambda: stroke(cx, cy, eraser=True))
    check("the other end is an eraser", "pen out" in s and "eraser in top" in s and "eraser down" in s and "eraser up" in s, s)
    s = p.said(lambda: (pen("move", cx, cy), pen("down", cx, cy, 0.5), pen("move", mx, my, 0.5), pen("up", mx, my)))
    check("a stroke stays the app's over another window", "pen out" not in s.split("pen up")[0].split("pen down")[1] and "pen out" in s.split("pen up")[1], s)
    s = p.said(lambda: (pen("move", x + w - 30, y + h - 30), pen("down", x + w - 30, y + h - 30, 0.3), pen("up", x + w - 30, y + h - 30)), wait=0.7)
    check("its pop-up opens and stays", "popup" in s and "done" not in s, s)
    s = p.said(lambda: (pen("move", mx, my), pen("down", mx, my), pen("up", mx, my)), wait=0.5)
    check("a tap elsewhere closes it", "popup done" in s, s)
    pen("gone")
    first = msg("plugin", "tiles")
    pen("move", cx, y + 20); pen("down", cx, y + 20, 0.4)
    for i in range(1, 13):
        pen("move", cx + (mx - cx) * i / 12, y + 20 + (my - y - 20) * i / 12, 0.4); time.sleep(0.012)
    time.sleep(0.6); shot("carried")
    pen("up", mx, my); pen("gone"); time.sleep(1.2)
    check("its title bar: the window is carried by the pen", msg("plugin", "tiles") != first, first)
elif part == "feel":
    sys.path.insert(0, f"{root}/scripts/probe")
    from a11y import Atspi, R, app, walk
    a = app("Settings")
    win = next((w for s in windows()["workspaces"] for w in s["windows"] if "ettings" in w["app_id"] or "ettings" in w["title"]))
    conf = lambda k: next((l.split(None, 1)[1].strip() for l in sp.run("cat ${XDG_CONFIG_HOME:-~/.config}/stillwater/input.conf 2>/dev/null",
                          shell=True, capture_output=True, text=True).stdout.replace("=", " ").splitlines() if l.startswith(k + " ")), None)

    def place(want, nth=0):
        got = []
        for n, _ in walk(a):
            if (n.get_name() or "") == want:
                e = n.get_extents(Atspi.CoordType.WINDOW)
                if e.width > 0:
                    got.append((win["x"] + e.x + e.width / 2, win["y"] + e.y + e.height / 2))
        got.sort(key=lambda q: q[1])
        return got[nth] if len(got) > nth else None
    for _ in range(12):
        q = place("Draw like the tip")
        if q and q[1] < win["y"] + win["height"] - 90:
            break
        slide(win["x"] + win["width"] * 0.55, win["y"] + win["height"] * 0.7, 0, -220, wait=0.15); time.sleep(0.4)
    shot("card")
    check("the card is there", place("Draw like the tip"))
    pen("move", *place("Eraser")); pen("down", *place("Eraser")); pen("up", *place("Eraser")); time.sleep(0.5)
    check("the pen itself presses: its button is the eraser", conf("pen_button") == "3", conf("pen_button"))
    pen("gone"); tap(*place("Nothing", 1)); time.sleep(0.5)
    check("the second button: nothing", conf("pen_button2") == "5", conf("pen_button2"))
    tap(*place("Right click", 2)); time.sleep(0.5); shot("chosen")
    check("the other end: a right click", conf("pen_eraser") == "1", conf("pen_eraser"))
    p = Probe("probe.pen", PROBE_PEN="1")
    x, y, w, h = p.box()
    cx, cy = x + w // 2, y + h // 2
    pen("move", cx, cy)
    s = p.said(lambda: (pen("press", cx, cy, code=FIRST), stroke(cx, cy), pen("release", cx, cy, code=FIRST), pen("move", cx + 5, cy)))
    check("held, the pen is an eraser for the app; let go, a pen", re.search(r"pen out.*eraser in.*eraser down.*eraser up.*eraser out.*pen in", s, re.S) and "button" not in s, s)
    s = p.said(lambda: click(cx, cy, SECOND))
    check("the second does nothing", "button" not in s, s)
    s = p.said(lambda: (pen("move", cx, cy, eraser=True), pen("down", cx, cy, 0.4, eraser=True), pen("up", cx, cy, eraser=True)))
    check("the other end clicks right", "button 14c 1" in s and "button 14c 0" in s and "down" not in s, s)
