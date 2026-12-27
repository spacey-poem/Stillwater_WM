#!/usr/bin/env bash
# Settings > Connections > Stillwater network, headless, on a network broker of its own (build/system; docs/network.md): the
# figures, switches, a plugin's hosts, a blocked server, the connections, recording a real app's requests, the log cleared, and
# what it says without a broker. PASS/FAIL lines; pictures in /tmp/msc-system-network/ (DARK=1: -dark).
#   [DARK=1] scripts/probe/system_network.sh [PLUGIN.so]
# Needs build/system (cmake -S system -B build/system), build/plugin-runtime-test/app.wasm (crates/plugin-runtime/tests/run.sh).
here="$(cd "$(dirname "$0")/../.." && pwd)"
export SYSNET_DARK="${SYSNET_DARK-${DARK:-}}"
. "$here/scripts/probe/in_session.sh" "system-network${DARK:+-dark}" 100 true "$@"
python3 - "$here" "$core" <<'PY'
import json, os, re, shutil, socket, subprocess, sys, tempfile, threading, time
root, core = sys.argv[1:]
sys.dont_write_bytecode = True; sys.path.insert(0, root + "/system/net/tests")
from rig import Rig, listen, echo, end
dark = bool(os.environ.get("SYSNET_DARK"))
out = "/tmp/msc-system-network" + ("-dark" if dark else "")
def check(what, ok, got=""): print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {got}"), flush=True)
def soon(f, secs=6):
    t = time.time() + secs
    while time.time() < t:
        if r := f(): return r
        time.sleep(.05)
    return f()
def msg(*a): return subprocess.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout
def shot(name): subprocess.run(["grim", f"{out}/{name}.png"], stderr=subprocess.DEVNULL)
def click(x, y): msg("pointer", x, y); time.sleep(.1); msg("pointer", x, y, "press"); time.sleep(.05); msg("pointer", x, y, "release"); time.sleep(.7)

if dark: msg("plugin", "dark", "on")
def web(c):
    try:
        while h := c.recv(4096):
            body = b"hello " * 200
            c.sendall(b"HTTP/1.1 %s\r\nContent-Length: %d\r\n\r\n" % (b"404 No" if b"/nope" in h else b"200 OK", len(body)) + body)
    except OSError: pass
    c.close()
port, eport = listen("127.0.0.1", web), listen("0.0.0.0", echo)
T = "dev.stillwater.apptest"
cfg, data = os.environ.get("XDG_CONFIG_HOME", os.path.expanduser("~/.config")), os.path.expanduser("~/.local/share/stillwater/plugins")
os.makedirs(cfg + "/stillwater", exist_ok=True); os.makedirs(f"{data}/{T}")
shutil.copy(root + "/build/plugin-runtime-test/app.wasm", f"{data}/{T}/app.wasm")
json.dump({"id": T, "name": "App test", "version": "1", "sdk": "1", "parts": {"app": "app.wasm"}, "permissions": ["net"], "net": [f"http://localhost:{port}"],
           "contributes": {"apps": [{"id": "notes", "title": "Notes", "windows": [{"id": "main", "kind": "popout", "size": [420, 520]}]}]}}, open(f"{data}/{T}/manifest.json", "w"))
json.dump({"enabled": {T: {"permissions": ["net"], "net": [f"http://localhost:{port}"]}}}, open(cfg + "/stillwater/plugins.json", "w"))
r = Rig(managed='{"off": ["location.lookup"]}')
env = {**os.environ, "STILLWATER_NET_SOCKET": r.sock, "MYSHELL_KIT_PARTIAL": "0"}
logf = open(out + "/settings.log", "w")
def send(n, to, **h):
    c, s = r.connect(to, **h)
    if c == 200:
        s.sendall(b"x" * n); got = 0
        while got < n: got += len(s.recv(65536))
    return c, s
# a week of it, then today's
r.netd.terminate(); r.netd.wait(); os.makedirs(f"{r.dir}/{os.getuid()}", exist_ok=True)
day = lambda ago: time.strftime("%Y-%m-%d", time.localtime(time.time() - ago * 86400))
json.dump([{"day": day(3), "who": w, "host": h, "up": u, "down": d, "times": 9, "refused": 0, "last": 1, "why": ""} for w, h, u, d in
           (("media.art", "covers.example.org", 90000, 48000000), ("calendar.feeds", "cal.example.org", 9000, 700000), ("app:dev.example.gone", "api.example.net", 5000, 2000000))],
          open(f"{r.dir}/{os.getuid()}/usage.json", "w")); r.start()
for n, w in ((900000, "calendar.feeds"), (30000, "media.art")): send(n, f"localhost:{eport}", endpoint=w)[1].close()
r.code("cdn.example.com:443", app="dev.example.gone", rule="api.example.net"); r.code("tile.openstreetmap.org:443", endpoint="location.lookup")
_, held = send(5000, f"localhost:{eport}", endpoint="media.storyboards")

exe, settings = root + "/build/tools/app-host/stillwater-app", root + "/build/tools/settings/stillwater-settings"
def page(p, secs=3.5, **more):
    s = subprocess.Popen([settings, "--page", p], env={**env, **more}, stdout=logf, stderr=logf); time.sleep(secs); return s
def shut(s): s.terminate(); s.wait(); time.sleep(.3)
off = lambda: r.ask("STATUS")["off"]
for name, sock in (("none", "-"), ("down", r.dir + "/nobody.sock")):
    s = page("system_network", 3, STILLWATER_NET_SOCKET=sock); shot(name); shut(s)
