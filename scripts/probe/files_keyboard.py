"""files_keyboard.sh's part in its session. argv: the part, the folder shown, where pictures go."""
import os
import subprocess
import sys

part, here, shots = sys.argv[1:4]
BIN = os.environ["MSC_BIN"]
KEYS = dict(esc=1, tab=15, enter=28, ctrl=29, a=30, s=31, d=32, f=33, l=38, shift=42, z=44, x=45, space=57, f2=60, f6=64,
            f10=68, home=102, up=103, left=105, right=106, end=107, down=108, delete=111, menu=127)


def msg(*a):
    subprocess.run([BIN, "msg", *map(str, a)], stdout=subprocess.DEVNULL, check=False)


def key(*chords, gap=0.12):
    """"shift+tab": held, pressed, let go. gap 0: as fast as they can be sent."""
    import time
    for c in chords:
        *mods, k = c.split("+")
        for m in mods:
            msg("testkey", KEYS[m], "press")
        msg("testkey", KEYS[k])
        for m in reversed(mods):
            msg("testkey", KEYS[m], "release")
        time.sleep(gap)


def shot(name):
    import time
    time.sleep(1.2)  # told before it is on the screen: a headless session draws a menu late
    subprocess.run(["grim", os.path.join(shots, f"kb-{name}.png")], check=False)


# Nobody reads the window yet, and the keys come faster than the frames
if part == "folder":
    key("tab", "tab", "tab", "shift+tab", gap=0)

from a11y import *  # noqa: E402

a = app("Files")
get = lambda **k: find(a, **k)


def at():
    """The id of what has the keyboard; a file by its name."""
    got = [n for n, _ in walk(a) if on(n, S.FOCUSED) and rid(n)]
    return ",".join(n.get_name() if rid(n).startswith("file/") else rid(n) for n in got)


def here_is(what, want):
    seen = [""]

    def test():
        seen[0] = at()
        return want(seen[0]) if callable(want) else seen[0] == want
    if not until(what, test, 4.0):
        print("     it is on:", seen[0], flush=True)


def stops(k, n):
    out = []
    for _ in range(n):
        key(k)
        time.sleep(0.25)
        Atspi.get_desktop(0).clear_cache()
        out.append(at())
    return out


def text(n):
    t = n.get_text_iface()
    return Atspi.Text.get_text(t, 0, Atspi.Text.get_character_count(t))


def go(k, want, most=12):
    """k, until what has the keyboard is wanted."""
    for _ in range(most):
        time.sleep(0.25)
        Atspi.get_desktop(0).clear_cache()
        if want(at()):
            return True
        key(k)
    return False


if part == "folder":
    here_is("keys sent before the first noted frame all count", lambda s: s and s != "Sub")
    key("esc")
    here_is("Escape: back to the files", "Sub")
    round_ = stops("tab", 7)
    print("     stops:", round_)
    kinds = [s.split("/")[0] for s in round_]
    until("each region is a stop or two, and round again", lambda: len(set(round_)) <= 7 and "sidebar" in kinds + ["sidebar"] and
          any(s.startswith("place/") for s in round_) and "filter" in round_ and "status" in kinds and "Sub" in round_)
    while at() != "Sub":
        key("tab")
        time.sleep(0.25)
        Atspi.get_desktop(0).clear_cache()
    back = stops("shift+tab", len(set(round_)))
    print("     back:", back)
    until("Shift+Tab goes the same way back", lambda: back[:-1] == [s for s in reversed(round_[:round_.index("Sub")])] and back[-1] == "Sub")
    key("right")
    until("the arrows are the files'", lambda: on(get(role=R.LIST_ITEM, name="Two"), S.SELECTED))
    shot("file")
    key("shift+f6")
    here_is("Shift+F6: the sidebar", lambda s: s.startswith("place/"))
    key("home")
    first = at()
    key("down", "down")
    here_is("down in it", lambda s: s.startswith("place/") and s != first)
    shot("sidebar")
    n = len(os.listdir(here))
    key("delete")
    time.sleep(0.6)
    until("Delete there leaves the files alone", lambda: len(os.listdir(here)) == n)
    key("menu")
    until("the Menu key: the place's menu", lambda: get(role=R.MENU))
    here_is("on its first row", lambda s: "/" in s and not s.startswith("place/"))
    key("esc")
    here_is("Escape: back on the place", lambda s: s.startswith("place/"))
    key("shift+tab")  # while the menu may still be fading over it
    here_is("the filter", "filter")
    key("shift+tab")
    here_is("the toolbar", lambda s: s.startswith(("nav/", "sidebar/", "crumb")))
    key("end")
    here_is("End: its last", "close")
    key("home", "right")
    shot("toolbar")
    until("the ring on a toolbar button", lambda: at())
    for _ in range(12):
        if at() == "view/mode":
            break
        key("right")
        time.sleep(0.15)
        Atspi.get_desktop(0).clear_cache()
    here_is("right to the view button, over the field", "view/mode")
    was = get(id="view/mode").get_name()
    key("space")
    until("Space presses it", lambda: get(id="view/mode").get_name() != was)
    here_is("and it keeps the keyboard", "view/mode")
    if get(id="header/col/name"):
        key("tab", "tab", "tab")
        here_is("a list's column headers are a stop", "header/col/name")
        shot("columns")
    # The rail: folded, the keyboard unfolds it
    key("esc")
    go("shift+f6", lambda s: s.startswith(("sidebar/", "nav/", "crumb", "view/")))
    key("home")
    here_is("the sidebar's own button", "sidebar/close")
    key("enter")
    time.sleep(0.6)
    key("f6")
    here_is("folded, F6 goes into it", lambda s: s.startswith("place/"))
    until("and it unfolds", lambda: next(n for n, _ in walk(a) if rid(n).startswith("place/")).get_component_iface().get_extents(Atspi.CoordType.WINDOW).width > 200)
    shot("rail")
    key("esc")
    until("leaving, it folds", lambda: next(n for n, _ in walk(a) if rid(n).startswith("place/")).get_component_iface().get_extents(Atspi.CoordType.WINDOW).width < 80)
    msg("pointer", 700, 500)

