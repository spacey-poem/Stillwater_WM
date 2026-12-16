#!/usr/bin/env python3
"""settingsd's timezone service (svc/timezone.cpp) end to end, away from the machine's own clock:
private system and session buses, a timedate1 and a notification server of its own, a local
stand-in for the GeoIP services.

    python3 tools/settingsd/tests/timezone.py build/tools/settingsd/stillwater-settingsd
"""
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from gi.repository import Gio, GLib

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/tools/settingsd/stillwater-settingsd")
failures = []

TD_XML = """<node><interface name='org.freedesktop.timedate1'>
<method name='SetTimezone'><arg type='s' direction='in'/><arg type='b' direction='in'/></method>
<property name='Timezone' type='s' access='read'/></interface></node>"""
N_XML = """<node><interface name='org.freedesktop.Notifications'>
<method name='Notify'><arg type='s' direction='in'/><arg type='u' direction='in'/><arg type='s' direction='in'/>
<arg type='s' direction='in'/><arg type='s' direction='in'/><arg type='as' direction='in'/>
<arg type='a{sv}' direction='in'/><arg type='i' direction='in'/><arg type='u' direction='out'/></method>
<method name='CloseNotification'><arg type='u' direction='in'/></method>
<signal name='ActionInvoked'><arg type='u'/><arg type='s'/></signal>
<signal name='NotificationClosed'><arg type='u'/><arg type='u'/></signal></interface></node>"""


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        failures.append(what)


def bus(home):
    # Its own HOME: what it activates (dconf's service) must not write to the real account's.
    env = dict(os.environ, HOME=home, XDG_CONFIG_HOME=home + "/cfg", XDG_RUNTIME_DIR=home + "/r")
    p = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address"], stdout=subprocess.PIPE,
                         stderr=subprocess.DEVNULL, env=env, text=True)
    return p, p.stdout.readline().strip()


class Geo(http.server.BaseHTTPRequestHandler):
    hits = 0

    def do_GET(self):
        Geo.hits += 1
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b'{"country_code": "IN", "time_zone": "Asia/Kolkata"}')

    def log_message(self, *a):
        pass


class Rig:
    """One run of the daemon. zone: what timedated says; silent: it sets without a password."""

    def __init__(self, zone, silent=False, geo=True, home=None):
        self.zone, self.silent, self.calls, self.cards = zone, silent, [], []
        self.tmp = home or tempfile.mkdtemp(prefix="tztest-", dir="/tmp")
        run, bindir = os.path.join(self.tmp, "r"), os.path.join(self.tmp, "bin")
        os.makedirs(run, mode=0o700, exist_ok=True)
        os.makedirs(bindir, exist_ok=True)
        self.sysd, sys_addr = bus(self.tmp)
        self.sesd, ses_addr = bus(self.tmp)
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        self.sys = Gio.DBusConnection.new_for_address_sync(sys_addr, flags, None, None)
        self.ses = Gio.DBusConnection.new_for_address_sync(ses_addr, flags, None, None)
        self.sys.register_object("/org/freedesktop/timedate1", Gio.DBusNodeInfo.new_for_xml(TD_XML).interfaces[0],
                                 self.on_td, lambda *a: GLib.Variant("s", self.zone), None)
        self.ses.register_object("/org/freedesktop/Notifications", Gio.DBusNodeInfo.new_for_xml(N_XML).interfaces[0],
                                 self.on_n, None, None)
        for c, n in ((self.sys, "org.freedesktop.timedate1"), (self.ses, "org.freedesktop.Notifications")):
            c.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                        GLib.Variant("(su)", (n, 0)), None, 0, -1, None)
        self.opened = os.path.join(self.tmp, "opened")
        with open(os.path.join(bindir, "stillwater-settings"), "w") as f:
            f.write('#!/bin/sh\necho "$@" >>"%s"\n' % self.opened)
        os.chmod(os.path.join(bindir, "stillwater-settings"), 0o755)
        url = "http://127.0.0.1:%d/" % server.server_port if geo else "http://127.0.0.1:1/"
        env = dict(os.environ, HOME=self.tmp, XDG_CONFIG_HOME=self.tmp + "/cfg", XDG_DATA_HOME=self.tmp + "/data",
                   XDG_STATE_HOME=self.tmp + "/state", XDG_CACHE_HOME=self.tmp + "/cache", XDG_RUNTIME_DIR=run,
                   DBUS_SYSTEM_BUS_ADDRESS=sys_addr, DBUS_SESSION_BUS_ADDRESS=ses_addr, PATH=bindir + ":" + os.environ["PATH"],
                   STILLWATER_TZ_URLS=url, STILLWATER_TZ_DELAY_MS="200", STILLWATER_TZ_RETRY_MS="50",
                   MYSHELL_WM_SOCKET=run + "/none", STILLWATER_NETMON_SOCKET=run + "/none2",
                   MYSHELL_SCAPHANDRE_URL="http://127.0.0.1:1/x")
        self.d = subprocess.Popen([BIN, "--no-login-sound"], env=env, stderr=subprocess.DEVNULL)

    def on_td(self, conn, sender, path, iface, method, args, inv):
        zone, interactive = args.unpack()
        self.calls.append((zone, interactive))
        if interactive or self.silent:
            self.zone = zone
            inv.return_value(None)
        else:
            inv.return_dbus_error("org.freedesktop.DBus.Error.InteractiveAuthorizationRequired", "Interactive authentication required.")

    def on_n(self, conn, sender, path, iface, method, args, inv):
        if method == "Notify":
            a = args.unpack()
            if a[0] == "Date & Time":
                self.cards.append({"summary": a[3], "actions": a[5][::2]})
            inv.return_value(GLib.Variant("(u)", (40 + len(self.cards),)))
        else:
            inv.return_value(None)

    def emit(self, signal, sig, *args):
        self.ses.emit_signal(None, "/org/freedesktop/Notifications", "org.freedesktop.Notifications", signal, GLib.Variant(sig, args))

    def spin(self, secs, until=lambda: False):
        end = time.time() + secs
        while time.time() < end and not until():
            GLib.MainContext.default().iteration(False)
            time.sleep(0.01)

    def marked(self):
        return os.path.exists(self.tmp + "/state/stillwater/timezone-asked")

    def pages(self):
        return open(self.opened).read() if os.path.exists(self.opened) else ""

    def end(self, keep=False):
        self.d.terminate()
        check(self.d.wait(10) == 0, "  the daemon left cleanly")
        for c in (self.sys, self.ses):
            c.set_exit_on_close(False)
            c.close_sync(None)
        self.sysd.terminate(), self.sesd.terminate()
        if not keep:
            shutil.rmtree(self.tmp, ignore_errors=True)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Geo)
