#!/usr/bin/env bash
# Sockets, headless (docs/plugins.md "Sockets"; WIT sdk/wit/sockets.wit): the runtime test's app connects to servers of this probe's
# own, plain and TLS; the host's card asks for an address; an address is taken back; and Topics (sdk/examples/mqtt) talks to a
# stand-in MQTT broker, plain and over TLS. PASS/FAIL lines; pictures in /tmp/msc-plugin-sockets/.
#   [BROKER=1] scripts/probe/plugin_sockets.sh [PLUGIN.so]
# BROKER=1: through a network broker of its own (build/system), the app confined. The two may run at once.
# Needs build/plugin-runtime-test/app.wasm (crates/plugin-runtime/tests/run.sh), `sdk/examples/mqtt/build.sh build/plugin-pkg`, openssl.
here="$(cd "$(dirname "$0")/../.." && pwd)"
export SOCKETS_BROKER="${SOCKETS_BROKER-${BROKER:-}}"
. "$here/scripts/probe/in_session.sh" "plugin-sockets${BROKER:+-broker}" 95 true "$@"
python3 - "$here" "$core" <<'PY'
import json, os, re, shutil, socket, ssl, subprocess, sys, tempfile, threading, time
root, core = sys.argv[1:]
sys.dont_write_bytecode = True; sys.path.insert(0, root + "/system/net/tests")
from rig import Rig, lan_address, listen, echo, end
from mdns import Devices
brokered = bool(os.environ.get("SOCKETS_BROKER"))
out = "/tmp/msc-plugin-sockets" + ("-broker" if brokered else "")
tmp = tempfile.mkdtemp(prefix="sockets-")
def check(what, ok, got=""): print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {got}"), flush=True)
def soon(f, secs=6):
    t = time.time() + secs
    while time.time() < t:
        if r := f(): return r
        time.sleep(.05)
    return f()