s = page("system_network"); shot("top")
click(1069, 471); check("a service's switch: off", off() == ["maps.tiles"], off())
click(1069, 471); check("... and on again", off() == [], off())
click(1069, 535); check("the administrator's can't be switched", off() == [] and r.ask("STATUS")["managed"] == ["location.lookup"], off())
click(1064, 415); click(700, 767); shot("service-open")  # 30 days; the calendars' servers (the click before opened a row above)
shut(s)
# which way it goes, metered, another server
def keys(s):
    for c in s: msg("realkey", {"a": 30, "b": 48, "\n": 28, "\x1b": 1}[c]); time.sleep(.04)
    time.sleep(.6)
def paste(s):
    subprocess.run(["wl-copy", s]); time.sleep(.4); msg("realkey", 29, "press"); msg("realkey", 47); msg("realkey", 29, "release"); time.sleep(.4)
st = lambda k: r.ask("STATUS")[k]
s = page("system_network"); click(700, 351); shot("way"); click(1069, 479); check("nothing on metered connections", st("unmetered") == ["*"], st("unmetered"))
click(1069, 479)
links = st("links")
if links: click(612, 429); check("everything by one interface", st("route") == {"*": "if:" + links[0]}, st("route")); shot("way-link"); click(500, 429); check("any way again", st("route") == {}, st("route"))
shut(s)
# sw0: its command is typed for the person (a stand-in tool, no sudo)
os.makedirs(r.dir + "/bin", exist_ok=True); tool = r.dir + "/setup"
for p, t in ((r.dir + "/bin/sudo", '#!/bin/sh\nexec "$@"\n'), (tool, f'#!/bin/sh\necho "$@" >>{r.dir}/did\n')): open(p, "w").write(t); os.chmod(p, 0o755)
s = page("system_network", STILLWATER_SETTINGS_SETUP=tool, SHELL="/bin/sh", PATH=r.dir + "/bin:" + os.environ["PATH"]); click(700, 351); click(1045, 531); time.sleep(1); shot("sw0")
check("sw0: not turned on by the click alone", not os.path.exists(r.dir + "/did")); keys("\n")
check("... but by Enter in the terminal", soon(lambda: os.path.exists(r.dir + "/did") and open(r.dir + "/did").read()) == "sw0 on\n"); shut(s)
r.ask("ROUTE * if:wg0"); s = page("system_network"); click(700, 351); shot("way-gone"); shut(s); r.ask("ROUTE * -")
s = page("sn_services"); shot("sn_services"); click(700, 141); click(1055, 312); keys("abba\n"); shot("server-wrong"); check("no address: not kept", st("replace") == {}, st("replace"))
keys("\x1b"); click(1055, 312); paste("http://tiles.lan:8080/{z}/{x}/{y}.png"); keys("\n"); check("a tile server of one's own", st("replace") == {"maps.tiles": "http://tiles.lan:8080/{z}/{x}/{y}.png"}, st("replace")); shot("server")
click(1055, 312); check("the usual again", st("replace") == {}, st("replace")); shut(s)
app = subprocess.Popen([exe, T, "notes"], env=env, stdout=logf, stderr=logf); time.sleep(3.5)
get = lambda path: subprocess.run([exe, T, "notes", "http", "GET", f"http://localhost:{port}{path}"], env=env, stdout=logf, stderr=logf)
get("/early"); soon(lambda: any(x["who"] == "app:" + T for x in r.ask("USAGE 1")))
s = page("sn_plugins"); shot("sn_plugins")
click(700, 141); shot("plugin-open"); click(1069, 329); check("one server of a plugin: off", off() == [f"app:{T}/localhost"], off())
click(1069, 329); click(1069, 141); check("the plugin: off, its open connection ended", off() == ["app:" + T] and not any(x["who"] == "app:" + T and x["result"] == "open" for x in r.ask("RECENT")), r.ask("RECENT")[:3])
click(1069, 141); click(700, 141); check("all on again", off() == [], off())
at = [x["host"] for x in r.ask("RECENT")].index("cdn.example.com")
click(600, 325 + 64 * at); shot("connection-open"); click(500, 325 + 64 * at + 32 + 44 + 18)
check("a server blocked, from a connection", off() == ["host:cdn.example.com"], off()); shot("blocked"); shut(s); r.ask("ON host:cdn.example.com")
# recording: the page's, and one of ours beside it, which hears the same
s = page("sn_requests"); check("nobody records by itself", not r.ask("RECORDING")["on"]); shot("sn_requests")
click(437, 575); check("Record", soon(lambda: r.ask("RECORDING")["on"]))
v = r.raw(); v.sendall(b"RECORD\n"); vf = v.makefile("r"); vf.readline(); time.sleep(1.1)
get("/list?page=2&token=s3cret"); d = json.loads(vf.readline())
check("a request is told as it was, its token hidden", [d[k] for k in ("who", "method", "url", "status", "bytes")] == ["app:" + T, "GET", f"http://localhost:{port}/list?page=2&token=***", 200, 1200], d)
get("/nope"); vf.readline(); time.sleep(.5); shot("recording"); v.shutdown(socket.SHUT_RDWR); v.close()
check("still: the page's", r.ask("RECORDING")["on"]); shut(s); check("Settings closed: nobody records", soon(lambda: not r.ask("RECORDING")["on"]))
s = page("sn_log"); click(1040, 675); check("clearing asks once more", r.ask("USAGE 35")); shot("clear"); click(1040, 675); check("cleared", soon(lambda: not any(x["host"] == "cdn.example.com" for x in r.ask("USAGE 35"))), r.ask("USAGE 35")); shut(s)
s = page("plugins/" + T); shot("plugin-page"); click(483, 504); time.sleep(1); shot("plugin-connections"); shut(s)
app.kill(); app.wait(); held.close(); end(); os._exit(0)
PY
echo finished
