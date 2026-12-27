"""a11y_apps.sh's part in Files' session. argv: the folder shown (Sub/in.txt, a.txt, b.md)."""
import os
import sys

from a11y import *

a, here = app("Files"), sys.argv[1]
get = lambda **k: find(a, **k)
act = lambda n, i=0: Atspi.Action.do_action(n, i)
item = lambda name: get(role=R.LIST_ITEM, name=name)

until("the folder's items, with what they are", lambda: item("Sub").get_description().startswith("Folder") and "Plain Text" in item("a.txt").get_description())
until("their place in the list", lambda: item("a.txt").get_attributes().get("posinset") == "2" and item("a.txt").get_attributes().get("setsize") == "3")
act(item("a.txt"))
until("a press selects", lambda: on(item("a.txt"), S.SELECTED) and not on(item("b.md"), S.SELECTED))
act(item("a.txt"))
until("and again unselects", lambda: not on(item("a.txt"), S.SELECTED))
act(item("a.txt")), act(item("a.txt"))
time.sleep(0.4)
until("two at once are no double click", lambda: item("a.txt") and not on(item("a.txt"), S.SELECTED))

# A reader holds on to "a.txt"; another file takes its place before it presses.
time.sleep(0.6)
held = item("b.md")
open(os.path.join(here, "a0.txt"), "w").write("x")
until("a new file is listed", lambda: item("a0.txt"))
act(held)
until("a press goes to the file it was meant for", lambda: on(item("b.md"), S.SELECTED) and not on(item("a.txt"), S.SELECTED))
act(item("b.md"))
held = item("a0.txt")
os.remove(os.path.join(here, "a0.txt"))
until("a file gone isn't listed", lambda: item("a.txt") and not item("a0.txt"))
try:
    gone = not act(held)
except Exception:
    gone = True
time.sleep(0.5)
until("nor can it be pressed", lambda: gone and not any(on(item(n), S.SELECTED) for n in ("Sub", "a.txt", "b.md")))

act(item("a.txt"), 2)
until("its menu: the item's page", lambda: get(role=R.PANEL, name="a.txt") and get(id="page/close"))
until("the folder isn't there to press meanwhile", lambda: not get(id="file/0"))
until("nothing scrolled under the terminal's bar names it", lambda: get(id="page/term/bar").get_name() == "Terminal")
until("the page has been read", lambda: get(id="page/doc/note"))
Atspi.EditableText.set_text_contents(get(id="page/doc/note"), "Two\nlines")
until("a note, several lines", lambda: Atspi.Text.get_text(get(id="page/doc/note"), 0, -1) == "Two\nlines" and on(get(id="page/doc/note"), S.MULTI_LINE))
act(get(id="menu/rename"))
until("a dialog with the name in its field", lambda: get(role=R.DIALOG) and Atspi.Text.get_text(get(id="namedlg/field"), 0, -1) == "a.txt")
Atspi.EditableText.set_text_contents(get(id="namedlg/field"), "renamed.txt")
until("the new name typed", lambda: Atspi.Text.get_text(get(id="namedlg/field"), 0, -1) == "renamed.txt")
act(get(id="namedlg/ok"))
until("renamed on the disk", lambda: os.path.exists(os.path.join(here, "renamed.txt")) and not os.path.exists(os.path.join(here, "a.txt")))
if get(id="page/close"):
    act(get(id="page/close"))
until("back in the folder", lambda: item("renamed.txt") and not get(id="page/close"))

act(item("Sub"), 1)
until("open goes into a folder", lambda: item("in.txt") and on(get(role=R.LINK, name="Sub"), S.SELECTED))
act(get(role=R.LINK, name="Docs"))
until("a crumb goes back up", lambda: item("Sub"))
Atspi.EditableText.set_text_contents(get(id="filter"), "b.")
until("the filter", lambda: item("b.md") and not item("Sub"))
Atspi.EditableText.set_text_contents(get(id="filter"), "")
until("and without it", lambda: item("b.md") and item("Sub"))
act(get(id="view/sort"))
until("a menu", lambda: get(role=R.MENU) and get(role=R.CHECK_MENU_ITEM, name="Name"))
act(get(id="menu/sort/reversed"))
until("one of its rows", lambda: [n.get_name() for n, _ in walk(a) if rid(n).startswith("file/")][-1] == "Sub"
      or [n.get_name() for n, _ in walk(a) if rid(n).startswith("file/")][0] != "Sub"
      or [n.get_name() for n, _ in walk(a) if rid(n).startswith("file/")][1] == "renamed.txt")
unnamed = [line(n) for n, _ in walk(a) if n.get_n_actions() and not n.get_name()]
print(("PASS" if not unnamed else "FAIL") + " everything that can be pressed has a name", *unnamed)
