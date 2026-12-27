#!/usr/bin/python3
"""The network broker and its dialer (docs/network.md), no root and nothing of this machine's: both run from the build tree on
sockets of their own, names are pinned, servers are local. Another account's side is accounts.sh's.
  system/net/tests/daemon.py [BUILD_DIR]        (build/system)"""
import json, os, socket, struct, subprocess, sys, threading, time, traceback
from concurrent.futures import ThreadPoolExecutor

if len(sys.argv) > 1: os.environ["NET_BUILD"] = os.path.abspath(sys.argv[1])
sys.dont_write_bytecode = True; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mdns import Devices, PTR, SRV, answer, dotted, name, record
from rig import Rig, echo, end, flood, lan_address, listen
sys.stdout.reconfigure(line_buffering=True)
fails, lock = 0, threading.Lock()

def want(what, expect, got):
    global fails
    with lock:
        if expect == got: print("ok   ", what)
        else: fails += 1; print("FAIL ", what, "->", got, "(want", str(expect) + ")")

def who_may():
    lan = lan_address()
    port = listen("0.0.0.0", echo)
    r = Rig(["public.test=127.0.0.1", "rebind.test=10.255.255.1", "link.test=169.254.169.254", "tile.openstreetmap.org=127.0.0.1", "mixed.test=127.0.0.1", "home.lan=127.0.0.1"]
            + (["own.test=" + lan] if lan else []))
    app = lambda rule: dict(app="dev.example.a", rule=rule)
    want("a plugin's host on this computer", 200, r.code(f"localhost:{port}", **app(f"http://localhost:{port}")))
    want("another port of it", 403, r.code(f"localhost:{port + 1}", **app(f"http://localhost:{port}")))
    want("a host its rule isn't for", 403, r.code(f"public.test:{port}", **app(f"http://localhost:{port}")))
    want("an internet name that leads to this computer", 403, r.code(f"public.test:{port}", **app(f"public.test:{port}")))
    want("one that leads into the local network", 403, r.code("rebind.test:443", **app("rebind.test")))
    want("lan: one that leads to this computer", 403, r.code(f"public.test:{port}", **app(f"lan:public.test:{port}")))
    want("one that leads to a cloud's metadata", 403, r.code("link.test:443", **app("lan:link.test")))
    if lan:
        want("lan: one in the local network", 200, r.code(f"own.test:{port}", **app(f"lan:own.test:{port}")))
        want("without lan:", 403, r.code(f"own.test:{port}", **app(f"own.test:{port}")))
    want("an app's own protocol (tcp://): its address, not another port, nor as a web request", [200, 403, 403],
         [r.code(f"localhost:{port}", **app(f"tcp://localhost:{port}")), r.code(f"localhost:{port}", **app("tcp://localhost:1")), r.code(f"localhost:{port}", **app("tcp://localhost"))])
    want("tcp://: an internet name that leads here", 403, r.code(f"public.test:{port}", **app(f"tcp://public.test:{port}")))
    want("a rule that isn't one", 403, r.code("a.test:443", **app("http://a.test")))
    want("no rule", 403, r.code("a.test:443", app="dev.example.a"))
    want("a plugin id with a slash", 403, r.code(f"localhost:{port}", app="a/b", rule=f"http://localhost:{port}"))
    want("nobody in particular", 403, r.code(f"localhost:{port}"))
    want("an endpoint there isn't", 403, r.code("tile.openstreetmap.org:443", endpoint="maps.nope"))
    want("an endpoint's own host, leading here", 403, r.code("tile.openstreetmap.org:443", endpoint="maps.tiles"))
    want("a host that isn't the endpoint's", 403, r.code("example.com:443", endpoint="maps.tiles"))
    want("an endpoint without encryption", 403, r.code("tile.openstreetmap.org:80", endpoint="maps.tiles"))
    want("a calendar on this computer", 200, r.code(f"localhost:{port}", endpoint="calendar.feeds"))
    want("a server that isn't there", 502, r.code("localhost:1", endpoint="calendar.feeds"))
    want("a name that isn't there", 502, r.code("nothing.invalid:443", **app("nothing.invalid")))
    want("not a request", 400, r.code("nonsense", endpoint="maps.tiles"))
    want("a port too large", 400, r.code("a.test:99999", endpoint="maps.tiles"))
    want("a pass that holds", [200, True], [r.code(f"localhost:{port}", **{**app(f"http://localhost:{port}"), "pass": "good"}), r.ask("RECENT")[0]["verified"]])
    want("asked for this process", f"CHECK-PASS {os.getuid()} {os.getpid()}\ngood", r.asked[-1])
    want("one that doesn't: let through as unverified", [200, False], [r.code(f"localhost:{port}", **{**app(f"http://localhost:{port}"), "pass": "forged"}), r.ask("RECENT")[0]["verified"]])
    # the dialer: only its own account's (accounts.sh has the others'), and nothing but what it is told
    s = socket.socket(socket.AF_UNIX); s.connect(r.dir + "/dialer.sock"); s.sendall(b"DIAL localhost 80\n")
    want("the dialer connects to addresses only", b"ERR not an address\n", s.recv(99))
    want("a name with something in it", 400, r.code("a.test 80\nDIAL 1.1.1.1:443", endpoint="maps.tiles"))
    r.stop()

