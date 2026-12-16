#!/usr/bin/env python3
# A com.canonical.dbusmenu server at /MenuBar/1 for headless tests of the plugin's menu reader
# (services/dbusmenu.cpp): prints its bus name first (for window_probe's PROBE_MENU_SERVICE), then
# every AboutToShow and clicked Event it gets.
#   menu_server.py SECONDS
#
#   File  New (Ctrl+N), Open…, -, Disabled (hidden from the palette), Quit (Ctrl+Q)
#   Edit  Copy, Paste, Word wrap (checkmark, on), Find ▸ (empty until AboutToShow: Find next)
import sys
from gi.repository import Gio, GLib

XML = """<node><interface name="com.canonical.dbusmenu">
<method name="GetLayout"><arg type="i" direction="in"/><arg type="i" direction="in"/><arg type="as" direction="in"/>
<arg type="u" direction="out"/><arg type="(ia{sv}av)" direction="out"/></method>
<method name="Event"><arg type="i" direction="in"/><arg type="s" direction="in"/><arg type="v" direction="in"/><arg type="u" direction="in"/></method>
<method name="AboutToShow"><arg type="i" direction="in"/><arg type="b" direction="out"/></method>
<method name="GetGroupProperties"><arg type="ai" direction="in"/><arg type="as" direction="in"/><arg type="a(ia{sv})" direction="out"/></method>
<signal name="LayoutUpdated"><arg type="u"/><arg type="i"/></signal>
</interface></node>"""

state = {"rev": 1, "find": False}

def item(i, label, kids=None, **props):
    p = {"label": GLib.Variant("s", label)}
    if kids is not None: p["children-display"] = GLib.Variant("s", "submenu")
    for k, v in props.items(): p[k.replace("_", "-")] = v
    return (i, p, kids or [])

def tree():
    find = [item(31, "Find next", shortcut=GLib.Variant("aas", [["Control", "G"]]))] if state["find"] else []
    return item(0, "", [
        item(1, "_File", [item(11, "New", shortcut=GLib.Variant("aas", [["Control", "N"]])), item(12, "Open…"),
                          item(13, "", type=GLib.Variant("s", "separator")),
                          item(14, "Disabled", enabled=GLib.Variant("b", False)),
                          item(15, "Quit", shortcut=GLib.Variant("aas", [["Control", "Q"]]))]),
        item(2, "_Edit", [item(21, "Copy"), item(22, "Paste"),
                          item(23, "Word wrap", toggle_type=GLib.Variant("s", "checkmark"), toggle_state=GLib.Variant("i", 1)),
                          item(3, "Find", find)]),
    ])

def wrap(node):
    i, p, kids = node
    return GLib.Variant("(ia{sv}av)", (i, p, [wrap(k) for k in kids]))

def call(conn, sender, path, iface, method, params, inv):
    if method == "GetLayout":
        inv.return_value(GLib.Variant.new_tuple(GLib.Variant("u", state["rev"]), wrap(tree())))
    elif method == "Event":
        i, ev, _, _ = params.unpack()
        print("event", ev, i, flush=True)
        inv.return_value(None)
    elif method == "AboutToShow":
        (i,) = params.unpack()
        print("abouttoshow", i, flush=True)
        changed = i == 3 and not state["find"]
        if changed:
            state["find"] = True
            state["rev"] += 1
            conn.emit_signal(None, "/MenuBar/1", "com.canonical.dbusmenu", "LayoutUpdated", GLib.Variant("(ui)", (state["rev"], 3)))
        inv.return_value(GLib.Variant("(b)", (changed,)))
    else:
        inv.return_value(GLib.Variant("(a(ia{sv}))", ([],)))

bus = Gio.bus_get_sync(Gio.BusType.SESSION)
bus.register_object("/MenuBar/1", Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], call)
print(bus.get_unique_name(), flush=True)
loop = GLib.MainLoop()
GLib.timeout_add(int(float(sys.argv[1] if len(sys.argv) > 1 else 30) * 1000), loop.quit)
loop.run()
