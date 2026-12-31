"""A stand-in for iio-sensor-proxy on the system bus of auto_rotate.sh: SIDE says which side is up, CLAIMED gets 1 or 0."""
import os
import sys

from gi.repository import Gio, GLib

side, claimed = sys.argv[1:3]
NAME, PATH = "net.hadess.SensorProxy", "/net/hadess/SensorProxy"
XML = f"""<node><interface name="{NAME}"><method name="ClaimAccelerometer"/><method name="ReleaseAccelerometer"/>
<property name="HasAccelerometer" type="b" access="read"/><property name="AccelerometerOrientation" type="s" access="read"/></interface></node>"""
bus = Gio.DBusConnection.new_for_address_sync(os.environ["DBUS_SYSTEM_BUS_ADDRESS"], Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)


def call(conn, sender, path, iface, method, args, invocation):
    open(claimed, "w").write("1" if method.startswith("Claim") else "0")
    invocation.return_value(None)


def get(conn, sender, path, iface, name):
    if name == "HasAccelerometer":
        return GLib.Variant("b", True)
    return GLib.Variant("s", open(side).read().strip() if os.path.exists(side) else "normal")


bus.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(XML).interfaces[0], call, get, None)
Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.NONE, None, None)
GLib.MainLoop().run()