def bytes_and_log():
    port, fport = listen("127.0.0.1", echo), listen("127.0.0.1", flood)
    r = Rig()
    data = os.urandom(6_000_000)
    c, s = r.connect(f"localhost:{port}", endpoint="calendar.feeds")
    got = bytearray()
    t = threading.Thread(target=lambda: (s.sendall(data), s.shutdown(socket.SHUT_WR))); t.start()
    while x := s.recv(65536): got += x
    t.join(); s.close(); time.sleep(.2)
    want("6 MB there and back, half closed", True, bytes(got) == data)
    row = r.ask("RECENT")[0]
    want("counted", ["calendar.feeds", "localhost", port, len(data), len(data), "closed"], [row[k] for k in ("who", "host", "port", "up", "down", "result")])
    # a client that stops reading, then goes
    c, s = r.connect(f"localhost:{fport}", endpoint="calendar.feeds"); time.sleep(.3)
    want("one open", 1, r.ask("STATUS")["open"])
    s.close(); time.sleep(.3)
    want("gone when its client is", 0, r.ask("STATUS")["open"])
    # an idle connection costs nothing
    c, s = r.connect(f"localhost:{port}", endpoint="calendar.feeds"); time.sleep(.1)
    cpu = lambda: sum(map(int, open(f"/proc/{r.netd.pid}/stat").read().rsplit(")", 1)[1].split()[11:13]))
    a = cpu(); time.sleep(1); want("idle: no work", True, cpu() - a <= 1)
    t0 = time.time(); c2, f = r.connect(f"localhost:{fport}", endpoint="calendar.feeds"); n = 0
    while time.time() - t0 < 1: n += len(f.recv(1 << 20))
    print("      through the broker: %.0f MB/s" % (n / 1e6 / (time.time() - t0)))
    want("off: the open ones end", {"ok": True}, r.ask("OFF calendar.feeds"))
    s.settimeout(2)
    want("at once", b"", s.recv(10))
    s.close(); f.close()
    want("and no more", 451, r.code(f"localhost:{port}", endpoint="calendar.feeds"))
    want("said in the log", "turned off", r.ask("RECENT")[0]["result"])
    r.netd.kill(); r.netd.wait(); r.start()
    want("still off after a restart", [451, ["calendar.feeds"]], [r.code(f"localhost:{port}", endpoint="calendar.feeds"), r.ask("STATUS")["off"]])
    r.ask("ON calendar.feeds")
    want("on again", 200, r.code(f"localhost:{port}", endpoint="calendar.feeds"))
    rule = dict(app="dev.example.a", rule=f"http://localhost:{port}")
    r.ask("OFF app:dev.example.a/localhost")
    want("one host of a plugin", [451, 200], [r.code(f"localhost:{port}", **rule), r.code(f"localhost:{port}", **{**rule, "app": "dev.example.b"})])
    want("the name in capitals, or with the root's dot", [451, 451], [r.code(f"LocalHost:{port}", **rule), r.code(f"localhost.:{port}", **rule)])
    r.ask("OFF host:localhost")
    want("a host, whoever asks", 451, r.code(f"localhost:{port}", **{**rule, "app": "dev.example.b"}))
    want("a key with something in it", True, "error" in r.ask('OFF a"b'))
    r.stop()