# ---- servers ----
def openssl(*a): subprocess.run(["openssl", *a], check=True, cwd=tmp, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
def cert(name):  # its own authority, and what that signed
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=Probe " + name, "-keyout", name + "-ca.key", "-out", name + "-ca.pem", "-days", "2")
    openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost", "-keyout", name + ".key", "-out", name + ".req")
    open(f"{tmp}/{name}.ext", "w").write("subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n")
    openssl("x509", "-req", "-in", name + ".req", "-CA", name + "-ca.pem", "-CAkey", name + "-ca.key", "-days", "2", "-extfile", name + ".ext", "-out", name + ".pem")
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(f"{tmp}/{name}.pem", f"{tmp}/{name}.key"); return c
good, bad = cert("good"), cert("bad")
def tls(ctx, serve):
    def run(c):
        try: serve(ctx.wrap_socket(c, server_side=True))
        except OSError: c.close()
    return run
def echo_tls(c):  # (rig's echo half closes, which TLS has no word for)
    try:
        while d := c.recv(65536): c.sendall(d)
    except OSError: pass
    c.close()
sunk, gate = [], threading.Event()
def sink(c):  # reads only once it may; how much came in all
    n = 0; gate.wait()
    while d := c.recv(65536): n += len(d)
    sunk.append(n); c.close()
def bye(c): c.sendall(b"goodbye" * 10); c.close()

class Mqtt:
    """Enough of a broker: says hello, takes one subscription, sends a message at least once, hears what is published."""
    def __init__(self, ctx=None):
        self.heard, self.conns = [], []
        self.port = listen("127.0.0.1", tls(ctx, self.serve) if ctx else self.serve)
    def serve(self, c):
        self.conns.append(c); f = c.makefile("rb")
        try:
            while h := f.read(2):
                n = h[1] & 127
                if h[1] & 128: n |= f.read(1)[0] << 7
                b, kind = f.read(n), h[0] >> 4
                self.heard.append((kind, b))
                if kind == 1: c.sendall(b"\x20\x02\0\0")
                if kind == 8: c.sendall(b"\x90\x03" + b[:2] + b"\x01"); c.sendall(b"\x32\x12\0\x0cporch/lights\0\x05on")
                if kind == 12: c.sendall(b"\xd0\0")
        except (OSError, IndexError): pass
        self.heard.append((0, b""))
    def got(self, kind): return [b for k, b in self.heard if k == kind]

plain, safe, forged, slow, short = listen("127.0.0.1", echo), listen("127.0.0.1", tls(good, echo_tls)), listen("127.0.0.1", tls(bad, echo_tls)), listen("127.0.0.1", sink), listen("127.0.0.1", bye)
mqtt, mqtts = Mqtt(), Mqtt(good)

# ---- the packages ----
cfg, data = os.environ.get("XDG_CONFIG_HOME", os.path.expanduser("~/.config")), os.path.expanduser("~/.local/share/stillwater/plugins")
os.makedirs(cfg + "/stillwater", exist_ok=True); os.makedirs(data, exist_ok=True)
T, M = "dev.stillwater.apptest", "dev.example.topics"
os.makedirs(f"{data}/{T}"); shutil.copy(root + "/build/plugin-runtime-test/app.wasm", f"{data}/{T}/app.wasm"); shutil.copytree(f"{root}/build/plugin-pkg/{M}", f"{data}/{M}")
lan, kind = lan_address(), "_sw%d._tcp" % os.getpid(); near = listen("0.0.0.0", echo)
known = {"plain": (plain, False), "safe": (safe, True), "forged": (forged, True), "slow": (slow, False), "short": (short, False), "later": (plain, False)}
eps = [{"id": k, "address": f"localhost:{p}", "tls": t} for k, (p, t) in known.items()] + [{"id": "away", "address": f"away.example.test:{plain}"}, {"id": "mine", "title": "Echo server", "ask": True, "port": plain},
    {"id": "near", "title": "Echo server at home", "ask": True, "find": kind}]
json.dump({"id": T, "name": "App test", "version": "1", "sdk": "1", "parts": {"app": "app.wasm"}, "permissions": ["sockets"], "endpoints": eps,
           "contributes": {"apps": [{"id": "notes", "title": "Notes", "windows": [{"id": "main", "kind": "popout", "size": [420, 520]}]}]}}, open(f"{data}/{T}/manifest.json", "w"))
grants = {e["id"]: {"address": e["address"], "tls": e.get("tls", False)} for e in eps if "address" in e and e["id"] != "later"}
at = cfg + "/stillwater/plugins.json"
def grant(**more):
    json.dump({"enabled": {T: {"permissions": ["sockets"], "endpoints": {**grants, **more}},
                           M: {"permissions": ["sockets"], "endpoints": {"home": {"address": f"localhost:{mqtt.port}", "tls": False}, "internet": {"address": f"localhost:{mqtts.port}", "tls": True}}}}}, open(at + "~", "w"))
    os.rename(at + "~", at)
grant()
env = {**os.environ, "STILLWATER_TEST_FIND_ON": "lo", "STILLWATER_TEST_CA": tmp + "/good-ca.pem"}
if brokered:
    b = Rig(["away.example.test=127.0.0.1"]); env["STILLWATER_NET_SOCKET"] = b.sock
else: env["STILLWATER_TEST_RESOLVE"] = f"away.example.test:{plain}:127.0.0.1"

# ---- the app ----
exe = root + "/build/tools/app-host/stillwater-app"
def msg(*a): return subprocess.run([core, "msg", *map(str, a)], capture_output=True, text=True).stdout
def shot(name): subprocess.run(["grim", f"{out}/{name}.png"], stderr=subprocess.DEVNULL)
KEYS = {c: k for row, first in (("qwertyuiop", 16), ("asdfghjkl", 30), ("zxcvbnm", 44), ("1234567890", 2)) for k, c in enumerate(row, first)} | {".": 52, "/": 53, "-": 12, "\n": 28, "\b": 14, "\x1b": 1}
def keys(s):
    for c in s: msg("realkey", KEYS[c]); time.sleep(.03)
logf = open(tmp + "/app.log", "w")
app = subprocess.Popen([exe, T, "notes"], env=env, stdout=logf, stderr=logf)
said = lambda: open(tmp + "/app.log").read()
def sock(*a):
    n = len(said()); subprocess.run([exe, T, "notes", "sock", *map(str, a)], env=env)
    r = soon(lambda: re.search(r"sock " + a[0] + r" [^\n]*?: ([^\n]*)\n", said()[n:])); return r[1] if r else said()[n:]
def hears(what, since=0, secs=6): return soon(lambda: re.search(what, said()[since:]), secs)
check("the app starts, " + ("confined" if brokered else "connecting by itself"), hears("network: " + ("through the network service only" if brokered else "connects by itself"), secs=15), said())
time.sleep(1)
def opened(ep, *a):
    r = sock("connect", ep, *a); m = re.match(r"id=(\d+)", r); return int(m[1]) if m else r

i = opened("plain", "hello")
check("a known server: sent while connecting, answered", hears(rf"socket {i} Value::Boolean\(true\) State::Open len=5 \"hello\""), said()[-600:])
sock("write", i, "again"); check("both ways", hears(rf"socket {i} .* len=5 \"again\""), said()[-600:])
i = opened("safe", "secret"); check("TLS by the host", hears(rf"socket {i} .*Open len=6 \"secret\""), said()[-600:])
i = opened("forged", "secret"); check("a certificate nobody vouches for", hears(rf"socket {i} Value::Boolean\(false\) State::Closed\(\"[^\n]*certificate"), said()[-600:])
i = opened("away", "x"); check("an internet name that leads to this computer", hears(rf"socket {i} Value::Boolean\(false\) State::Closed\(\"[^\n]*(refused|not an address it may reach)"), said()[-600:])
i = opened("short"); check("the server ends it: what came first is still there", hears(rf"socket {i} [^\n]*len=70 ") and hears(rf"socket {i} Value::Boolean\(false\) State::Closed\(\"\"\)"), said()[-600:])
check("not approved", "not approved" in sock("connect", "later")); check("not in the manifest", "no endpoint" in sock("connect", "other")); check("no address yet", "no address yet" in sock("connect", "mine"))

i = opened("slow"); hears(rf"socket {i} [^\n]*Open")
r = sock("fill", i, 3000000); check("a full buffer takes what fits", r == "Ok(1048576)", r)
for _ in range(30):  # until the kernel's buffers are full too
    time.sleep(.1)
    if sock("fill", i, 3000000) == "Ok(0)": break
n = len(said()); time.sleep(.3); quiet = len(said()) == n; gate.set()
check("told when there is room again", quiet and hears(rf"socket {i} Value::Boolean\(true\)", n), said()[n - 300:])
sock("fill", i, 1000); sock("close", i); check("closing sends what waited first", soon(lambda: sunk and sunk[0] >= 1048576 + 1000), sunk)
check("a closed one is gone", "no such socket" in sock("status", i))

# ---- the card ----
n = len(said()); check("asks", sock("ask", "mine") == "Ok(())"); time.sleep(1.5)
keys("localhost/x\n"); time.sleep(.7); shot("card-wrong"); check("not an address: the card stays", "endpoint mine" not in said()[n:], said()[n:])
keys("\b\b"); time.sleep(.5); shot("card"); keys("\n")
check("the address given", hears(rf"endpoint mine Value::Boolean\(true\) address=Some\(\"localhost:{plain}\"\)", n), said()[n:])
check("... is kept", json.load(open(at))["enabled"][T]["endpoints"].get("mine", {}).get("address") == f"localhost:{plain}")
n = len(said()); sock("ask", "mine"); time.sleep(1.2); keys("broker.example.org"); time.sleep(.5); shot("card-remote"); keys("\x1b"); check("Escape: as it was", hears(r"endpoint mine Value::Boolean\(true\)", n), said()[n:])
if lan:
    n = len(said()); sock("ask", "near"); time.sleep(2); shot("card-looking")
    home = f"nas{os.getpid()}.local"
    devices = Devices([(kind, "Kitchen \u00b7 echo", f"attic{os.getpid()}.local", 7, lan), (kind, "Echo on nas", home, near, lan), (kind, "Shed", "o dd.local", 9, lan)])
    time.sleep(3.5); shot("card-found")
    check("the app isn't told what is there", home not in said()[n:] and "Kitchen" not in said()[n:], said()[n:])
    for _ in range(3):  # Down, until it is the one (they come in no order)
        msg("realkey", 108); time.sleep(.4)
    shot("card-picked"); msg("realkey", 103); time.sleep(.2); keys("\x1b"); time.sleep(.5)
    check("Escape: none", hears(r"endpoint near Value::Boolean\(false\)", n), said()[n:])
    devices.services = devices.services[1:2]; n = len(said()); sock("ask", "near"); time.sleep(2.5); msg("realkey", 108); time.sleep(.4); shot("card-one"); keys("\n")
    check("one found on the network, picked", hears(rf"endpoint near Value::Boolean\(true\) address=Some\(\"{home}:{near}\"\)", n), said()[n:])
    if brokered:
        i = opened("near", "near"); check("connects there by its .local name", hears(rf"socket {i} .*len=4 \"near\""), said()[-600:])
        b.ask("OFF lan.find"); sock("ask", "near"); time.sleep(1.5); shot("card-off"); keys("\x1b"); b.ask("ON lan.find")
    devices.close()
check("a known one isn't asked for", "Err" in sock("ask", "plain"))
i = opened("mine", "mine"); check("connects there", hears(rf"socket {i} .*len=4 \"mine\""), said()[-600:])
n = len(said()); grant(); check("taken back in Settings: told, and closed", hears(r"endpoint mine Value::Boolean\(false\)", n) and hears(rf"socket {i} Value::Boolean\(false\) State::Closed\(\"its address", n), said()[n:])
many = [sock("connect", "plain") for _ in range(17)]; check("too many at once", "more than 16" in many[-1], many)
app.kill(); app.wait()

# ---- MQTT ----
topics = subprocess.Popen([exe, M, "topics"], env=env, stdout=logf, stderr=logf); n = len(said())
check("Topics connects and listens", soon(lambda: mqtt.got(8), 10), said()[n:]); check("... and gets its message", soon(lambda: mqtt.got(4) == [b"\0\x05"]), mqtt.heard)
time.sleep(1); shot("topics")
mqtt.conns[0].shutdown(socket.SHUT_RDWR); check("the broker gone: again by itself", soon(lambda: len(mqtt.got(8)) == 2), said()[n:])
def click(x, y):
    msg("pointer", x, y); time.sleep(.1); msg("pointer", x, y, "press"); time.sleep(.05); msg("pointer", x, y, "release"); time.sleep(.6)
click(31, 129); shot("topics-broker"); click(273, 98); check("the other broker: not by itself", not mqtts.heard and soon(lambda: mqtt.got(14))); click(156, 215)
check("the same over TLS", soon(lambda: mqtts.got(4) == [b"\0\x05"]), said()[n:]); shot("topics-tls")
click(31, 85); click(260, 752); keys("porch"); click(700, 752); keys("off\n"); check("sends", soon(lambda: b"\0\x05porchoff" in mqtts.got(3)), mqtts.heard); shot("topics-sent")
topics.terminate(); topics.wait()
# ---- Settings: its servers, and what turning it on would say ----
grant(mine={"address": f"nas.local:{plain}", "tls": False})
settings = root + "/build/tools/settings/stillwater-settings"
s = subprocess.Popen([settings, "--page", "plugins/" + T], env=env, stdout=logf, stderr=logf); time.sleep(3.5); shot("settings")
s.terminate(); s.wait(); json.dump({"enabled": {}}, open(at, "w"))
s = subprocess.Popen([settings, "--page", "plugins"], env=env, stdout=logf, stderr=logf); time.sleep(4); click(1069, 145); time.sleep(1.5); shot("consent"); s.terminate(); s.wait()
if brokered:
    log = b.ask("RECENT"); check("the broker's log says whose they were", {x["who"] for x in log} == {"app:" + T, "app:" + M}, log)
shutil.copy(tmp + "/app.log", out + "/app.log"); end(); shutil.rmtree(tmp, ignore_errors=True); os._exit(0)
PY
echo finished
