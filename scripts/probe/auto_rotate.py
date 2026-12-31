"""What auto_rotate.sh does: PART ROOT OUT WORK, inside its session."""
import json
import os
import re
import socket
import subprocess as sp
import sys
import time

part, root, out, work = sys.argv[1:5]
core = os.environ["MSC_BIN"]
run = os.environ["XDG_RUNTIME_DIR"]
CONFIG = os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config")


def msg(*a):
    return sp.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout


wm = socket.socket(socket.AF_UNIX)
wm.connect(f"{run}/myshell-wm.sock")
wm.sendall(b"HELLO probe 0\n")


def ipc(line):
    wm.sendall((line + "\n").encode())
    time.sleep(0.3)


def check(name, ok, said=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else f": {str(said)[-500:]}"), flush=True)


def lie(side):
    """The machine held with `side` up."""
    if part == "proxy":
        with open(f"{work}/side", "w") as f:
            f.write({"top": "normal", "left": "left-up", "bottom": "bottom-up", "right": "right-up", "flat": "undefined"}[side])
        return
    x, y = {"top": (0, -1000), "left": (1000, 0), "bottom": (0, 1000), "right": (-1000, 0), "flat": (30, -60)}[side]
    for a, v in (("x", x), ("y", y)):
        with open(f"{work}/iio/iio:device0/in_accel_{a}_raw", "w") as f:
            f.write(f"{v}\n")


def told():
    return json.loads(msg("plugin", "rotation") or "{}")


def turned():
    m = re.search(r'"transform": ?"(\w+)"', msg("monitors") or "") or re.search(r'"transform": ?"(\w+)"', monitors())
    return m and m[1]


def monitors():
    s = socket.socket(socket.AF_UNIX)
    s.connect(f"{run}/myshell-wm.sock")
    s.settimeout(1)
    s.sendall(b"HELLO probe 0\nGET_MONITORS\n")
    got = ""
    try:
        while "EVENT:MONITORS" not in got or not got.endswith("\n"):
            got += s.recv(65536).decode()
    except TimeoutError:
        pass
    return got


def becomes(want, secs=3.0):
    end = time.time() + secs
    while time.time() < end:
        if turned() == want:
            return True
        time.sleep(0.15)
    return False


def stays(want, secs=1.6):
    end = time.time() + secs
    while time.time() < end:
        if turned() != want:
            return False
        time.sleep(0.2)
    return True


def saved():
    try:
        return json.load(open(f"{CONFIG}/stillwater/monitors.json")).get("headless", {}).get("transform")
    except FileNotFoundError:
        return None


def press(f):
    """Super and a function key: rotate_left_up, upside_down, right_up, upright, rotation_auto are on F1 to F5."""
    msg("realkey", 125, "press"); msg("realkey", 58 + f); msg("realkey", 125, "release")
    time.sleep(0.3)


def shot(name):
    sp.run(["timeout", "5", "grim", f"{out}/{name}.png"])


def tile(picture):
    """The shortcut's tile, the last but one, tapped."""
    msg("plugin", "skiabar", "shortcuts"); time.sleep(0.8); shot(picture)
    x, y, w, h = map(int, re.search(r"open at (-?\d+),(-?\d+) (\d+)x(\d+)", msg("plugin", "skiabar", "shortcuts")).groups())
    for what in ("down", "up"):
        msg("touch", what, 0, x + w * 0.82, y + h * 0.52)
    time.sleep(0.8)


