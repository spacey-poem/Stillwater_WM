#!/usr/bin/env python3
"""settingsd's window buttons (svc/window_buttons.cpp): ours, GNOME's and KDE's setting kept in step, on a private bus with a
dconf and a home folder of its own.

    python3 tools/settingsd/tests/window_buttons.py [build/tools/settingsd/stillwater-settingsd]
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/tools/settingsd/stillwater-settingsd")
SCHEMA = ["org.gnome.desktop.wm.preferences", "button-layout"]
failures = []


def is_(what, got, want, wait=4):
    end = time.time() + wait
    while (v := got()) != want and time.time() < end:
        time.sleep(0.05)
    print(("ok   " if v == want else "FAIL ") + what + ("" if v == want else ": %r, not %r" % (v, want)))
    if v != want:
        failures.append(what)


class Rig:
    def __init__(self):
        self.home = tempfile.mkdtemp(prefix="wbtest-", dir="/tmp")
        self.cfg = self.home + "/cfg"
        os.makedirs(self.cfg + "/MyShell")
        os.makedirs(self.home + "/r", mode=0o700)
        self.env = dict(os.environ, HOME=self.home, XDG_CONFIG_HOME=self.cfg, XDG_DATA_HOME=self.home + "/data", XDG_STATE_HOME=self.home + "/state",
                        XDG_CACHE_HOME=self.home + "/cache", XDG_RUNTIME_DIR=self.home + "/r", GSETTINGS_BACKEND="dconf",
                        MYSHELL_WM_SOCKET="/nowhere", STILLWATER_NETMON_SOCKET="/nowhere", STILLWATER_TZ_URLS="http://127.0.0.1:1/",
                        MYSHELL_SCAPHANDRE_URL="http://127.0.0.1:1/x")
        self.bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address"], stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, env=self.env, text=True)
        addr = self.bus.stdout.readline().strip()
        self.env.update(DBUS_SESSION_BUS_ADDRESS=addr, DBUS_SYSTEM_BUS_ADDRESS=addr)
        self.d = None

    def start(self):
        self.d = subprocess.Popen([BIN, "--no-login-sound", "--no-wm"], env=self.env, stderr=subprocess.DEVNULL)
        for _ in range(100):
            if subprocess.run([BIN, "ctl", "PING"], env=self.env, capture_output=True).returncode == 0:
                break
            time.sleep(0.05)
        time.sleep(0.6)

    def stop(self):
        self.d.terminate()
        self.d.wait(10)

    def gnome(self, value=None):
        if value is None:
            return subprocess.run(["gsettings", "get", *SCHEMA], env=self.env, capture_output=True, text=True).stdout.strip().strip("'")
        subprocess.run(["gsettings", "set", *SCHEMA, value], env=self.env, check=True)

    def conf(self, path, key):
        try:
            for line in open(self.cfg + path):
                if line.startswith(key + "="):
                    return line.split("=", 1)[1].strip()
        except FileNotFoundError:
            pass
        return None

    def ours(self, value=None):
        if value is None:
            return self.conf("/MyShell/TelemetryService.conf", "layout")
        subprocess.run([BIN, "ctl", "SET", "telemetry", "WindowButtons/layout", '"%s"' % value], env=self.env, check=True, capture_output=True)

    def kde(self):
        return self.conf("/kwinrc", "ButtonsOnLeft"), self.conf("/kwinrc", "ButtonsOnRight")

    def kwinrc(self, text):
        with open(self.cfg + "/kwinrc.new", "w") as f:
            f.write(text)
        os.rename(self.cfg + "/kwinrc.new", self.cfg + "/kwinrc")

    def end(self):
        self.stop()
        self.bus.terminate()
        shutil.rmtree(self.home, ignore_errors=True)


r = Rig()
stock = r.gnome()
r.start()
is_("GNOME as shipped takes no buttons away", r.ours, None, 0)
is_("... and is left alone", r.gnome, stock, 0)
is_("no kwinrc is made", lambda: os.path.exists(r.cfg + "/kwinrc"), False, 0)
r.ours("close,minimize,maximize:")
is_("chosen here, GNOME follows", lambda: r.gnome().replace(",appmenu", ""), "close,minimize,maximize:")
is_("no KDE, no kwinrc", lambda: os.path.exists(r.cfg + "/kwinrc"), False, 0)
r.gnome("appmenu:minimize,maximize,close")
is_("changed in GNOME, ours follows", r.ours, '":minimize,maximize,close"')
r.gnome("appmenu:close")
is_("one taken away there on purpose", r.ours, '":close"')
time.sleep(0.6)  # ours has gone round: two changes at the same moment would be anybody's guess
r.kwinrc("[Compositing]\nBackend=OpenGL\n\n[org.kde.kdecoration2]\nButtonsOnLeft=XIA\nButtonsOnRight=HF\nlibrary=org.kde.breeze\n")
is_("changed in KDE, ours follows", r.ours, '"close,minimize,maximize:"')
is_("... and GNOME", r.gnome, "close,minimize,maximize,appmenu:")
r.ours(":minimize,maximize,close")
is_("back at the right, KDE too, its own buttons kept", r.kde, ("", "HFIAX"))
is_("the rest of kwinrc as it was", lambda: [r.conf("/kwinrc", k) for k in ("Backend", "library")], ["OpenGL", "org.kde.breeze"], 0)
time.sleep(1)
is_("nothing goes round and round", lambda: (r.ours(), r.gnome(), r.kde()), ('":minimize,maximize,close"', "appmenu:minimize,maximize,close", ("", "HFIAX")), 0)
r.stop()
r.gnome("close:")
r.start()
is_("changed while it wasn't running", r.ours, '"close:"')
r.end()

r = Rig()
r.gnome("close,minimize,maximize:")
r.start()
is_("the first time, somebody's own choice is taken over", r.ours, '"close,minimize,maximize:"')
r.end()

print("FAILED: %d" % len(failures) if failures else "all passed")
sys.exit(bool(failures))
