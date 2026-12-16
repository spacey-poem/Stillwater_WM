#!/usr/bin/env python3
# The app's side of scripts/probe/remote_desktop.sh: asks the real xdg-desktop-portal for a
# RemoteDesktop session, as a remote support app does, and checks what comes of it.
#   remote_desktop.py RUN_DIR MSC_BIN
import os, re, subprocess, sys, time
import dbus, dbus.mainloop.glib
from gi.repository import GLib

run, msc = sys.argv[1], sys.argv[2]
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SessionBus()
obj = bus.get_object("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop")
RD, SC = (dbus.Interface(obj, "org.freedesktop.portal." + n) for n in ("RemoteDesktop", "ScreenCast"))
ctx = GLib.MainContext.default()
me = bus.get_unique_name()[1:].replace(".", "_")
count = 0
closed = set()
bus.add_signal_receiver(lambda *a, path=None: closed.add(path), "Closed", "org.freedesktop.portal.Session", path_keyword="path")

def spin(secs, until=lambda: False):
    end = time.time() + secs
    while time.time() < end and not until():
        while ctx.iteration(False): pass
        time.sleep(0.01)

def token():
    global count
    count += 1
    return "t%d" % count

class Request:
    """A portal call whose answer is the Response signal."""
    def __init__(self, method, *args, **opts):
        t = token()
        self.path = "/org/freedesktop/portal/desktop/request/%s/%s" % (me, t)
        self.got = None
        self.m = bus.add_signal_receiver(self.answer, "Response", "org.freedesktop.portal.Request", path=self.path)
        opts = {k: dbus.UInt32(v) if type(v) is int else v for k, v in opts.items()}
        method(*args, dbus.Dictionary({"handle_token": t, **opts}, signature="sv"))
    def answer(self, code, results): self.got = (int(code), results)
    def wait(self, secs=15):
        spin(secs, lambda: self.got is not None)
        return self.got or (-1, {})

def say(*a): print(*a, flush=True)
def check(name, ok, why=""):
    say(("PASS " if ok else "FAIL ") + name + ("" if ok else "  " + str(why)))
def msg(*a): return subprocess.run([msc, "msg", *map(str, a)], capture_output=True, text=True).stdout
def overlay(): return msg("plugin", "overlay")
def shot(name):
    time.sleep(0.8)
    msg("pointer", 5, 5); msg("pointer", 6, 6)
    open(run + "/shots/shot", "w").close()
    time.sleep(1.5)
    for f in os.listdir(run + "/shots"):
        if f.endswith(".png"): os.replace(run + "/shots/" + f, run + "/%s.png" % name)
def click(x, y):
    """The person's own mouse."""
    msg("pointer", x, y); time.sleep(0.15); msg("pointer", x, y, "press"); time.sleep(0.05); msg("pointer", x, y, "release")
def card():
    m = re.search(r"#\d+ priority (\d+) modal at (-?\d+),(-?\d+) (\d+)x(\d+)", overlay())
    return tuple(map(int, m.groups())) if m else None
def answer(which):
    """Clicks the card's buttons: allow is left, deny right of it."""
    p, x, y, w, h = card()
    click(x + w * ALLOW_X if which == "allow" else x + w * DENY_X, y + h - 28 - 16)
ALLOW_X, DENY_X = float(os.environ.get("ALLOW_X", 0.5)), float(os.environ.get("DENY_X", 0.8))

logf = open(run + "/app.log")
def log(secs=0.5):
    """What the app under the pointer got since the last call."""
    spin(secs)
    return logf.read().split("\n")[:-1]

def session(types=3, cast=0):
    code, r = Request(RD.CreateSession, session_handle_token=token()).wait()
    if code != 0: return None
    s = r["session_handle"]
    Request(RD.SelectDevices, s, types=types).wait()
    if cast: say("sources:", Request(SC.SelectSources, s, types=cast).wait(60)[0])
    return s
O = dbus.Dictionary({}, signature="sv")
def refused(f, *a):
    try: f(*a)
    except dbus.DBusException as e: return str(e)
    return ""