sp.Popen([f"{root}/build/probe/window_probe", "100"], env={**os.environ, "PROBE_APP_ID": "probe.a", "PROBE_TITLE": "a"}, stdout=sp.DEVNULL, stderr=sp.DEVNULL)
time.sleep(1.5)
if part == "turn":
    t = told()
    check("found, with its two axes", t.get("sensor") == "made-up" and t.get("axes") == 2 and t.get("panel") == "headless", t)
    lie("left")
    check("no touchscreen, no switch: a plain laptop doesn't turn", stays("normal"), told())
    msg("fold", "off")
    check("one that folds, open: neither", stays("normal"), told())
    msg("fold", "on")
    check("folded: it turns", becomes("90"), told())
    shot("left-up")
    lie("flat")
    check("laid flat: as it is", stays("90"), told())
    lie("bottom")
    check("upside down", becomes("180"), told())
    lie("right")
    check("on the other side", becomes("270"), told())
    lie("top")
    check("upright", becomes("normal"), told())
    lie("left"), becomes("90")
    msg("fold", "off")
    check("opened: as Settings has it", becomes("normal"), told())
    check("nothing of it is saved", saved() in (None, "normal"), saved())
    ipc("SET_MONITOR_TRANSFORM headless 180")
    msg("fold", "on")
    check("one chosen in Settings gives way", becomes("90"), told())
    msg("fold", "off")
    check("and is back", becomes("180") and saved() == "180", (turned(), saved()))
    ipc("SET_MONITOR_TRANSFORM headless normal")
    ipc("SET_INPUT rotate_auto 2")
    check("always: open too", becomes("90"), told())
    ipc("SET_INPUT rotate_auto 0")
    check("never", becomes("normal") and stays("normal", 1), told())
    ipc("SET_INPUT rotate_auto 1"), msg("fold", "gone")
    msg("touch", "down", 0, 600, 300), msg("touch", "up", 0, 600, 300)
    check("no switch but a touchscreen: it turns", becomes("90"), told())
elif part == "held":
    msg("fold", "on"), lie("left"), becomes("90")
    tile("shortcuts")
    lie("top")
    check("held: it stays", stays("90") and told()["locked"], told())
    msg("fold", "off")
    check("opened: not then", becomes("normal"), told())
    msg("fold", "on")
    check("folded again: as it was held", becomes("90"), told())
    tile("shortcuts-held")
    check("let go: as the machine is", becomes("normal"), told())
    # One that sits a quarter turn round: upright it says "left".
    lie("left"), becomes("90")
    ipc("ROTATION_UPRIGHT")
    check("upright as it is held: put right", becomes("normal"), told())
    lie("bottom")
    check("and a turn to the left from there", becomes("90"), told())
    ipc("SET_INPUT rotate_flip 1")
    check("the other way round", becomes("270"), told())
    lie("left")
    check("upright is upright still", becomes("normal"), told())
    lie("bottom"), becomes("270")
    n = open(f"{out}/core.log").read().count("rotation: ")
    msg("plugin", "reload")
    check("a reload: it doesn't turn back meanwhile", stays("270", 2.5), told())
elif part == "lock":
    msg("fold", "on"), becomes("normal")
    ipc("LOCK"); time.sleep(3)
    lie("left")
    check("locked: it turns", becomes("90"), told())
    time.sleep(1.2); shot("locked")
    lie("top")
    check("and back", becomes("normal"), told())
    for c in (19, 23, 34, 35, 20, 28):  # right, Enter
        msg("realkey", c); time.sleep(0.05)
    time.sleep(1.5)
    lie("right")
    check("unlocked it goes on", becomes("270"), told())
elif part == "proxy":
    t = told()
    check("found", t.get("sensor") == "iio-sensor-proxy" and t.get("axes") == 0, t)
    check("not asked for while nothing turns", not os.path.exists(f"{work}/claimed"))
    lie("left"), msg("fold", "on")
    check("turned by it", becomes("90"), told())
    lie("flat")
    check("undefined: as it is", stays("90"), told())
    msg("fold", "off")
    check("let go after", becomes("normal") and (time.sleep(1) or open(f"{work}/claimed").read() == "0"), told())
elif part == "settings":
    sp.Popen([f"{root}/build/tools/settings/stillwater-settings", "--page", "display#rotation"], stdout=open(f"{out}/app.log", "w"), stderr=sp.STDOUT)
    time.sleep(5)
    shot("plain")
    lie("right")
    time.sleep(3.5)
    check("read while the page is open", told()["side"] == 3 and turned() == "normal", told())
    shot("held")
    msg("fold", "off"); time.sleep(2.5); shot("folds")
    msg("fold", "on"), lie("left")
    check("turned with it open", becomes("90"), told())
    time.sleep(3); shot("turned")