def watched():
    """The live feed, the kept totals, and recording."""
    port = listen("0.0.0.0", echo)
    lan = lan_address()
    r = Rig(["own.test=" + lan] if lan else [])
    lines = lambda s: s.makefile("r")
    app = dict(app="dev.example.a", rule=f"lan:http://own.test:{port}")
    def send(n, to=None, **h):
        c, s = r.connect(to or f"localhost:{port}", **h)
        if c == 200:
            s.sendall(b"x" * n); got = 0
            while got < n: got += len(s.recv(65536))
        s.close(); return c
    w = r.raw(); w.sendall(b"WATCH\n"); wf = lines(w)
    want("watching: whose process it is", r.netd.pid, json.loads(wf.readline())["pid"])
    t0 = time.time()
    send(1000, endpoint="calendar.feeds")
    if lan:
        opened = r.connect(f"own.test:{port}", **{**app, "app": "dev.example.open"})[1]; opened.sendall(b"x" * 500)
        send(3000, f"own.test:{port}", **app)
        seen = {}
        while len(seen) < 2: seen.update(json.loads(wf.readline())["moved"])
        want("what moved, of an ended one and an open one; not what stayed here", {"app:dev.example.a": [3000, 3000], "app:dev.example.open": [500, 500]}, seen)
        want("(soon)", True, time.time() - t0 < 5)
    w.close()
    # totals
    r.ask("OFF host:localhost"); send(1, endpoint="calendar.feeds"); r.ask("ON host:localhost")
    def rows(days=1): return {(x["who"], x["host"]): x for x in r.ask(f"USAGE {days}")}
    u = rows()
    want("kept: bytes, times and what was refused", [1000, 1000, 1, 1, "turned off", time.strftime("%Y-%m-%d")], [u["calendar.feeds", "localhost"][k] for k in ("up", "down", "times", "refused", "why", "day")])
    if lan: want("one still open counts too", 500, u["app:dev.example.open", "own.test"]["down"])
    r.netd.terminate(); r.netd.wait()
    path = f"{r.dir}/{os.getuid()}/usage.json"
    want("written when it is told to end, for its account only", 0o600, os.stat(path).st_mode & 0o777)
    old = json.load(open(path))
    row = lambda ago, host: {**old[0], "day": time.strftime("%Y-%m-%d", time.localtime(time.time() - ago * 86400)), "host": host}
    json.dump(old + [row(3, "three.test"), row(34, "last.test"), row(40, "gone.test"), {"day": 5}, 7], open(path, "w"))
    r.start()
    want("there after a restart, as far back as asked", [True, False, True, True, False],
         [("calendar.feeds", "localhost") in rows(), any(h == "three.test" for _, h in rows()), any(h == "three.test" for _, h in rows(7)), any(h == "last.test" for _, h in rows(99)), any(h == "gone.test" for _, h in rows(99))])
    open(path, "w").write("[{ not json"); r.netd.kill(); r.netd.wait(); r.start()
    want("a broken file: from nothing", [], r.ask("USAGE 35"))
    # hosts without end
    with ThreadPoolExecutor(16) as ex: list(ex.map(lambda i: r.code(f"h{i}.test:1", app="dev.example.many", rule="x.test"), range(1100)))
    u = rows()
    want("a thousand hosts, the rest together", [1001, 100], [len(u), u["other", ""]["refused"]])
    want("the last few only", 3, len(r.ask("RECENT 3")))
    r.ask("CLEAR")
    want("forgotten", [[], []], [r.ask("USAGE 35"), r.ask("RECENT")])
    # recording
    tell = lambda *f: (lambda s: (s.sendall(("\t".join(["DETAIL", *map(str, f)]) + "\n").encode()), s.recv(9), s.close()))(r.raw())
    want("nobody records", False, r.ask("RECORDING")["on"])
    tell("maps.tiles", "", "GET", "https://a.test/early", 200, 1, 1, "")
    v = r.raw(); v.sendall(b"RECORD\n"); vf = lines(v); vf.readline()
    want("somebody does", True, r.ask("RECORDING")["on"])
    tell("maps.tiles", "", "GET", 'https://a.test/x"y', 200, 12, 34, "")
    d = json.loads(vf.readline())
    want("a request, told", ["maps.tiles", "GET", 'https://a.test/x"y', 200, 12, 34, "", False], [d[k] for k in ("who", "method", "url", "status", "bytes", "ms", "error", "verified")])
    tell("app:dev.example.a", "good", "GET", "https://a.test/", "1e9", 1, 1, "no")
    d = json.loads(vf.readline()); want("an app's, proven; a number that isn't", [True, 0, "no"], [d["verified"], d["status"], d["error"]])
    tell("too", "few"); tell("app:x", "forged", "GET", "https://a.test/", 1, 1, 1, "")
    want("one with a false pass", False, json.loads(vf.readline())["verified"])
    v.shutdown(socket.SHUT_RDWR); v.close(); time.sleep(.1)
    want("over when it is closed", False, r.ask("RECORDING")["on"])
    want("and none of it kept", False, any("a.test" in x.read_text() for x in __import__("pathlib").Path(r.dir).rglob("*.json")))
    v = r.raw(); v.sendall(b"RECORD\n"); v.recv(99)
    t = time.time()
    with ThreadPoolExecutor(8) as ex: list(ex.map(lambda i: tell("maps.tiles", "", "GET", "https://a.test/" + "x" * 3000, 200, 1, 1, ""), range(400)))
    want("a viewer that doesn't read holds up nobody", True, time.time() - t < 5)
    r.stop()

