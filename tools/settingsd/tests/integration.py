#!/usr/bin/env python3
"""myshell-settingsd end to end, isolated from the session it runs in.

Runs the daemon under its own XDG folders against a fake myshell-wm.sock
(answers GET_WINDOWS, sends EVENT:PING, records every line) and a fake
stillwater-netmon socket (one process moving 300 KiB/s), on a private D-Bus
session bus. Checks: the supervisor handshake (HELLO component, PONG), the
window list feeding the net owner lookup, org.freedesktop.ScreenSaver
Inhibit/UnInhibit/caller-exit -> SCREENSAVER_INHIBIT 1/0, the transfer hold
file after 20 s of transfer, the hold's setting toggled through the store,
and netusage.json written on exit.

    dbus-run-session -- python3 tools/settingsd/tests/integration.py build/settingsd/myshell-settingsd

Takes about 45 s (the hold needs 20 s of steady transfer).
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/settingsd/myshell-settingsd")
failures = []


def check(cond, what):
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        failures.append(what)


class FakeWm(threading.Thread):
    def __init__(self, path, window_pid):
        super().__init__(daemon=True)
        self.lines, self.path, self.pid, self.dark = [], path, window_pid, 0
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(path)
        self.srv.listen(4)

    def push(self, line):  # an event of the compositor's own (a change by hand)
        self.conn.sendall((line + "\n").encode())

    def run(self):
        conn, _ = self.srv.accept()
        self.conn = conn
        conn.settimeout(0.2)
        buf, last_ping = b"", 0
        while True:
            if time.time() - last_ping > 1:
                conn.sendall(b"EVENT:PING 7\n")
                last_ping = time.time()
            try:
                data = conn.recv(4096)
                if not data:
                    return
                buf += data
            except socket.timeout:
                continue
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                line = line.decode()
                self.lines.append(line)
                if line == "GET_DARK":
                    conn.sendall(("EVENT:DARK %d\n" % self.dark).encode())
                elif line.startswith("SET_DARK "):
                    self.dark = int(line.split()[1])
                    conn.sendall(("EVENT:DARK %d\n" % self.dark).encode())
                if line == "GET_WINDOWS":
                    w = {"workspaces": [{"windows": [{"id": 1, "app_id": "org.example.Downloader", "pid": self.pid}]}]}
                    conn.sendall((json.dumps(w) + "\n").encode())


class FakeNetmon(threading.Thread):
    def __init__(self, path, pid):
        super().__init__(daemon=True)
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(path)
        self.srv.listen(4)
        self.pid = pid

    def run(self):
        conn, _ = self.srv.accept()
        try:
            while True:
                conn.sendall(json.dumps({"pid": self.pid, "rx": 300 * 1024, "tx": 1024, "comm": "downloader"}).encode() + b"\n")
                conn.sendall(b'{"pid":4242,"rx":203000,"tx":15,"comm":"stillwater-netd"}\n{"tick":1000}\n')
                time.sleep(1)
        except OSError:
            pass


class FakeBroker(threading.Thread):
    """The network broker's side: process 4242 is its; what it moved was a plugin's."""
    def __init__(self, path):
        super().__init__(daemon=True)
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(path)
        self.srv.listen(4)

    def run(self):
        while True:
            conn, _ = self.srv.accept()
            if conn.recv(99) != b"WATCH\n":
                conn.close()
                continue
            try:
                conn.sendall(b'{"pid":4242}\n')
                for _ in range(8):  # then it goes, as in a restart
                    conn.sendall(b'{"moved":{"app:dev.example.feed":[10,200000],"maps.tiles":[5,3000]}}\n')
                    time.sleep(1)
            except OSError:
                pass
            conn.close()


def ctl(*args):
    r = subprocess.run([BIN, "ctl", *args], capture_output=True, text=True, timeout=10)
    return r.stdout.strip()


def state(service):
    out = ctl("STATE", service)
    return json.loads(out.split(" ", 2)[2]) if out.startswith("STATE ") else {}


def restart_case(tmp, env, app):
    """A session that starts with timers in the file: a running dark-mode timer the
    compositor no longer shows (it came back dark), and a schedule whose window opened
    while nothing ran. Both are in place right away, not after the startup grace; a
    change by hand afterwards ends the timer instead of being undone later."""
    lt = time.localtime()
    now_min = lt.tm_hour * 60 + lt.tm_min
    if not 2 <= now_min <= 1430:
        return ""
    sconf = os.path.join(tmp, "cfg/MyShell/SettingsTimers.conf")
    tconf = os.path.join(tmp, "cfg/MyShell/TelemetryService.conf")
    now_ms = int(time.time() * 1000)
    with open(sconf, "w") as f:
        f.write("[Schedules]\n1\\days=127\n1\\durationMin=5\n1\\enabled=true\n1\\id=s1\n1\\key=notificationSounds\n"
                "1\\lastRunDay=0\n1\\skipDay=0\n1\\startMin=%d\n1\\value=0\nsize=1\n\n"
                "[Timers]\n1\\endMs=%d\n1\\id=t1\n1\\key=darkMode\n1\\restore=1\n1\\scheduleId=\n"
                "1\\startMs=%d\n1\\value=0\nsize=1\n" % (now_min - 1, now_ms + 3600000, now_ms - 60000))
    renv = dict(env, MYSHELL_WM_SOCKET=os.path.join(env["XDG_RUNTIME_DIR"], "wm2.sock"))
    wm = FakeWm(renv["MYSHELL_WM_SOCKET"], app.pid)
    wm.dark = 1  # the compositor came back dark
    wm.start()
    d = subprocess.Popen([BIN, "--no-login-sound"], env=renv, stderr=subprocess.PIPE, text=True)
    try:
        time.sleep(1.2)  # well inside the 3 s startup grace
        check(wm.dark == 0 and "SET_DARK 0" in wm.lines, "restart: the running timer's Light is back at once")
        check("notifications=false" in open(tconf).read(), "restart: the open schedule window ran at once")
        st = state("timers")
        keys = sorted(t["key"] for t in st.get("timers", []))
        check(keys == ["darkMode", "notificationSounds"], "restart: both timers running: %s" % keys)
        sets_before = wm.lines.count("SET_DARK 0")
        wm.push("EVENT:DARK 1")  # dark by hand while the Light timer runs
        wm.dark = 1
        time.sleep(0.5)
        st = state("timers")
        check(all(t["key"] != "darkMode" for t in st.get("timers", [])), "restart: a change by hand ends the timer")
        time.sleep(3)  # past the grace: nothing puts Light back
        check(wm.dark == 1 and wm.lines.count("SET_DARK 0") == sets_before, "restart: the hand's Dark stays")
    finally:
        d.terminate()
        _, err = d.communicate(timeout=10)
    return err


def main():
    if not os.environ.get("DBUS_SESSION_BUS_ADDRESS"):
        sys.exit("run under dbus-run-session")
    tmp = tempfile.mkdtemp(prefix="sdtest-", dir="/tmp")
    run = os.path.join(tmp, "r")
    os.makedirs(run, mode=0o700)
    os.makedirs(os.path.join(tmp, "cfg/MyShell"))
    with open(os.path.join(tmp, "cfg/MyShell/TelemetryService.conf"), "w") as f:
        f.write("[transferHold]\nenabled=true\n")
    os.makedirs(os.path.join(tmp, "cfg/myshell"))
    power_conf = os.path.join(tmp, "cfg/myshell/power.conf")
    with open(power_conf, "w") as f:
        f.write("# test\nMYSHELL_KBD_DIM_TIMEOUT=60\nMYSHELL_DIM_TIMEOUT=120\nMYSHELL_LOCK_TIMEOUT=300\n"
                "MYSHELL_DPMS_TIMEOUT=330\nMYSHELL_SUSPEND_TIMEOUT=360\n")
    # app_theme.json as the Settings app writes it: both schemes, the active one.
    theme_json = os.path.join(tmp, "cfg/myshell/app_theme.json")
    with open(theme_json, "w") as f:
        json.dump({"version": 1, "isDarkMode": False, "font": "Sans",
                   "scheme": {"primary": "#111111", "surface": "#FFFFFF"},
                   "schemes": {"light": {"primary": "#111111", "surface": "#FFFFFF"},
                               "dark": {"primary": "#EEEEEE", "surface": "#000000"}}}, f)
    # A process that stands for the app with the window (its own pid tree).
    app = subprocess.Popen(["sleep", "120"])
    env = dict(os.environ, XDG_CONFIG_HOME=os.path.join(tmp, "cfg"), XDG_DATA_HOME=os.path.join(tmp, "data"),
               XDG_RUNTIME_DIR=run, MYSHELL_WM_SOCKET=os.path.join(run, "wm.sock"),
               STILLWATER_NETMON_SOCKET=os.path.join(run, "netmon.sock"), MYSHELL_SCAPHANDRE_URL="http://127.0.0.1:1/x",
               STILLWATER_NET_SOCKET=os.path.join(run, "net.sock"))
    FakeBroker(env["STILLWATER_NET_SOCKET"]).start()
    os.environ.update(env)
    wm = FakeWm(env["MYSHELL_WM_SOCKET"], app.pid)
    wm.start()
    net = FakeNetmon(env["STILLWATER_NETMON_SOCKET"], app.pid)
    net.start()
    d = subprocess.Popen([BIN, "--no-login-sound"], env=env, stderr=subprocess.PIPE, text=True)
    try:
        time.sleep(1.5)
        check(any(l.startswith("HELLO component ") for l in wm.lines), "HELLO component on myshell-wm.sock")
        time.sleep(1.5)
        check(any(l.startswith("PONG") for l in wm.lines), "PONG answers EVENT:PING")
        check(state("screensaver").get("owner") is True, "owns org.freedesktop.ScreenSaver")

        # Inhibit from a caller that stays, then UnInhibit.
        caller = subprocess.Popen(["python3", "-c", """
