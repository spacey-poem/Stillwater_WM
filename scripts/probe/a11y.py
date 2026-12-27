"""An app's windows as AT-SPI clients see them (python3-gi's Atspi, what Orca uses), for a11y_apps.sh.
By hand, in a session: python3 scripts/probe/a11y.py Settings   prints that app's tree."""
import sys
import warnings
import time

import gi
warnings.filterwarnings("ignore", category=DeprecationWarning)
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi  # noqa: E402

R, S = Atspi.Role, Atspi.StateType
KEEP = [S.CHECKED, S.SELECTED, S.EXPANDED, S.FOCUSED, S.SHOWING, S.SENSITIVE, S.MODAL]


def app(name, wait=20.0):
    end = time.time() + wait
    while time.time() < end:
        desk = Atspi.get_desktop(0)
        for i in range(desk.get_child_count()):
            a = desk.get_child_at_index(i)
            if a and a.get_name() == name and a.get_child_count():
                return a
        time.sleep(0.2)
    raise SystemExit(f"FAIL {name} is on the accessibility bus")


def walk(node, depth=0):
    yield node, depth
    for i in range(node.get_child_count()):
        k = node.get_child_at_index(i)
        if k:
            yield from walk(k, depth + 1)


def rid(n):
    return (n.get_attributes() or {}).get("id", "")


def on(n, state):
    return n.get_state_set().contains(state)


def find(root, role=None, name=None, id=None):
    for n, _ in walk(root):
        if role is not None and n.get_role() != role:
            continue
        if name is not None and n.get_name() != name:
            continue
        if id is not None and rid(n) != id:
            continue
        return n
    return None


def until(what, test, wait=6.0):
    """PASS once test() is true; the last value it had."""
    end = time.time() + wait
    got = last = None
    while time.time() < end:
        Atspi.get_desktop(0).clear_cache()
        try:
            got, last = test(), None
        except Exception as e:  # the tree moves on under a walk
            got, last = None, e
        if got:
            print(f"PASS {what}", flush=True)
            return got
        time.sleep(0.15)
    print(f"FAIL {what}", last or "", flush=True)
    return got


def line(n, depth=0):
    ext = n.get_component_iface().get_extents(Atspi.CoordType.WINDOW) if n.get_component_iface() else None
    s = "  " * depth + f"{n.get_role_name()} '{n.get_name()}'"
    if n.get_description():
        s += f" ({n.get_description()})"
    v = n.get_value_iface()
    if v and n.get_role() in (R.SLIDER, R.SCROLL_BAR, R.PROGRESS_BAR):
        s += f" {v.get_current_value():g} of {v.get_minimum_value():g}..{v.get_maximum_value():g}"
    if n.get_role() in (R.ENTRY, R.PASSWORD_TEXT):
        s += f" text='{Atspi.Text.get_text(n, 0, -1)}'"
    have = [st.value_nick for st in KEEP if on(n, st)]
    s += " [" + " ".join(x for x in have if x not in ("showing", "sensitive")) + "]"
    if "showing" not in have:
        s += " HIDDEN"
    if "sensitive" not in have:
        s += " off"
    if n.get_n_actions():
        s += " do:" + ",".join(Atspi.Action.get_action_name(n, i) for i in range(n.get_n_actions()))
    if ext:
        s += f" @{ext.x},{ext.y} {ext.width}x{ext.height}"
    return s + f"  #{rid(n)}"


def dump(root):
    return "\n".join(line(n, d) for n, d in walk(root))


if __name__ == "__main__":
    print(dump(app(sys.argv[1], 3)))