def managed():
    port = listen("127.0.0.1", echo)
    r = Rig(managed='{"off": ["calendar.feeds"]}')
    ask = lambda e: r.code(f"localhost:{port}", endpoint=e)
    want("the administrator's", 452, ask("calendar.feeds"))
    r.ask("ON calendar.feeds")
    want("no switch of the person's undoes it", 452, ask("calendar.feeds"))
    want("the rest goes", 200, ask("media.art"))
    open(r.managed, "w").write("{ not json")
    want("a broken file: nothing goes, and it says so", [452, True], [ask("media.art"), r.ask("STATUS").get("broken")])
    os.unlink(r.managed)
    want("no file", 200, ask("calendar.feeds"))
    r.stop()

def finding():
    """Servers that announce themselves, for the card; and what is no answer."""
    lan = lan_address()
    if not lan: return print("skip  finding: no local network")
    kind = "_sw%d._tcp" % os.getpid(); t = dotted(kind + ".local")
    port = listen("0.0.0.0", echo)
    inst = lambda n: name(n)[:-1] + t
    srv = lambda host, p=1: struct.pack("!3H", 0, 0, p) + host
    bad = [b"\0" * 5, b"\0\0\x84\0" + b"\xff" * 8, answer(b"\xc0\x0c" + b"\0\x0c\0\1\0\0\0\1\0\0"), answer(record(t, PTR, b"\xc0\x0c")), answer(record(t, PTR, b"\x3fshort")),
           answer(record(t, PTR, inst("gone"), 0)), answer(record(t, PTR, name("elsewhere", "_other", "_tcp", "local"))), answer(record(t, PTR, inst("no server")))[:-9],
           answer(record(t, PTR, inst("cut")), record(inst("cut"), SRV, b"\0\0\0\0\0")), os.urandom(400)]
    d = Devices([(kind, "Broker \u00e9\u202e\x07 at home", "Nas-%d.local" % os.getpid(), port, lan), (kind, "Elsewhere", "far.local", 1, "93.184.216.34"), (kind, "Here", "here.local", 1, "127.0.0.1"),
                 (kind, "Odd", "o dd.local", 7, lan)], extra=bad)
    slow = Devices([(kind, "In pieces", "pieces.local", 9, lan)], whole=False)
    r = Rig()
    def find(types=kind, secs=2, app="dev.example.a", passed="good", r=r):
        s = r.raw(); s.settimeout(secs); s.sendall(f"FIND\t{app}\t{passed}\t{types}\n".encode()); q = b""; t0 = time.time()
        try:
            while time.time() - t0 < secs and (x := s.recv(4096)): q += x
        except TimeoutError: pass
        s.close(); return [json.loads(l) for l in q.decode().splitlines()]
    f = find(); by = {x.get("name"): x for x in f[1:]}
    home = "nas-%d.local" % os.getpid()
    want("found, its name without tricks", {"name": "Broker \u00e9 at home", "host": home, "address": lan, "port": port, "type": kind}, by.get("Broker \u00e9 at home"))
    want("each once; none on this computer by another's word, nor on the internet", ["Broker \u00e9 at home", "In pieces", "Odd"], sorted(x["name"] for x in f[1:]))
    want("a name that isn't one: its address", lan, by.get("Odd", {}).get("host"))
    want("asked for what was left out", True, SRV in slow.asked and 1 in slow.asked)
    row = next(x for x in r.ask("RECENT") if x["host"] == kind)
    want("in the log, as the app's", ["app:dev.example.a", True, "closed"], [row["who"], row["verified"], row["result"]])
    want("its .local name connects", 200, r.code(f"{home}:{port}", app="dev.example.a", rule=f"tcp://{home}:{port}"))
    want("no type, one that isn't, too many", [["error"]] * 4, [[*x[0]] for x in (find("", 1), find("_mqtt._udp", 1), find("_mqtt._tcp x", 1), find(" ".join(["_a._tcp"] * 9), 1))])
    s = r.raw(); s.sendall(f"FIND\ta.b\t\t{kind}\n".encode()); s.recv(99); r.ask("OFF lan.find"); s.settimeout(3)
    try:
        while s.recv(4096): pass
        cut = True
    except TimeoutError: cut = False
    want("turned off: ends what runs, and no more", [True, [{"error": "turned off"}]], [cut, find(secs=1)])
    r.ask("ON lan.find"); r.ask("OFF app:dev.example.a")
    want("the plugin off", [{"error": "turned off"}], find(secs=1))
    want("another still finds", True, len(find(secs=1, app="dev.example.b")) > 1)
    r.stop(); d.close(); slow.close()