elif part == "hand":
    def click(x, y, *which):
        msg("pointer", int(x), int(y)); time.sleep(0.12)
        for how in ("press", "release"):
            msg("pointer", int(x), int(y), how, *which)
        time.sleep(0.6)

    def shortcut(*which):
        """The shortcut on the bar."""
        x, y, w, h = map(int, msg("plugin", "skiabar", "target", "sc:rotation").split()[:4])
        click(x + w / 2, y + h / 2, *which)
        return menu()

    def menu():
        """The open menu's rows, from the top; the row pitch is 36."""
        time.sleep(0.6)
        m = re.search(r"^rotationmenu (-?\d+),(-?\d+) (\d+)x(\d+)", msg("plugin", "skiabar", "state"), re.M)
        if m:
            x, y, w, h = map(int, m.groups())
            return [(x + w / 2, y + 21 + 36 * i) for i in range(round((h - 6) / 36))]

    t = told()
    check("no sensor", t["sensor"] == "" and not t["turns"] and not t["auto"], t)
    r = shortcut(); shot("menu")
    check("nothing to end: a click is the menu, four sides, no Auto-rotate", r and len(r) == 4, r)
    click(*r[1])
    check("left side up", becomes("90") and told()["hand"] == 2 and not menu(), told())
    check("it isn't saved as Settings' choice", saved() in (None, "normal"), saved())
    msg("plugin", "reload")
    check("a reload: it stays", stays("90", 2.5), told())
    shot("by-hand")
    r = shortcut()
    check("a click turns it back", not r and becomes("normal") and told()["hand"] == 0, (r, told()))
    r = shortcut("right"); click(*r[2])
    check("a right click is the menu too: upside down", becomes("180"), told())
    r = shortcut("right"); shot("menu-turned"); click(*r[0])
    check("upright is as Settings has it: nothing left to end", becomes("normal") and told()["hand"] == 0, told())
    r = shortcut("right"); click(*r[3]); becomes("270")
    ipc("SET_MONITOR_TRANSFORM headless 90")
    check("Settings' choice ends it", becomes("90") and told()["hand"] == 0 and stays("90", 1), told())
    ipc("SET_MONITOR_TRANSFORM headless normal")
    for f, want in ((1, "90"), (2, "180"), (3, "270"), (4, "normal")):
        press(f)
        check(f"a key: {want}", becomes(want), told())
    # A sensor that is there after all.
    os.makedirs(f"{work}/iio/iio:device0", exist_ok=True)
    for name, v in (("in_accel_x_raw", 0), ("in_accel_y_raw", -1000), ("in_accel_scale", 0.0098), ("name", "made-up")):
        with open(f"{work}/iio/iio:device0/{name}", "w") as f:
            f.write(f"{v}\n")
    press(1); becomes("90")
    lie("bottom"); msg("fold", "off")
    time.sleep(1)
    check("open: as turned by hand", stays("90", 1) and told()["sensor"] == "made-up", told())
    r = shortcut("right"); shot("menu-auto")
    check("Auto-rotate is in the menu now", r and len(r) == 5, r)
    msg("realkey", 1); time.sleep(0.4)
    msg("fold", "on")
    check("folded: it turns by itself, and what was by hand is over", becomes("180") and told()["hand"] == 0, told())
    r = shortcut("right"); shot("menu-turning"); click(*r[2])
    check("a side can't be picked meanwhile", stays("180", 1), told())
    if menu():
        msg("realkey", 1); time.sleep(0.5)
    r = shortcut("right"); click(*r[0])
    check("Auto-rotate off: it stays", not told()["auto"] and told()["locked"] and stays("180", 1), told())
    r = shortcut("right"); click(*r[2])
    check("and now a side can", becomes("90"), told())
    press(5)
    check("a key: Auto-rotate on", told()["auto"] and becomes("180"), told())
    shortcut()
    lie("top")
    check("a click holds it", stays("180", 1.2) and told()["locked"], told())
    shortcut()
    check("and lets go", becomes("normal"), told())