say("--- a. what the portal offers")
props = dbus.Interface(obj, "org.freedesktop.DBus.Properties")
types = int(props.Get("org.freedesktop.portal.RemoteDesktop", "AvailableDeviceTypes"))
check("a-devices", types == 3, types)

say("--- b. the card; Enter says no")
s = session()
check("b-created", s is not None)
r = Request(RD.Start, s, "")
spin(2)
say(msg("plugin", "remote"))
check("b-card", card() is not None and card()[0] == 96, overlay())
shot("card")
check("b-waits", r.got is None, r.got)
check("b-no-input-yet", refused(RD.NotifyKeyboardKeycode, s, O, 30, dbus.UInt32(1)) != "")
check("b-nothing-typed", not [l for l in log() if l.startswith("key ")])
msg("realkey", 28)
check("b-enter-denies", r.wait(5)[0] == 1, r.got)
check("b-card-gone", card() is None, overlay())

say("--- c. allowed: keys and the pointer reach the app")
s = session()
r = Request(RD.Start, s, "")
spin(2)
answer("allow")
code, res = r.wait(5)
check("c-allowed", code == 0 and int(res.get("devices", 0)) == 3, (code, res))
say(msg("plugin", "remote"))
log()
def key(code): RD.NotifyKeyboardKeycode(s, O, code, dbus.UInt32(1)); RD.NotifyKeyboardKeycode(s, O, code, dbus.UInt32(0))
def sym(k): RD.NotifyKeyboardKeysym(s, O, k, dbus.UInt32(1)); RD.NotifyKeyboardKeysym(s, O, k, dbus.UInt32(0))
def button(b, d): RD.NotifyPointerButton(s, O, b, dbus.UInt32(d))
msg("pointer", 600, 400); log()
RD.NotifyPointerMotion(s, O, 10.0, 5.0)
got = log()
check("c-motion", any(l.startswith("pointer motion") for l in got), got)
button(0x110, 1); button(0x110, 0)
got = log()
check("c-click", [l for l in got if l.startswith("button")] == ["button 272 down", "button 272 up"], got)
key(30)
got = log()
check("c-keycode", [l for l in got if l.startswith("key")] == ["key 30 down", "key 30 up"], got)
sym(0x41)  # A: Shift around it
got = [l for l in log() if l.startswith("key")]
check("c-keysym-shift", got == ["key 42 down", "key 30 down", "key 42 up", "key 30 up"], got)
for _ in range(2): sym(0x6c)  # ll
got = [l for l in log() if l.startswith("key")]
check("c-double-letter", got == ["key 38 down", "key 38 up"] * 2, got)
RD.NotifyPointerAxisDiscrete(s, O, dbus.UInt32(0), 1)
got = log()
check("c-wheel", "discrete 0 1" in got, got)
RD.NotifyPointerAxis(s, O, 0.0, 12.0)
RD.NotifyPointerAxis(s, dbus.Dictionary({"finish": True}, signature="sv"), 0.0, 0.0)
got = log()
check("c-scroll", "axis 0 12.0" in got and "axis_stop 0" in got, got)
button(30, 1)  # a key's code as a button (the portal keeps the backend's refusal to itself)
got = log()
check("c-bad-button", not [l for l in got if l.startswith(("button", "key"))], got)

say("--- d. it can't answer a card: not another session's, not with the pointer, not with keys")
s2 = session()
r2 = Request(RD.Start, s2, "")
spin(2)
p, x, y, w, h = card()
msg("pointer", x + w * ALLOW_X, y + h - 44)  # the person's pointer rests on Allow
spin(1)
button(0x110, 1); button(0x110, 0); key(28); key(1)
spin(1)
check("d-card-stays", r2.got is None and card() is not None, (r2.got, overlay()))
got = log()
check("d-nothing-through", not [l for l in got if l.startswith(("key", "button"))], got)
answer("deny")
check("d-denied", r2.wait(5)[0] == 1, r2.got)

say("--- e. held keys are let go when it ends")
log()
RD.NotifyKeyboardKeycode(s, O, 31, dbus.UInt32(1))
check("e-held", "key 31 down" in log())
dbus.Interface(bus.get_object("org.freedesktop.portal.Desktop", s), "org.freedesktop.portal.Session").Close()
got = log(1)
check("e-released", "key 31 up" in got, got)
check("e-ended", "session" not in msg("plugin", "remote"), msg("plugin", "remote"))