def proxies(log, want_auth=None):
    """An HTTP and a SOCKS5 proxy: what they were asked for goes into `log`; every way leads to `to[0]`."""
    to = [None]
    def pipe(a, b):
        try:
            while d := a.recv(65536): b.sendall(d)
        except OSError: pass
        try: b.shutdown(socket.SHUT_WR)
        except OSError: pass
    def on(c):
        s = socket.create_connection(("127.0.0.1", to[0])); threading.Thread(target=pipe, args=(c, s), daemon=True).start(); pipe(s, c)
    def http(c):
        h = b""
        while b"\r\n\r\n" not in h:
            if not (x := c.recv(1)): return
            h += x
        log.append(("http", h.split()[1].decode(), next((l.split()[-1].decode() for l in h.split(b"\r\n") if l.lower().startswith(b"proxy-auth")), "")))
        if b"nowhere" in h: c.sendall(b"HTTP/1.1 403 No\r\n\r\n"); return c.close()
        c.sendall(b"HTTP/1.1 200 Yes\r\nVia: x\r\n\r\nfirst"); on(c)
    def socks(c):
        f = c.makefile("rb"); n = f.read(2)[1]; m = f.read(n); who = ""
        if 2 in m: c.sendall(b"\5\2"); f.read(1); u = f.read(f.read(1)[0]); p = f.read(f.read(1)[0]); who = (u + b":" + p).decode(); c.sendall(b"\1\0" if p == b"pw" else b"\1\1")
        else: c.sendall(b"\5\0")
        h = f.read(4)
        if len(h) < 4: return c.close()
        at = socket.inet_ntoa(f.read(4)) if h[3] == 1 else f.read(f.read(1)[0]).decode()
        log.append(("socks", at + ":%d" % struct.unpack("!H", f.read(2)), who)); c.sendall(b"\5\0\0\3\3abc\0\1first"); on(c)
    return to, listen("127.0.0.1", http), listen("127.0.0.1", socks)

