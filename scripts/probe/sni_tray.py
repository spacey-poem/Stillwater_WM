#!/usr/bin/env python3
"""Test StatusNotifierItem + com.canonical.dbusmenu client for Stillwater_WM.

Registers a tray icon with org.kde.StatusNotifierWatcher on the session bus,
serves a 24x24 ARGB32 IconPixmap + IconName, and exposes a com.canonical.dbusmenu
context menu (including a toggle item, a submenu, and a Quit item).

Usage:
    ./scripts/probe/sni_tray.py [teal|white|black|clear [NeedsAttention]]

The word picks the icon: the teal disc, or one colour only, as many programs have
theirs (clear: nothing in it).
"""

import signal
import sys
import dbus
import dbus.service
import dbus.mainloop.glib
from gi.repository import GLib

WATCHER_BUS = "org.kde.StatusNotifierWatcher"
WATCHER_PATH = "/StatusNotifierWatcher"
WATCHER_IFACE = "org.kde.StatusNotifierWatcher"

SNI_PATH = "/StatusNotifierItem"
SNI_IFACE = "org.kde.StatusNotifierItem"

MENU_PATH = "/MenuBar"
MENU_IFACE = "com.canonical.dbusmenu"


LOOK = sys.argv[1] if len(sys.argv) > 1 else "teal"
OUTER = {"white": b"\xff\xff\xff\xff", "black": b"\xff\x10\x10\x10", "clear": b"\x00\x00\x00\x00"}.get(LOOK, b"\xff\x26\xa6\x9a")
INNER = b"\xff\xff\xff\xff" if LOOK == "teal" else b"\x00\x00\x00\x00"


def make_pixmap(size=24):
    """Build a 24x24 ARGB32 (big-endian) rounded-square badge pixmap."""
    buf = bytearray(size * size * 4)
    cx = (size - 1) / 2.0
    r_outer = size / 2.0 - 1.0
    r_inner = size / 4.0
    for y in range(size):
        for x in range(size):
            dx, dy = x - cx, y - cx
            dist2 = dx * dx + dy * dy
            idx = (y * size + x) * 4
            if dist2 <= r_inner * r_inner:
                buf[idx : idx + 4] = INNER
            elif dist2 <= r_outer * r_outer:
                buf[idx : idx + 4] = OUTER
            else:
                buf[idx : idx + 4] = b"\x00\x00\x00\x00"
    return dbus.Struct(
        (dbus.Int32(size), dbus.Int32(size), dbus.Array(buf, signature="y")),
        signature="iiay",
    )


class TrayMenu(dbus.service.Object):
    def __init__(self, bus, loop, sni):
        super().__init__(bus, MENU_PATH)
        self.loop = loop
        self.sni = sni
        self.revision = 1
        self.checked = True

    def _props(self, item_id):
        if item_id == 0:
            return dbus.Dictionary({"children-display": "submenu"}, signature="sv")
        if item_id == 1:
            return dbus.Dictionary(
                {
                    "label": f"Status: {self.sni.status}",
                    "enabled": True,
                    "visible": True,
                },
                signature="sv",
            )
        if item_id == 2:
            return dbus.Dictionary(
                {
                    "label": "Toggle Attention",
                    "toggle-type": "checkmark",
                    "toggle-state": dbus.Int32(1 if self.checked else 0),
                    "enabled": True,
                    "visible": True,
                },
                signature="sv",
            )
        if item_id == 3:
            return dbus.Dictionary(
                {
                    "label": "Submenu",
                    "children-display": "submenu",
                    "enabled": True,
                    "visible": True,
                },
                signature="sv",
            )
        if item_id == 31:
            return dbus.Dictionary({"label": "Subitem Alpha", "enabled": True, "visible": True}, signature="sv")
        if item_id == 32:
            return dbus.Dictionary({"label": "Subitem Beta", "enabled": True, "visible": True}, signature="sv")
        if item_id == 4:
            return dbus.Dictionary({"type": "separator", "visible": True}, signature="sv")
        if item_id == 5:
            return dbus.Dictionary({"label": "Quit Test Tray", "enabled": True, "visible": True}, signature="sv")
        return dbus.Dictionary({}, signature="sv")

    def _node(self, item_id, children):
        return dbus.Struct(
            (
                dbus.Int32(item_id),
                self._props(item_id),
                dbus.Array(children, signature="v"),
            ),
            signature="ia{sv}av",
        )

    @dbus.service.method(MENU_IFACE, in_signature="iias", out_signature="u(ia{sv}av)")
    def GetLayout(self, parent_id, recursion_depth, property_names):
        print(f"[dbusmenu] GetLayout(parent={parent_id}, depth={recursion_depth})")
        if parent_id == 3:
            tree = self._node(3, [self._node(31, []), self._node(32, [])])
        else:
            sub = self._node(3, [self._node(31, []), self._node(32, [])])
            tree = self._node(
                0,
                [
                    self._node(1, []),
                    self._node(2, []),
                    sub,
                    self._node(4, []),
                    self._node(5, []),
                ],
            )
        return dbus.UInt32(self.revision), tree

    @dbus.service.method(MENU_IFACE, in_signature="isvu", out_signature="")
    def Event(self, item_id, event_type, data, timestamp):
        print(f"[dbusmenu] Event(id={item_id}, type={event_type})")
        if event_type == "clicked":
            if item_id == 2:
                self.checked = not self.checked
                self.sni.set_status("NeedsAttention" if not self.checked else "Active")
                self.revision += 1
                self.LayoutUpdated(dbus.UInt32(self.revision), dbus.Int32(0))
            elif item_id == 5:
                print("[dbusmenu] Quit requested, exiting.")
                self.loop.quit()

    @dbus.service.method(MENU_IFACE, in_signature="i", out_signature="b")
    def AboutToShow(self, item_id):
        print(f"[dbusmenu] AboutToShow(id={item_id})")
        return False

    @dbus.service.signal(MENU_IFACE, signature="ui")
    def LayoutUpdated(self, revision, parent):
        pass