if part == "menus":
    key("shift+tab")
    for _ in range(4):
        if at() == "filter":
            break
        key("shift+tab")
        time.sleep(0.25)
        Atspi.get_desktop(0).clear_cache()
    key("shift+tab", "end", "left", "left", "left")
    for _ in range(8):
        if at() == "view/sort":
            break
        key("left")
        time.sleep(0.2)
        Atspi.get_desktop(0).clear_cache()
    here_is("the sort button", "view/sort")
    key("enter")
    here_is("its menu, on the row that is ticked", lambda s: s.startswith("menu/sort"))
    top = at()
    shot("menu")
    key("down")
    here_is("down a row", lambda s: s.startswith("menu/") and s != top)
    key("up", "up")
    here_is("up round to the last", lambda s: s.startswith("menu/") and s != top)
    key("tab")
    until("Tab stays in the menu", lambda: get(role=R.MENU) and at().startswith("menu/"))
    key("esc")
    here_is("Escape: back on the button", "view/sort")
    key("esc", "down")
    until("Escape, then the files", lambda: any(on(n, S.SELECTED) for n, _ in walk(a) if rid(n).startswith("file/")))
    key("end")
    until("the last file", lambda: on(get(role=R.LIST_ITEM, name="c.txt"), S.SELECTED))
    key("f2")
    here_is("a dialog's field", "namedlg/field")
    key("tab")
    here_is("Tab: Cancel", "namedlg/cancel")
    shot("dialog")
    key("tab")
    here_is("OK", "namedlg/ok")
    key("tab")
    here_is("round to the field: nothing outside the dialog", "namedlg/field")
    key("tab", "space")
    until("Space on Cancel closes it", lambda: not get(role=R.DIALOG))
    until("nothing renamed", lambda: os.path.exists(os.path.join(here, "c.txt")))
    key("shift+delete")
    until("a question", lambda: get(role=R.DIALOG))
    key("tab")
    here_is("its Cancel first", "confirm/no")
    key("enter")
    until("Enter on Cancel is Cancel", lambda: not get(role=R.DIALOG) and os.path.exists(os.path.join(here, "c.txt")))
    key("shift+delete")
    until("asked again", lambda: get(role=R.DIALOG))
    key("tab", "tab")
    here_is("Delete", "confirm/yes")
    key("enter")
    until("and pressed", lambda: not os.path.exists(os.path.join(here, "c.txt")))

