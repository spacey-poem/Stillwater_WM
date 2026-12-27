#!/usr/bin/env bash
# An app's stream in the system's video player (docs/network.md): the player is a process of its own, the way out is the
# app's proxy and a network broker of this probe's own. It plays; the broker's log names the app; a host the app doesn't list
# isn't reached; the next owner's stream doesn't go through the last one's proxy. PASS/FAIL lines.
#   scripts/probe/plugin_stream_proxy.sh [PLUGIN.so]
# Needs build/system, `cmake --build build --target app-outside-test`, ffmpeg, python3 with gi.
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" plugin-stream-proxy 40 true "$@"
python3 - "$here" "$core" <<'PY'
import functools, http.server, json, os, shutil, subprocess, sys, tempfile, threading, time
from gi.repository import Gio, GLib
root, core = sys.argv[1:]
sys.dont_write_bytecode = True; sys.path.insert(0, root + "/system/net/tests")
from rig import Rig, end
tmp = tempfile.mkdtemp(prefix="stream-")
subprocess.run(["ffmpeg", "-nostdin", "-loglevel", "error", "-f", "lavfi", "-i", "testsrc=size=320x180:rate=25:duration=30", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-g", "25",
                "-movflags", "+faststart", tmp + "/clip.mp4"], check=True)
class H(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass
srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(H, directory=tmp)); threading.Thread(target=srv.serve_forever, daemon=True).start()
port, b = srv.server_port, Rig(["other.lan=127.0.0.1"])
rule = f"http://localhost:{port}"
os.makedirs(tmp + "/stillwater"); json.dump({"enabled": {"dev.example.a": {"permissions": ["net", "media"], "net": [rule]}}}, open(tmp + "/stillwater/plugins.json", "w"))
app = subprocess.Popen([root + "/build/tools/app-host/app-outside-test", "net,media,hold", "0", rule], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(tmp + "/app.log", "w"), text=True,
                       env={**os.environ, "XDG_CONFIG_HOME": tmp, "STILLWATER_NET_SOCKET": b.sock})
app.stdout.readline(); proxy = app.stdout.readline().split(": ", 1)[1].strip()
def play(url, options, secs=6):
    """Its owner for a while: where it got to, and what the player said."""
    bus = Gio.DBusConnection.new_for_address_sync(os.environ["DBUS_SESSION_BUS_ADDRESS"], Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
    heard, loop = {}, GLib.MainLoop()
    def on(c, s, p, i, member, params, *_):
        a = params.unpack()
        if a and a[0] == bus.get_unique_name(): heard[member] = a[1:]
        if heard.get("PositionChanged", (0,))[0] > 2: loop.quit()
    bus.signal_subscribe(None, "org.myshell.Player", None, "/org/myshell/Player", None, 0, on)
    o = {"videoUrl": GLib.Variant("s", url), "title": GLib.Variant("s", "Clip"), "mpvOptions": GLib.Variant("as", options)}
    bus.call_sync("org.myshell.Player", "/org/myshell/Player", "org.myshell.Player", "Open", GLib.Variant("(a{sv})", (o,)), None, 0, 5000, None)
    GLib.timeout_add_seconds(secs, loop.quit); loop.run(); bus.close_sync(None); time.sleep(.5)
    return heard
def check(what, ok, got): print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {got}"), flush=True)
pos = lambda h: h.get("PositionChanged", (0,))[0]
h = play(f"{rule}/clip.mp4", ["ao=null", "http-proxy=" + proxy]); log = b.ask("RECENT")
check("an app's stream plays in the system's player", pos(h) > 2, h)
check("the broker knows whose it is", {x["who"] for x in log} == {"app:dev.example.a"}, log)
h = play(f"http://other.lan:{port}/clip.mp4", ["ao=null", "http-proxy=" + proxy], 4)
check("a host the app doesn't list isn't reached", pos(h) == 0 and f"other.lan:{port}: not on the plugin's list" in open(tmp + "/app.log").read(), h)
n = len(b.ask("RECENT"))
h = play(f"{rule}/clip.mp4", ["ao=null"])
check("the next one's stream isn't sent through that app", pos(h) > 2 and len(b.ask("RECENT")) == n, h)
app.stdin.close(); end(); shutil.rmtree(tmp, ignore_errors=True)
PY
echo finished