say("--- f. the keyboard only: no pointer; Stop ends it")
s = session(types=1)
r = Request(RD.Start, s, "")
spin(2)
answer("allow")
check("f-devices", int(r.wait(5)[1].get("devices", 0)) == 1, r.got)
log()
try: button(0x110, 1)
except dbus.DBusException: pass
check("f-no-pointer", not [l for l in log() if l.startswith("button")])
sock = [sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), "sock.py"), "0.5"]
got = subprocess.run(sock + ["GET_CAPTURE"], capture_output=True, text=True).stdout
check("f-listed", '"controlling":["' in got, got)
subprocess.run(sock + ["STOP_SHARING"], capture_output=True)
spin(2, lambda: s in closed)
check("f-stopped", s in closed, closed)
check("f-no-more", refused(RD.NotifyKeyboardKeycode, s, O, 30, dbus.UInt32(1)) != "")

say("--- g. nobody else asks")
got = subprocess.run(sock + ["REMOTE_ASK 1 3 evil.app"], capture_output=True, text=True).stdout
check("g-not-the-backend", "REMOTE_DENIED 1 not-the-portal" in got, got)
impl = bus.get_object("org.freedesktop.impl.portal.desktop.stillwater", "/org/freedesktop/portal/desktop")
got = refused(lambda: impl.CreateSession("/x/r", "/x/s", "evil.app", O, dbus_interface="org.freedesktop.impl.portal.RemoteDesktop"))
check("g-not-the-portal", "only xdg-desktop-portal" in got, got)

say("--- h. withdrawn: the card goes")
s = session()
r = Request(RD.Start, s, "")
spin(2)
check("h-card", card() is not None)
dbus.Interface(bus.get_object("org.freedesktop.portal.Desktop", r.path), "org.freedesktop.portal.Request").Close()
spin(1)
check("h-gone", card() is None, overlay())

if os.environ.get("CAST") == "1":
    say("--- i. with the screen: the share picker, then the card, then absolute motion")
    code, res = Request(RD.CreateSession, session_handle_token=token()).wait()
    s = res["session_handle"]
    Request(RD.SelectDevices, s, types=3).wait()
    src = Request(SC.SelectSources, s, types=1)
    spin(3)
    check("i-picker", card() is not None and card()[0] == 95, overlay())
    msg("realkey", 28)
    check("i-picked", src.wait(10)[0] == 0, src.got)
    r = Request(RD.Start, s, "")
    spin(2)
    check("i-card", card() is not None and card()[0] == 96, overlay())
    answer("allow")
    code, res = r.wait(15)
    streams = res.get("streams", [])
    say("streams:", [(int(n), {str(k): str(v) for k, v in p.items()}) for n, p in streams])
    check("i-streams", code == 0 and len(streams) == 1, (code, res))
    if streams:
        node, p = streams[0]
        w, h = map(int, p.get("size", (1280, 800)))
        log()
        RD.NotifyPointerMotionAbsolute(s, O, node, w / 2.0, h / 2.0)
        got = log()
        say(got, msg("plugin", "outputs"))
        check("i-absolute", any(l.startswith(("pointer motion", "pointer enter")) for l in got), got)
        refused(RD.NotifyPointerMotionAbsolute, s, O, dbus.UInt32(node + 77), 1.0, 1.0)
        got = log()
        check("i-other-stream", not [l for l in got if l.startswith("pointer")], got)
    shot("controlled")

say("--- j. a plugin reload ends it")
if os.environ.get("CAST") != "1":
    s = session()
    r = Request(RD.Start, s, "")
    spin(2)
    answer("allow")
    check("j-allowed", r.wait(5)[0] == 0, r.got)
RD.NotifyKeyboardKeycode(s, O, 32, dbus.UInt32(1))
log()
msg("plugin", "reload")
spin(8, lambda: s in closed)
check("j-ended", s in closed, closed)
got = log(1)
check("j-released", "key 32 up" in got, got)
say("done")
