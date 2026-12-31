"""plugin_a11y.sh's part in its session. argv: the part, where pictures go."""
import os
import subprocess
import sys
import time

part, shots = sys.argv[1:3]
BIN = os.environ["MSC_BIN"]
KEYS = dict(esc=1, two=3, tab=15, p=25, enter=28, ctrl=29, s=31, shift=42, space=57, f6=64, f10=68, home=102, up=103, pgup=104, left=105, right=106,
            end=107, down=108, pgdn=109, menu=127)

from a11y import *  # noqa: E402


def msg(*a):
    return subprocess.run([BIN, "msg", *map(str, a)], capture_output=True, text=True, check=False).stdout


def key(*chords, gap=0.12):
    for c in chords:
        *mods, k = c.split("+")
        for m in mods:
            msg("testkey", KEYS[m], "press")
        msg("testkey", KEYS[k])
        for m in reversed(mods):
            msg("testkey", KEYS[m], "release")
        time.sleep(gap)


def shot(name):
    time.sleep(0.8)
    subprocess.run(["grim", os.path.join(shots, f"ka-{name}.png")], check=False)


a = app("Install Music" if part == "install" else "Music")
short = lambda n: rid(n).split("|")[-1]  # the app's own id
get = lambda want, **k: next((n for n, _ in walk(a) if short(n) == want), None) if want else find(a, **k)
do = lambda want, i=0: Atspi.Action.do_action(get(want), i)
songs = lambda: [n for n, _ in walk(a) if short(n).startswith("song/")]
titled = lambda t: a.get_child_at_index(0).get_name() == t


def fresh():
    time.sleep(0.25)
    Atspi.get_desktop(0).clear_cache()


def at():
    return ",".join(short(n) for n, _ in walk(a) if on(n, S.FOCUSED) and rid(n))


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
        for _ in range(8):
            fresh()
            if at() not in (was, ""):
                break
        out.append(at())
    return out


if part == "read":
    until("the window is called as its page", lambda: titled("Albums"))
    until("its parts", lambda: all(find(a, role=R.PANEL, name=n) for n in ("Title bar", "Side pane", "Content", "Right pane", "Bottom bar")))
    until("an album, with who made it", lambda: get("album/0").get_name() == "Long Way" and get("album/0").get_description() == "Aurora Lanes")
    until("in a list, in the content", lambda: get("album/0").get_parent().get_role() == R.LIST and get("album/0").get_parent().get_parent().get_name() == "Content")
    until("icons and sliders have names", lambda: [get(i).get_name() for i in ("pl.play", "pl.seek", "pl.vol", "lib.rescan")]
          == ["Play", "Position", "Volume", "Read the folder again"])
    do("frame/page/songs")
    until("a page, pressed", lambda: titled("Songs") and on(get("frame/page/songs"), S.SELECTED))
    until("its songs", lambda: get("song/0") and get("song/0").get_name() == "Song 01" and "Aurora Lanes, Long Way, 0:20" == get("song/0").get_description())
    do("song/2")
    until("a song, pressed, plays", lambda: on(get("song/2"), S.SELECTED) and get("pl.play").get_name() == "Pause")
    until("the queue beside it", lambda: get("next/0") and any(on(n, S.SELECTED) and n.get_name() == "Song 03" for n, _ in walk(a) if short(n).startswith("next/")))
    until("what plays, by name", lambda: get("now").get_name() == "Now playing: Song 03")
    do("pl.play")
    until("paused", lambda: get("pl.play").get_name() == "Play")
    Atspi.Value.set_current_value(get("pl.vol"), 0.5)
    until("a slider set", lambda: abs(Atspi.Value.get_current_value(get("pl.vol")) - 0.5) < 0.02 and get("pl.vol").get_description() == "50 %")
    do("pl.shuffle")
    until("shuffle says it is on", lambda: get("pl.shuffle").get_description() == "on")
    row = get("song/1")
    names = [Atspi.Action.get_action_name(row, i) for i in range(row.get_n_actions())]
    print("     actions:", names)
    Atspi.Action.do_action(row, names.index("menu"))
    until("a row's menu", lambda: get("menu/0") and get("menu/0").get_role() == R.MENU_ITEM and get("menu/0").get_parent().get_role() == R.MENU)
    print("     menu:", [n.get_name() for n, _ in walk(a) if short(n).startswith("menu/")])
    do("menu/0")
    until("its entry, pressed, closes it", lambda: get("menu/0") is None)
    Atspi.EditableText.set_text_contents(get("search"), "paper")
    until("the search written into", lambda: get("song/0") and "Paper Boats" in get("song/0").get_description() and len(songs()) <= 8)
    do("frame/close")
    until("its close button", lambda: "stillwater.music" not in msg("plugin", "windows"))
