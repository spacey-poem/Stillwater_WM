"""settings_keyboard.sh's part in its session. argv: the part, where pictures go."""
import os
import subprocess
import sys
import time

part, shots = sys.argv[1:3]
BIN = os.environ["MSC_BIN"]
KEYS = dict(esc=1, tab=15, enter=28, ctrl=29, z=44, shift=42, space=57, f6=64, home=102, up=103, left=105, right=106, end=107, down=108, pgdn=109)
CONF = os.environ["XDG_CONFIG_HOME"]


def msg(*a):
    return subprocess.run([BIN, "msg", *map(str, a)], capture_output=True, text=True, check=False).stdout


def key(*chords, gap=0.12):
    """"shift+tab": held, pressed, let go. gap 0: as fast as they can be sent."""
    for c in chords:
        *mods, k = c.split("+")
        for m in mods:
            msg("testkey", KEYS[m], "press")
        msg("testkey", KEYS[k])
        for m in reversed(mods):
            msg("testkey", KEYS[m], "release")
        time.sleep(gap)


def shot(name):
    time.sleep(0.9)
    subprocess.run(["grim", os.path.join(shots, f"kb-{name}.png")], check=False)


if part == "page":  # nobody reads the window yet, and the keys come faster than the frames
    key("tab", "tab", "tab", "shift+tab", gap=0)

from a11y import *  # noqa: E402

a = app("Settings")
get = lambda **k: find(a, **k)


def fresh():
    time.sleep(0.25)
    Atspi.get_desktop(0).clear_cache()


def at():
    return ",".join(rid(n) for n, _ in walk(a) if on(n, S.FOCUSED) and rid(n))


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
        was = at()
        key(k)
        for _ in range(8):  # told a few times a second while something moves
            fresh()
            if at() not in (was, ""):
                break
        out.append(at())
    return out


def go(k, want, most=14):
    fresh()
    for _ in range(most):
        if want(at()):
            return True
        stops(k, 1)
    return want(at())


def read(name):
    p = os.path.join(CONF, "stillwater", name)
    return open(p).read() if os.path.exists(p) else ""


page_is = lambda t: any(n.get_role() == R.PANEL and n.get_name() == t for n, _ in walk(a))
pref = lambda k: next((w.split("=")[1] for l in read("input.conf").splitlines() for w in [l.replace(" ", "")] if w.startswith(k + "=")), "0")

if part == "page":
    here_is("keys sent before the first noted frame all count", "a11y/speech")
    key("shift+tab")
    here_is("the page's first control", "speech/reader")
    shot("page")
    seen = ["speech/reader"] + stops("tab", 7)
    print("     stops:", seen)
    until("a switch is a stop, a run of rows one", lambda: seen == ["speech/reader", "a11y/speech", "kbd/sw/sticky_keys", "kbd/sw/shift_caps", "a11y/keys#screen_keyboard", "kbd/sw/osk_secret", "a11y/keys", "term/fold"])
    key("shift+tab", "end")
    here_is("End: the last row", "a11y/windows#buttons")
    until("scrolled into view, clear of the terminal", lambda: on(get(id=at()), S.SHOWING))
    shot("end")
    stops("up", 3)
    here_is("up through the page, from row to switch", "kbd/sw/osk_secret")
    stops("up", 3)
    here_is("a switch", "kbd/sw/sticky_keys")
    key("space")
    until("Space turns it on", lambda: pref("sticky_keys") == "1" and on(get(id="kbd/sw/sticky_keys"), S.CHECKED))
    here_is("and it keeps the keyboard", "kbd/sw/sticky_keys")
    key("enter")
    until("Enter off again", lambda: pref("sticky_keys") == "0")
    go("up", lambda s: s == "speech/reader")
    until("the way up has it in view", lambda: on(get(id="speech/reader"), S.SHOWING))
    if on(get(id="speech/reader"), S.SENSITIVE):
        key("space")
        until("the screen reader, on the same file as Speech", lambda: "reader=1" in read("speech.conf"))
        key("space")
        until("and off", lambda: "reader=0" in read("speech.conf"))
    go("down", lambda s: s == "a11y/cursor")
    key("enter")
    until("a row goes to its page", lambda: page_is("Cursor"))
    here_is("on that page's first control", lambda s: s.startswith("cursor/"))
    size = lambda: get(id="cursor/slider/size").get_value_iface().get_current_value()
    go("tab", lambda s: s == "cursor/slider/size")
    was = size()
    key("right")
    until("an arrow steps a slider", lambda: size() > was)
    key("left")
    until("and back", lambda: size() == was)
    key("down")
    here_is("down leaves it as it is", lambda s: s != "cursor/slider/size")
    until("its value", lambda: size() == was)
    key("esc")
    here_is("Escape: nothing has the keyboard", "")
    key("z")
    here_is("a letter goes to the search", "search")
    until("and is typed there", lambda: Atspi.Text.get_text(get(id="search"), 0, -1) == "z")