if part == "page":
    key("down", "end")
    until("a file", lambda: on(get(role=R.LIST_ITEM, name="c.txt"), S.SELECTED))
    key("menu")
    until("its page", lambda: get(id="page/close"))
    until("read", lambda: get(id="page/doc/note"))
    key("tab")
    here_is("Tab: the page's header", "page/close")
    walked = []
    for _ in range(40):
        key("tab")
        time.sleep(0.2)
        Atspi.get_desktop(0).clear_cache()
        walked.append(at())
        if walked[-1] == "page/close":
            break
    print("     page stops:", walked)
    until("every stop has the focus on one control", lambda: all(w and "," not in w for w in walked))
    until("through the note and out of it", lambda: "page/doc/note" in walked and walked.index("page/doc/note") < len(walked) - 1)
    until("the tag field, the permissions as one stop, the terminal's bar", lambda: "page/doc/tagin" in walked and
          sum(w.startswith("page/perm/") and w[10:].isdigit() for w in walked) == 1 and any(w.startswith("page/term/") for w in walked))
    until("the files under the page are not among them", lambda: not any("/" not in w for w in walked if w not in ("minimize", "maximize", "close", "filter")))
    while not at().startswith("page/perm/"):
        key("tab")
        time.sleep(0.15)
        Atspi.get_desktop(0).clear_cache()
    n = get(id=at())
    until("what has the focus is scrolled into view", lambda: on(get(id=at()), S.SHOWING))
    shot("page")
    was = at()
    key("right")
    here_is("arrows in the grid", lambda s: s.startswith("page/perm/") and s != was)
    mode = os.stat(os.path.join(here, "c.txt")).st_mode
    key("space")
    until("Space there changes the mode", lambda: os.stat(os.path.join(here, "c.txt")).st_mode != mode)
    while not at().startswith("page/term/"):
        key("tab")
        time.sleep(0.15)
        Atspi.get_desktop(0).clear_cache()
    key("home", "enter")
    until("the terminal opens", lambda: get(id="page/term/grid"))
    here_is("and has the keyboard", "page/term/grid")
    key("tab")
    time.sleep(0.3)
    here_is("Tab is the shell's", "page/term/grid")
    key("ctrl+shift+tab")
    here_is("Ctrl+Shift+Tab leaves it", lambda s: s and s != "page/term/grid")
    shot("term")
    key("esc")
    until("Escape: the folder again", lambda: not get(id="page/close"))
    here_is("on the file it was", "c.txt")

if part == "more":
    # The folder tree: right opens a branch and goes in, left goes out and folds it
    go("f6", lambda s: s.startswith("tree/nav/"))
    docs = at()
    until("the tree is on the folder shown", lambda: docs.endswith("/Docs"))
    key("down")
    here_is("down to Sub", docs + "/Sub")
    key("right")
    until("right opens it", lambda: get(id=docs + "/Sub/Deep"))
    key("right")
    here_is("right again goes in", docs + "/Sub/Deep")
    key("left")
    here_is("left: out to Sub", docs + "/Sub")
    key("left")
    until("left again folds it", lambda: not get(id=docs + "/Sub/Deep"))
    key("d")
    here_is("a letter: the row that begins with it", lambda s: s.startswith("tree/nav/") and s != docs + "/Sub")
    shot("tree")
    # Files' settings
    go("shift+f6", lambda s: s.startswith("place/"))
    key("end")
    here_is("End: Settings, below the places", "nav/settings")
    key("enter")
    until("its page", lambda: get(id="settings/tab/vault"))
    walked = []
    for _ in range(30):
        key("tab")
        time.sleep(0.2)
        Atspi.get_desktop(0).clear_cache()
        if at() in walked:
            break
        walked.append(at())
    print("     settings' stops:", walked)
    until("each on one control", lambda: walked and all(w and "," not in w for w in walked))
    go("tab", lambda s: s.startswith("settings/tab/"), 30)
    key("tab")
    here_is("the plugin's folder field", "vault/settings/path")
    key("s", "a")
    until("typed into it", lambda: "sa" in text(get(id="vault/settings/path")))
    key("tab")
    here_is("Tab leaves it", lambda s: s.startswith("vault/settings/") and s != "vault/settings/path")
    key("d")
    go("tab", lambda s: s.startswith("vault/settings/idle/"))
    was = at()
    key("right", "space")
    here_is("arrows along a row of choices", lambda s: s.startswith("vault/settings/idle/") and s != was)
    until("no more went into the field", lambda: text(get(id="vault/settings/path")).strip() == "sa")
    shot("settings")
    key("esc")
    until("Escape: the folder", lambda: not get(id="settings/tab/vault"))
    # The viewer
    key("esc", "end")
    until("the picture", lambda: on(get(role=R.LIST_ITEM, name="z.png"), S.SELECTED))
    key("space")
    until("Space: the viewer", lambda: any(rid(n).startswith("viewer/") for n, _ in walk(a)))
    key("tab")
    here_is("the first Tab: its first button", lambda s: s.startswith("viewer/"))
    walked = stops("tab", 8)
    print("     viewer's stops:", walked)
    until("Tab stays in the viewer", lambda: all(w.startswith("viewer/") for w in walked))
    shot("viewer")
    key("esc")
    until("Escape closes it", lambda: not any(rid(n).startswith("viewer/") for n, _ in walk(a)))
    until("the picture still", lambda: on(get(role=R.LIST_ITEM, name="z.png"), S.SELECTED))