import gi, sys, time
from gi.repository import Gio, GLib
b = Gio.bus_get_sync(Gio.BusType.SESSION)
r = b.call_sync('org.freedesktop.ScreenSaver', '/org/freedesktop/ScreenSaver', 'org.freedesktop.ScreenSaver',
                'Inhibit', GLib.Variant('(ss)', ('test-player', 'video')), GLib.VariantType('(u)'), 0, -1)
print(r.unpack()[0], flush=True)
sys.stdin.readline()
b.call_sync('org.freedesktop.ScreenSaver', '/ScreenSaver', 'org.freedesktop.ScreenSaver', 'UnInhibit',
            GLib.Variant('(u)', (r.unpack()[0],)), None, 0, -1)
print('released', flush=True)
time.sleep(5)
"""], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        cookie = caller.stdout.readline().strip()
        time.sleep(0.5)
        check(cookie.isdigit(), "Inhibit returned cookie " + cookie)
        check("SCREENSAVER_INHIBIT 1" in wm.lines, "SCREENSAVER_INHIBIT 1 sent")
        check(os.path.exists(os.path.join(run, "myshell/screensaver-inhibitors")), "inhibitor state file kept")
        caller.stdin.write("\n")
        caller.stdin.flush()
        caller.stdout.readline()
        time.sleep(0.5)
        check(wm.lines[-1:] == ["SCREENSAVER_INHIBIT 0"] or "SCREENSAVER_INHIBIT 0" in wm.lines, "UnInhibit -> SCREENSAVER_INHIBIT 0")
        caller.kill()

        # A caller that dies holding a cookie loses it.
        dying = subprocess.Popen(["gdbus", "call", "--session", "-d", "org.freedesktop.ScreenSaver", "-o", "/ScreenSaver",
                                  "-m", "org.freedesktop.ScreenSaver.Inhibit", "gone", "x"], stdout=subprocess.PIPE, text=True)
        dying.wait(5)
        time.sleep(0.5)
        check(state("screensaver").get("inhibited") is False, "a caller leaving the bus releases its cookie")

        n = state("net")
        check(n.get("available") is True, "net connected to netmon")
        names = [a["name"] for a in n.get("now", [])]
        check("org.example.Downloader" in [a["appId"] for a in n.get("now", [])], "transfer charged to the window's app: %s" % names)

        by = {a["key"]: a["name"] for a in n.get("now", [])}
        check(by.get("plugin:dev.example.feed") == "dev.example.feed" and by.get("net:stillwater") == "Stillwater" and not any("netd" in k for k in by),
              "what went through the broker: under who asked for it: %s" % by)
        print("... waiting 21 s for the transfer hold")
        time.sleep(21)
        th = state("transferhold")
        check(th.get("holding") is True, "transfer hold engaged: %s" % th)
        hold = os.path.join(run, "myshell/suspend-hold")
        content = open(hold).read() if os.path.exists(hold) else ""
        check(content.split("\n")[0] == str(d.pid), "suspend-hold names the daemon's pid")
        check(ctl("SET", "telemetry", "transferHold/enabled", "false") == "OK", "SET transferHold/enabled false")
        time.sleep(0.5)
        check(not os.path.exists(hold), "hold dropped when disabled")
        check(state("transferhold").get("enabled") is False, "state follows the setting")

        # Settings timers.
        tconf = os.path.join(tmp, "cfg/MyShell/TelemetryService.conf")
        cat = {c["key"]: c for c in state("timers").get("catalog", [])}
        check(cat.get("darkMode", {}).get("current") == 0, "timers: dark mode read from the compositor")
        check(cat.get("stayAwake", {}).get("current") == 0 and cat.get("suspendTimeout", {}).get("current") == 360,
              "timers: power.conf values in the catalogue")
        out = ctl("DO", "timers", "start", "doNotDisturb", "1", "+2")
        check(out.startswith("OK {\"id\""), "timers: start do-not-disturb -> " + out)
        check("doNotDisturb=true" in open(tconf).read(), "timers: do-not-disturb on in TelemetryService.conf")
        ctl("DO", "timers", "start", "darkMode", "1", "+2")
        time.sleep(0.3)
        check("SET_DARK 1" in wm.lines and wm.dark == 1, "timers: SET_DARK 1 to the compositor")
        th = json.load(open(theme_json))
        check(th["isDarkMode"] is True and th["scheme"]["surface"] == "#000000" and th["frameFocusedColor"] == "#EEEEEE"
              and th["font"] == "Sans", "appearance: app_theme.json follows dark (the scheme from schemes.dark, the rest kept)")
        check("lastDarkMode=true" in open(tconf).read(), "appearance: the shell's cached flag follows")
        ctl("DO", "timers", "start", "stayAwake", "1", "+2")
        p = open(power_conf).read()
        check("MYSHELL_DIM_TIMEOUT=0" in p and "MYSHELL_SUSPEND_TIMEOUT=0" in p and "MYSHELL_KBD_DIM_TIMEOUT=60" in p and "# test" in p,
              "timers: stay awake zeroes the idle steps, keeps the rest")
        check(len(state("timers").get("timers", [])) == 3, "timers: three running")
        sconf = os.path.join(tmp, "cfg/MyShell/SettingsTimers.conf")
        check("restore=\"@Variant(" in open(sconf).read(), "timers: stay awake's snapshot saved as @Variant")
        time.sleep(3)
        check("doNotDisturb=false" in open(tconf).read(), "timers: do-not-disturb restored")
        check(wm.dark == 0 and wm.lines.count("SET_DARK 0") >= 1, "timers: dark mode restored")
        th = json.load(open(theme_json))
        check(th["isDarkMode"] is False and th["scheme"]["surface"] == "#FFFFFF", "appearance: app_theme.json back to light")
        p = open(power_conf).read()
        check("MYSHELL_DIM_TIMEOUT=120" in p and "MYSHELL_SUSPEND_TIMEOUT=360" in p, "timers: idle steps restored")
        check(state("timers").get("timers") == [], "timers: none left")
        # A schedule whose window is open now starts at once.
        lt = time.localtime()
        now_min = lt.tm_hour * 60 + lt.tm_min
        if 2 <= now_min <= 1430:
            out = ctl("DO", "timers", "schedule", "add", "notificationSounds", "0", "127", str(now_min - 1), "5")
            sid = json.loads(out[3:])["id"] if out.startswith("OK ") else ""
            st = state("timers")
            check(sid and len(st.get("schedules", [])) == 1 and st["timers"] and st["timers"][0]["scheduleId"] == sid,
                  "timers: an open schedule window runs at once")
            check("notifications=false" in open(tconf).read(), "timers: the schedule applied")
            check(ctl("DO", "timers", "schedule", "enable", sid, "off") == "OK" and "notifications=true" in open(tconf).read(),
                  "timers: pausing the schedule ends its run")
            check("[Schedules]\n1\\days=127" in open(sconf).read(), "timers: SettingsTimers.conf in QSettings' layout")
            ctl("DO", "timers", "schedule", "remove", sid)
        check(ctl("DO", "timers", "start", "nope", "1", "+5").startswith("ERR"), "timers: an unknown key is refused")
    finally:
        d.terminate()
        _, err = d.communicate(timeout=10)
        app.kill()
    usage = os.path.join(tmp, "data/MyShell/TelemetryService/netusage.json")
    data = json.load(open(usage)) if os.path.exists(usage) else {}
    day = next(iter(data.get("days", {}).values()), {})
    check(any(v.get("rx", 0) > 1e6 for v in day.values()), "netusage.json written on exit")
    check(day.get("plugin:dev.example.feed", {}).get("rx", 0) > 1.6e6, "netusage.json: the plugin's, the broker watched again after it went")
    check(not os.path.exists(os.path.join(run, "myshell-settings.sock")), "socket removed on exit")
    err += restart_case(tmp, env, app)
    if failures:
        print("--- daemon log\n" + err)
    shutil.rmtree(tmp, ignore_errors=True)
    print("%d failure(s)" % len(failures) if failures else "all passed")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
