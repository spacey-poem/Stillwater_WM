"""files_tree.sh's part in its session. argv: the folder shown, where pictures go, "1" with the pretend drives."""
import json
import os
import subprocess
import sys

from a11y import *

here, shots, drives = sys.argv[1:4]
BIN = os.environ["MSC_BIN"]
a = app("Files")


def msg(*args):
    return subprocess.run([BIN, "msg", *map(str, args)], capture_output=True, text=True, check=False).stdout


def origin():
    state = json.loads(msg("plugin", "windows"))
    wins = [w for ws in state["workspaces"] for w in ws["windows"]]
    return wins[0]["x"], wins[0]["y"]


def fresh():
    Atspi.get_desktop(0).clear_cache()


def row(path):
    fresh()
    return find(a, id="tree/nav/" + path)


def item(name):
    fresh()
    return find(a, role=R.LIST_ITEM, name=name)


def arrow(path):
    n = row(path)
    return n is not None and on(n, S.EXPANDABLE)


def centre(node):
    e = node.get_component_iface().get_extents(Atspi.CoordType.WINDOW)
    x, y = origin()
    return int(x + e.x + e.width / 2), int(y + e.y + e.height / 2)


def pointer(x, y, *what):
    msg("pointer", x, y, *what)
    time.sleep(0.15)


def drag(name, target, shot=None):
    (x, y), (tx, ty) = centre(item(name)), centre(target)
    pointer(x, y)
    pointer(x, y, "press")
    for step in range(1, 9):
        pointer(x + (tx - x) * step // 8, y + (ty - y) * step // 8)
    pointer(tx, ty + 1)
    if shot:
        time.sleep(0.8)
        subprocess.run(["grim", os.path.join(shots, shot + ".png")], check=False)
    pointer(tx, ty + 1, "release")
    time.sleep(1.0)


def said(words):
    fresh()
    return any(words in (n.get_name() or "") for n, _ in walk(a))


p = lambda *parts: os.path.join(here, *parts)

# ── the tree follows the disk ──
until("the tree shows the folder's folders", lambda: row(p("Sub")) and row(p("Locked")))
until("a folder with none inside has no arrow", lambda: not arrow(p("Sub")))
os.mkdir(p("Later"))
until("a new folder gets a row", lambda: row(p("Later")))
os.mkdir(p("Later", "In"))
# Later isn't listed (never opened): its arrow is looked at again when the folder around it changes
os.mkdir(p("Zed"))
until("a folder that got one inside gets an arrow", lambda: arrow(p("Later")))
os.rmdir(p("Zed"))
until("a removed folder loses its row", lambda: not row(p("Zed")))
os.mkdir(p(".hidden"))
time.sleep(1.0)
until("a hidden folder has no row", lambda: not row(p(".hidden")))
msg("testkey", 29, "press"), msg("testkey", 35), msg("testkey", 29, "release")
until("Ctrl+H shows it", lambda: row(p(".hidden")))
msg("testkey", 29, "press"), msg("testkey", 35), msg("testkey", 29, "release")
until("and hides it again", lambda: not row(p(".hidden")))
time.sleep(1.0)

# ── drops ──
drag("a.txt", row(p("Locked")), "locked")
until("a row that isn't writable refuses the drop", lambda: os.path.exists(p("a.txt")) and not os.path.exists(p("Locked", "a.txt")))
until("and says so", lambda: said("isn’t writable"))
drag("a.txt", row(p("Sub")), "row")
until("a drop on a row moves the file there", lambda: os.path.exists(p("Sub", "a.txt")) and not os.path.exists(p("a.txt")))
until("the list follows", lambda: not item("a.txt"))
time.sleep(1.0)
drag("b.txt", item("Locked"))
until("a folder tile that isn't writable refuses it too", lambda: os.path.exists(p("b.txt")) and not os.path.exists(p("Locked", "b.txt")))
drag("b.txt", item("Tile"))
until("a drop on a folder tile still works", lambda: os.path.exists(p("Tile", "b.txt")))
time.sleep(1.0)

# ── removable drives ──
if not drives:
    print("SKIP removable drives: no user namespaces here", flush=True)
else:
    # A root of its own shows the drive's name; Computer is folded down to it
    until("a removable drive is a root of the tree", lambda: row("/media/STICK") and row("/media/SEALED"))
    drag("c.txt", row("/media/SEALED"), "sealed")
    until("a read-only drive refuses the drop, and says so", lambda: said("“SEALED” isn’t writable"))
    time.sleep(0.5)
    drag("c.txt", row("/media/STICK"), "stick")
    time.sleep(1.0)
    # Another filesystem: a copy. Seen by going there, as the drive is in Files' own namespace
    until("a drop on a drive's root leaves the original", lambda: os.path.exists(p("c.txt")))
    Atspi.Action.do_action(row("/media/STICK"), 0)
    until("a press on the drive's row opens it", lambda: item("Photos"))
    until("and the copy is on it", lambda: item("c.txt"))
    until("the drive's root unfolds its own folders", lambda: row("/media/STICK/Photos"))