threading.Thread(target=server.serve_forever, daemon=True).start()

r = Rig("Europe/Paris")
r.spin(2)
check(not r.cards and not r.calls and Geo.hits == 0, "a zone already set: kept, no card, no lookup")
r.end()

r = Rig("Etc/UTC", silent=True)
r.spin(5, lambda: r.cards)
check(r.zone == "Asia/Kolkata" and r.calls == [("Asia/Kolkata", False)], "unset, no password needed: set by itself: %s" % r.calls)
check(r.cards and r.cards[0]["actions"] == ["choose"] and "Kolkata" in r.cards[0]["summary"], "  a card says so, with Change")
r.end()

r = Rig("UTC")
r.spin(5, lambda: r.cards)
check(r.cards and r.cards[0]["actions"] == ["set", "choose"] and r.zone == "UTC", "unset, a password needed: a card asks: %s" % r.cards)
r.spin(0.3)
r.emit("ActionInvoked", "(us)", 41, "set")
r.spin(3, lambda: r.zone != "UTC")
r.spin(0.3)
check(r.calls[-1] == ("Asia/Kolkata", True) and r.zone == "Asia/Kolkata", "  Set asks polkit and sets it")
check(len(r.cards) == 1 and r.marked(), "  no second card")
r.end()

r = Rig("UTC")
r.spin(5, lambda: r.cards)
r.spin(0.3)
r.emit("NotificationClosed", "(uu)", 41, 2)
r.spin(0.5)
check(r.marked() and r.zone == "UTC", "dismissed: remembered, UTC kept")
r.end(keep=True)
hits = Geo.hits
r = Rig("UTC", home=r.tmp)
r.spin(2)
check(not r.cards and Geo.hits == hits, "  the next login doesn't ask or look up again")
r.end()

r = Rig("", geo=False)
r.spin(8, lambda: r.cards)
check(r.cards and r.cards[0]["actions"] == ["choose"], "no internet: the card only offers to choose: %s" % r.cards)
r.spin(0.3)
r.emit("ActionInvoked", "(us)", 41, "choose")
r.spin(2, lambda: r.pages())
check("--page time --section timezone" in r.pages(), "  Choose opens Settings on the time zone")
r.end()

print("%d failure(s)" % len(failures) if failures else "all passed")
sys.exit(1 if failures else 0)