if part == "window":
    key("down", "down", gap=0.3)
    until("the arrows scroll while nothing has the keyboard", lambda: (get(id="scrollbar") or 0) and get(id="scrollbar").get_value_iface().get_current_value() > 100)
    key("up", "up")
    key("shift+tab")
    here_is("Shift+Tab from the page: the page open in the list", "page/pointer")
    shot("sidebar")
    key("left")
    here_is("left: its group", "group/input")
    key("left")
    until("left again folds it", lambda: not on(get(id="group/input"), S.EXPANDED) and not get(id="page/pointer"))
    key("right")
    until("right opens it", lambda: on(get(id="group/input"), S.EXPANDED) and get(id="page/pointer"))
    key("right")
    here_is("right again: into it", "page/pointer")
    key("down", "down")
    here_is("down the list", "page/keys")
    key("enter")
    until("Enter opens the page", lambda: page_is("Keyboard"))
    here_is("the list keeps the keyboard", "page/keys")
    key("shift+tab")
    here_is("the search field", "search")
    key("shift+tab")
    here_is("the title bar", lambda s: s in ("close", "minimize", "maximize", "back", "sidebar/close") or s.startswith("section/"))
    key("home")
    here_is("its first button", "sidebar/close")
    shot("titlebar")
    key("space")
    time.sleep(0.6)
    fresh()
    wide = lambda: next(n for n, _ in walk(a) if rid(n) == "page/keys").get_component_iface().get_extents(Atspi.CoordType.WINDOW).width
    until("folded", lambda: wide() < 80)
    key("f6")
    here_is("F6: the list", lambda s: s.startswith("page/") or s == "search")
    key("tab") if at() == "search" else None
    until("and it unfolds", lambda: wide() > 150)
    shot("rail")
    key("f6")
    here_is("F6: the page", lambda s: s.startswith("kbd/"))
    until("the list folds again", lambda: wide() < 80)
    n = stops("tab", 3)
    until("a slider's marks and a row's switch are no stops", lambda: not any("/tick/" in s or s.endswith("/sw") for s in n))
    key("f6")
    here_is("F6: the terminal", lambda s: s.startswith("term/"))
    key("enter")
    here_is("opened, it has the keyboard", "term/grid")
    key("tab", "f6", "esc")
    here_is("and its own Tab, F6 and Escape", "term/grid")
    shot("terminal")
    key("ctrl+tab")
    here_is("Ctrl+Tab leaves it", lambda s: s and s != "term/grid")
    msg("pointer", 900, 300)
    msg("pointer", 900, 300, "press")
    msg("pointer", 900, 300, "release")
    here_is("a click puts the ring away", "")

if part == "dialog":
    go("tab", lambda s: s.startswith("keys/add") or s == "keys/new", 60)
    opener = at()
    print("     opened from:", opener)
    key("enter")
    until("the card", lambda: get(role=R.DIALOG))
    msg("realkey", KEYS["esc"])  # recording: every key is a shortcut's; Escape stops it
    until("Escape only stops the recording", lambda: get(role=R.DIALOG) and not any("Listening" in (n.get_name() or "") for n, _ in walk(a)))
    walked = stops("tab", 14)
    print("     stops:", walked)
    until("Tab stays in the card", lambda: all(s.startswith("keys/dlg/") for s in walked) and len(set(walked)) >= 4)
    until("the actions for speech are offered", lambda: get(id="keys/dlg/group/Speech"))
    go("tab", lambda s: s.startswith("keys/dlg/group/"))
    was = at()
    key("right")
    here_is("arrows choose the group", lambda s: s.startswith("keys/dlg/group/") and s != was)
    shot("dialog")
    go("tab", lambda s: s == "keys/dlg/cancel")
    key("space")
    until("Space on Cancel closes it", lambda: not get(role=R.DIALOG))
    here_is("back on what opened it", opener)