def ways():
    """An interface or none, proxies, metered connections, other servers for our own endpoints; the person's and the administrator's."""
    lan, asked = lan_address(), []
    port = listen("0.0.0.0", echo); to, hp, sp = proxies(asked); to[0] = port
    r = Rig(["net.test=93.184.216.34", "home.test=127.0.0.1", "tiles.lan=127.0.0.1"] + (["own.test=" + lan] if lan else []))
    app = lambda host, p=port, pre="lan:", id="dev.example.a": dict(app=id, rule=f"{pre}tcp://{host}:{p}")
    A = "app:dev.example.a"; ok = {"ok": True}
    def says(to_, n=5, **h):
        c, s = r.connect(to_, **h); s.settimeout(3)
        if c != 200: return c
        s.sendall(b"hello"); q = b""
        while len(q) < n and (x := s.recv(99)): q += x
        s.close(); return q
    last = lambda *k: [r.ask("RECENT 1")[0][x] for x in k]
    if lan:
        link = next(l.split()[1] for l in subprocess.run(["ip", "-4", "-o", "addr"], capture_output=True, text=True).stdout.splitlines() if f" {lan}/" in l)
        want("by an interface", [ok, b"hello", "closed"], [r.ask(f"ROUTE {A} if:{link}"), says(f"own.test:{port}", **app("own.test")), (time.sleep(.2), *last("result"))[1]])
        want("said in the log", [link, lan], last("via", "address"))
        want("one that isn't there: not at all", [ok, 502, "wg9 isn't there"], [r.ask(f"ROUTE {A} if:wg9"), r.code(f"own.test:{port}", **app("own.test")), *last("result")])
        want("this computer has no interface", 200, r.code(f"localhost:{port}", **app("localhost", pre="")))
        want("another goes as ever", 200, r.code(f"own.test:{port}", **app("own.test", id="dev.example.b")))
        r.ask("ROUTE * if:wg9"); r.ask(f"ROUTE {A} direct")
        want("everyone's way, but for one that has its own", [200, 502], [r.code(f"own.test:{port}", **app("own.test", id=i)) for i in ("dev.example.a", "dev.example.b")])
        r.ask("ROUTE * -")
    r.ask(f"ROUTE {A} http://me:s3cret@localhost:{hp}")
    want("an HTTP proxy: given the name, and what comes first isn't lost", [b"firsthello", ("http", "net.test:443", "bWU6czNjcmV0")], [says("net.test:443", 10, **app("net.test", 443, "")), asked[-1]])
    want("no address in the log, but which proxy", ["", f"the proxy localhost:{hp}"], last("address", "via"))
    want("the password isn't shown", {A: f"http://me:***@localhost:{hp}"}, r.ask("STATUS")["route"])
    want("a name only the proxy knows", b"firsthello", says("only.invalid:443", 10, **app("only.invalid", 443, "")))
    want("one that leads here: refused all the same", 403, r.code("home.test:443", **app("home.test", 443, "")))
    want("the proxy says no", [502, "the proxy refused (403)"], [r.code("nowhere.invalid:443", **app("nowhere.invalid", 443, "")), *last("result")])
    n = len(asked); want("the local network goes around it", [200, n], [r.code(f"localhost:{port}", **app("localhost", pre="")), len(asked)])
    r.ask(f"ROUTE {A} socks5://localhost:{sp}")
    want("SOCKS5: given the address", [b"firsthello", ("socks", "93.184.216.34:443", "")], [says("net.test:443", 10, **app("net.test", 443, "")), asked[-1]])
    want("SOCKS5: a name that leads here", 403, r.code("home.test:443", **app("home.test", 443, "")))
    r.ask(f"ROUTE {A} socks5h://me:pw@localhost:{sp}")
    want("SOCKS5 that looks names up", [b"firsthello", ("socks", "net.test:443", "me:pw")], [says("net.test:443", 10, **app("net.test", 443, "")), asked[-1]])
    r.ask(f"ROUTE {A} socks5h://me:no@localhost:{sp}")
    want("a wrong password", [502, "the proxy doesn't take that name and password"], [r.code("net.test:443", **app("net.test", 443, "")), *last("result")])
    r.ask(f"ROUTE {A} http://localhost:1"); want("no proxy there: not without it", 502, r.code("net.test:443", **app("net.test", 443, "")))
    r.ask(f"ROUTE {A} -")
    want("ways that are none", ["error"] * 7, [*{k for x in ("ftp://a", "if:", "if:a/b", "if:waytoolonganame0", "http://", "http://a:0", "socks5://-x") for k in r.ask(f"ROUTE {A} {x}")} ] * 7)
    want("not for one host", True, "error" in r.ask(f"ROUTE {A}/a.test direct"))
    c, s = r.connect(f"localhost:{port}", **app("localhost", pre="")); r.ask(f"ROUTE {A} if:lo"); s.settimeout(3); want("a new way: what is open on the old one ends", b"", s.recv(1)); r.ask(f"ROUTE {A} -")
    # metered
    r.ask(f"UNMETERED {A} on"); c, s = r.connect(f"localhost:{port}", **app("localhost", pre=""))
    want("not metered: goes", 200, c)
    open(r.metered, "w").close(); s.settimeout(5)
    want("metered: refused, and what is open ends; another goes on", [453, b"", 200], [r.code(f"localhost:{port}", **app("localhost", pre="")), s.recv(1), r.code(f"localhost:{port}", **app("localhost", pre="", id="dev.example.b"))])
    os.unlink(r.metered); want("and goes again", 200, r.code(f"localhost:{port}", **app("localhost", pre="")))
    # other servers
    want("a tile server of one's own", [ok, 200], [r.ask(f"REPLACE maps.tiles http://tiles.lan:{port}/" + "{z}/{x}/{y}.png"), r.code(f"tiles.lan:{port}", endpoint="maps.tiles")])
    want("... and then no other", [403, 403], [r.code("tile.openstreetmap.org:443", endpoint="maps.tiles"), r.code(f"tiles.lan:{port + 1}", endpoint="maps.tiles")])
    want("our part asks for it", f"http://tiles.lan:{port}/" + "{z}/{x}/{y}.png", r.ask("REPLACED maps.tiles")["url"])
    want("a name on the internet may not lead here", [ok, 403], [r.ask("REPLACE location.lookup https://home.test/v1"), r.code("home.test:443", endpoint="location.lookup")])
    want("addresses that won't do", [True] * 5, ["error" in r.ask("REPLACE " + x) for x in ("maps.tiles https://a.test/", "maps.tiles http://a.test/{z}/{x}/{y}", "calendar.feeds https://a.test/", "location.lookup ftp://a.test/", "location.lookup https://u@a.test/")])
    want("the usual again", [ok, ""], [r.ask("REPLACE maps.tiles -"), r.ask("REPLACED maps.tiles")["url"]])
    # kept, and the administrator's before it
    r.ask(f"ROUTE {A} if:wg9"); r.netd.kill(); r.netd.wait(); r.start()
    st = r.ask("STATUS"); want("kept", [{A: "if:wg9"}, [A], {"location.lookup": "https://home.test/v1"}], [st["route"], st["unmetered"], st["replace"]])
    open(r.managed, "w").write(json.dumps({"route": {"*": "direct"}, "replace": {"maps.tiles": f"http://tiles.lan:{port}/" + "{z}/{x}/{y}"}, "unmetered": ["media.art"], "locked": True}))
    want("the administrator's way holds", 200, r.code(f"localhost:{port}", **app("localhost", pre="")) if not lan else r.code(f"own.test:{port}", **app("own.test")))
    want("their server too", 200, r.code(f"tiles.lan:{port}", endpoint="maps.tiles"))
    want("locked: nothing is changed", [{"error": "locked by the administrator"}] * 4, [r.ask(x) for x in ("OFF media.art", f"ROUTE {A} -", f"UNMETERED {A} off", "REPLACE maps.tiles -")])
    want("shown", [True, {"*": "direct"}, ["media.art"]], [r.ask("STATUS")[k] for k in ("locked", "managedRoute", "managedUnmetered")])
    open(r.managed, "w").write('{"route": {"*": "nonsense"}}'); want("a way that is none: the file is broken", 452, r.code(f"localhost:{port}", **app("localhost", pre="")))
    want("interfaces", True, isinstance(r.ask("STATUS")["links"], list))
    r.stop()

