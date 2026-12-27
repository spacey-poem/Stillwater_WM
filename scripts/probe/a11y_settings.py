"""a11y_apps.sh's part in Settings' session. argv: Settings' log."""
import sys
import threading

from a11y import *

from gi.repository import GLib

log = lambda: open(sys.argv[1]).read()
a = None
end = time.time() + 20
while a is None and time.time() < end:  # by its name only: that wakes nothing
    d = Atspi.get_desktop(0)
    a = next((k for k in (d.get_child_at_index(i) for i in range(d.get_child_count())) if k and k.get_name() == "Settings"), None)
    time.sleep(0.2)
win = a.get_child_at_index(0)
until("the window has its title", lambda: win.get_name() == "Settings" and win.get_role() == R.FRAME)
time.sleep(1.2)
print(("FAIL" if "being read" in log() else "PASS") + " names and titles alone don't make it draw for a reader")

heard = []
listener = Atspi.EventListener.new(lambda e: heard.append((e.type, e.source and e.source.get_name(), e.detail1)))
get = lambda **k: find(a, **k)
do = lambda **k: Atspi.Action.do_action(get(**k), 0)

until("the tree is there on the first question", lambda: get(id="page/sound") and get(name="Title bar"))
print(("PASS" if "being read" in log() else "FAIL") + " asked for its insides, it is being read")
until("the page shown is the selected one", lambda: on(get(id="page/sound"), S.SELECTED) and on(get(id="group/system"), S.EXPANDED))
until("what can't be pressed says so and isn't", lambda: not on(get(id="back"), S.SENSITIVE) and not Atspi.Action.do_action(get(id="back"), 0)
      if get(id="back").get_n_actions() else not on(get(id="back"), S.SENSITIVE))

do(id="page/cursor")
until("pressed: another page", lambda: on(get(id="page/cursor"), S.SELECTED) and get(id="cursor/slider/size"))
Atspi.Value.set_current_value(get(id="cursor/slider/size"), 48)
until("a slider set to a value", lambda: Atspi.Value.get_current_value(get(id="cursor/slider/size")) == 48)

for t in ("object:state-changed:checked", "object:text-changed", "object:children-changed"):
    listener.register(t)
do(id="group/input")
until("a group unfolded", lambda: get(id="page/keys"))
do(id="page/keys")
until("a switch, pressed", lambda: get(id="kbd/sw/shift_caps"))
was = on(get(id="kbd/sw/shift_caps"), S.CHECKED)
do(id="kbd/sw/shift_caps")
until("it changed", lambda: on(get(id="kbd/sw/shift_caps"), S.CHECKED) != was)


def pumped(test):
    c = GLib.MainContext.default()
    while c.pending():
        c.iteration(False)
    return test()


until("and said so as an event", lambda: pumped(lambda: any("checked" in t and n == "Double-tap Shift for Caps Lock" and d == (not was) for t, n, d in heard)))

far = get(id="keys/add")
hidden = not on(far, S.SHOWING)
Atspi.Component.scroll_to(far, Atspi.ScrollType.ANYWHERE)
until("scrolled into view on request", lambda: hidden and on(get(id="keys/add"), S.SHOWING))
do(id="keys/add")
until("a dialog, named by its title", lambda: get(role=R.DIALOG, name="New shortcut"))
do(id="page/sound")
time.sleep(0.6)
until("what is behind it can't be pressed", lambda: get(role=R.DIALOG) and not on(get(id="page/sound"), S.SELECTED))
until("but what is in it can", lambda: Atspi.Action.do_action(get(name="Cancel"), 0))
until("closed", lambda: not get(role=R.DIALOG))

Atspi.EditableText.set_text_contents(get(id="search"), "blué")
until("text put into a field", lambda: Atspi.Text.get_text(get(id="search"), 0, -1) == "blué" and on(get(id="search"), S.FOCUSED))
until("a text event", lambda: pumped(lambda: any("text-changed:insert" in t for t, _, _ in heard)))
until("inserted by characters", lambda: Atspi.EditableText.insert_text(get(id="search"), 4, "s", 1)
      and time.sleep(0.4) is None and Atspi.Text.get_text(get(id="search"), 0, -1).startswith("blués"))
Atspi.EditableText.set_text_contents(get(id="search"), "")
until("emptied", lambda: Atspi.Text.get_text(get(id="search"), 0, -1) == "" and get(id="group/privacy"))

do(id="group/privacy")
until("the lock screen's page", lambda: get(id="page/lock"))
do(id="page/lock")
until("a secret's field", lambda: get(id="lock/pin").get_role() == R.PASSWORD_TEXT)
Atspi.EditableText.set_text_contents(get(id="lock/pin"), "731946")
until("a secret typed is told as dots", lambda: Atspi.Text.get_text(get(id="lock/pin"), 0, -1) == "••••••")
until("and is nowhere in the tree", lambda: "731946" not in dump(a))
do(id="page/sound")

unnamed = [line(n) for n, _ in walk(a) if n.get_n_actions() and not n.get_name()]
print(("PASS" if not unnamed else "FAIL") + " everything that can be pressed has a name", *unnamed)