class TestSni(dbus.service.Object):
    def __init__(self, bus, loop):
        super().__init__(bus, SNI_PATH)
        self.loop = loop
        self.status = sys.argv[2] if len(sys.argv) > 2 else "Active"
        self.pixmap = make_pixmap(24)

    def set_status(self, status):
        self.status = status
        print(f"[sni] Status -> {status}")
        self.NewStatus(status)

    @dbus.service.method(dbus.PROPERTIES_IFACE, in_signature="s", out_signature="a{sv}")
    def GetAll(self, interface):
        if interface != SNI_IFACE:
            return {}
        return {
            "Category": "ApplicationStatus",
            "Id": "stillwater-test-tray" + ("" if LOOK == "teal" else "-" + LOOK),
            "Title": "Stillwater Test Tray" + ("" if LOOK == "teal" else " " + LOOK),
            "Status": self.status,
            "IconName": "network-wireless",
            "IconPixmap": dbus.Array([self.pixmap], signature="(iiay)"),
            "AttentionIconName": "dialog-warning",
            "AttentionIconPixmap": dbus.Array([self.pixmap], signature="(iiay)"),
            "IconThemePath": "",
            "Menu": dbus.ObjectPath(MENU_PATH),
            "ItemIsMenu": dbus.Boolean(False),
            "ToolTip": dbus.Struct(
                ("network-wireless", dbus.Array([], signature="(iiay)"), "Test Tray", "Left-click: Activate, Right-click: Menu"),
                signature="sa(iiay)ss",
            ),
        }

    @dbus.service.method(dbus.PROPERTIES_IFACE, in_signature="ss", out_signature="v")
    def Get(self, interface, prop):
        return self.GetAll(interface).get(prop, "")

    @dbus.service.method(SNI_IFACE, in_signature="ii", out_signature="")
    def Activate(self, x, y):
        print(f"[sni] Activate({x}, {y})")

    @dbus.service.method(SNI_IFACE, in_signature="ii", out_signature="")
    def SecondaryActivate(self, x, y):
        print(f"[sni] SecondaryActivate({x}, {y})")

    @dbus.service.method(SNI_IFACE, in_signature="ii", out_signature="")
    def ContextMenu(self, x, y):
        print(f"[sni] ContextMenu({x}, {y})")

    @dbus.service.method(SNI_IFACE, in_signature="is", out_signature="")
    def Scroll(self, delta, orientation):
        print(f"[sni] Scroll(delta={delta}, orientation={orientation})")

    @dbus.service.signal(SNI_IFACE, signature="s")
    def NewStatus(self, status):
        pass


def main():
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    loop = GLib.MainLoop()

    sni = TestSni(bus, loop)
    _menu = TrayMenu(bus, loop, sni)

    try:
        watcher = bus.get_object(WATCHER_BUS, WATCHER_PATH)
        iface = dbus.Interface(watcher, WATCHER_IFACE)
        iface.RegisterStatusNotifierItem(SNI_PATH)
        print(f"[sni] Registered {SNI_PATH} as {bus.get_unique_name()} with {WATCHER_BUS}")
    except dbus.DBusException as e:
        print(f"[sni] Failed to register with {WATCHER_BUS}: {e}", file=sys.stderr)
        sys.exit(1)

    signal.signal(signal.SIGINT, lambda *_: loop.quit())
    signal.signal(signal.SIGTERM, lambda *_: loop.quit())
    loop.run()


if __name__ == "__main__":
    main()