if part == "install":
    print("     says:", [n.get_name() for n, _ in walk(a) if n.get_name()][:12])
    until("the installer's buttons", lambda: get("inst/ok"))
    key("tab")
    for _ in range(8):
        if at() == "inst/ok":
            break
        stops("tab", 1)
    here_is("Tab: to Install", "inst/ok")
    shot("install")
    key("enter")
    until("Enter installs it", lambda: find(a, name="Music is installed") and get("inst/open"))
    print("     says:", [n.get_name() for n, _ in walk(a) if n.get_name()][:6])
if part == "keys":
    fresh()
    key("tab")
    here_is("Tab: into the content", "album/0")
    key("right")
    here_is("right: the next album", "album/1")
    shot("albums")
    seen = stops("tab", 7)
    print("     stops:", seen)
    until("the transport is one stop, sliders one each, then the title bar", lambda: seen[:4] == ["pl.shuffle", "pl.seek", "pl.mute", "pl.vol"] and seen[4:] == ["frame/fold", "search", "frame/min"])
    key("esc")
    here_is("Escape: nowhere", "")
    key("f6", "f6")
    here_is("F6: the bottom bar", "pl.shuffle")
    key("right", "right")
    here_is("arrows in the transport", "pl.play")
    for _ in range(6):
        if at().startswith("frame/page/"):
            break
        stops("shift+tab", 1)
    here_is("back to the pages, at the one shown", "frame/page/albums")
    key("down", "down", "enter")
    until("Enter on a page", lambda: titled("Songs"))
    here_is("and it keeps the keyboard", "frame/page/songs")
    for _ in range(9):
        if at().startswith("song/"):
            break
        stops("tab", 1)
    here_is("the songs", "song/0")
    shot("songs")
    key(*["down"] * 25)
    here_is("down past what the window shows: every row", "song/25")
    until("and it can be seen", lambda: on(get("song/25"), S.SHOWING))
    shot("far")
    key("pgdn")
    until("Page Down goes on", lambda: at().startswith("song/") and int(at()[5:]) >= 25)
    key("pgup", "pgup")
    here_is("Page Up: still a song", lambda k: k.startswith("song/"))
    key("end")
    here_is("End: the last of all", "song/39")
    key("home")
    here_is("Home: the first", "song/0")
if part == "menu":
    do("frame/page/songs")
    until("the songs", lambda: get("song/0"))
    for _ in range(9):
        if at().startswith("song/"):
            break
        stops("tab", 1)
    here_is("Tab: the sort headings, then the songs", "song/0")
    key("down", "enter")
    until("Enter plays it", lambda: on(get("song/1"), S.SELECTED) and get("pl.play").get_name() == "Pause")
    here_is("the row keeps the keyboard", "song/1")
    key("menu")
    here_is("Menu: its menu, at the first entry", "menu/0")
    shot("menu")
    key("up")
    here_is("up from the first: the last", lambda k: k.startswith("menu/") and k != "menu/0")
    key("tab")
    here_is("Tab stays in it", lambda k: k.startswith("menu/"))
    key("esc")
    here_is("Escape: back on the row", "song/1")
    until("the menu is gone", lambda: get("menu/0") is None)
    was = get("pl.play").get_name()
    key("esc", "space")
    until("without the ring, Space is the app's", lambda: get("pl.play").get_name() != was)
    # A dialog with a field
    do("plist.new")
    until("a dialog", lambda: any(n.get_role() == R.DIALOG for n, _ in walk(a)))
    do("frame/page/albums")
    fresh()
    print(("PASS" if titled("Songs") else "FAIL") + " what is behind it can't be pressed")
    print("     in it:", [(short(n), n.get_role_name()) for d, _ in walk(a) if d.get_role() == R.DIALOG for n, _ in walk(d) if rid(n)])
    field = at()
    key("p", "p")
    seen = stops("tab", 4)
    print("     from", field, ":", seen)
    until("Tab stays in the dialog", lambda: len(set(seen)) >= 2 and not any(k.startswith(("song/", "frame/", "pl.")) for k in seen))
    shot("dialog")
    key("esc")
    until("Escape closes it", lambda: not any(n.get_role() == R.DIALOG for n, _ in walk(a)))
    # The host's own window: which folder
    do("lib.folder")
    a = app("Choose a folder for Music")
    until("the folder picker, by name", lambda: get("pick/up") and get("pick/choose") and get("pick/cancel"))
    print("     folders:", [(n.get_name(), n.get_role_name()) for n, _ in walk(a) if short(n).startswith("pick/")])
    fresh()
    key("tab")
    for _ in range(5):
        if at().startswith("pick/dir/"):
            break
        stops("tab", 1)
    here_is("Tab: into its folders", lambda k: k.startswith("pick/dir/"))
    shot("picker")
    was = [n.get_name() for n, _ in walk(a) if short(n).startswith("pick/dir/")]
    key("enter")
    until("Enter goes into one", lambda: [n.get_name() for n, _ in walk(a) if short(n).startswith("pick/dir/")] != was)