def rude():
    port = listen("127.0.0.1", echo)
    r = Rig()
    silent = [r.raw() for _ in range(60)]
    t = time.time(); want("sixty silent clients hold up nobody", 200, r.code(f"localhost:{port}", endpoint="media.art")); want("(quickly)", True, time.time() - t < 1)
    more = [r.crowd(f"localhost:{port}", endpoint="media.art") for _ in range(90)]
    want("128 for one account, then no more", [68, 22], [sum(c == 200 for c, _ in more), sum(c == 503 for c, _ in more)])
    for _, s in more: s.close()
    s = silent[0]; s.settimeout(8); want("a silent one is let go", b"", s.recv(1))
    time.sleep(.5)
    want("room again", 200, r.code(f"localhost:{port}", endpoint="media.art"))
    s = r.raw()
    try: s.sendall(b"CONNECT " + b"a" * 100000); s.recv(10)
    except OSError: pass
    want("a head without end", 200, r.code(f"localhost:{port}", endpoint="media.art"))
    r.dialer.kill(); r.dialer.wait()
    want("no dialer: refused", 502, r.code(f"localhost:{port}", endpoint="media.art"))
    r.stop()

with ThreadPoolExecutor() as ex:
    for f in [ex.submit(x) for x in (who_may, bytes_and_log, watched, managed, finding, ways, rude)]:
        try: f.result(timeout=55)
        except Exception as e: fails += 1; print("FAIL ", type(e).__name__, e); traceback.print_exc()
end()
print("all good" if not fails else f"{fails} failed")
os._exit(1 if fails else 0)
