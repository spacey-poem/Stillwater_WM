#!/usr/bin/python3
"""What an app's process can reach (tools/app-host/outside.*, libs/net/net/proxy.*): the kernel's refusals, the starter, and mpv's
streams through a network broker of this test's own (system/net/tests/rig.py). No root, no session.
  tools/app-host/tests/outside.py        (cmake --build build --target app-outside-test; cmake --build build/system)"""
import http.server, json, os, re, shutil, ssl, subprocess, sys, tempfile, threading
from concurrent.futures import ThreadPoolExecutor
root = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../.."))
sys.dont_write_bytecode = True; sys.path.insert(0, root + "/system/net/tests")
from rig import Rig, end, lan_address

sys.stdout.reconfigure(line_buffering=True)
exe = root + "/build/tools/app-host/app-outside-test"
tmp = tempfile.mkdtemp(prefix="outside-")
www = tmp + "/www"; os.mkdir(www)
sh = lambda *a: subprocess.run(a, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
sh("ffmpeg", "-nostdin", "-y", "-f", "lavfi", "-i", "sine=duration=60", www + "/a.wav")
sh("ffmpeg", "-nostdin", "-y", "-i", www + "/a.wav", "-c:a", "aac", "-hls_time", "5", "-hls_list_size", "0", www + "/a.m3u8")
sh("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost", "-keyout", tmp + "/k.pem", "-out", tmp + "/c.pem", "-days", "2")

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    heads = []
    def log_message(self, *a): pass
    def do_GET(self):
        H.heads.append((self.path, str(self.headers)))
        if self.path.startswith("/to?"):
            self.send_response(302); self.send_header("Location", self.path[4:]); self.send_header("Content-Length", "0"); self.end_headers(); return
        if self.path == "/elsewhere.m3u8":  # segments on a host the app doesn't list
            d = open(www + "/a.m3u8").read(); d = re.sub(r"^(a\d+\.ts)$", rf"https://cdn.test:{tls}/\1", d, flags=re.M).encode()
        else:
            try: d = open(www + self.path, "rb").read()
            except OSError: self.send_response(404); self.send_header("Content-Length", "0"); self.end_headers(); return
        r = re.match(r"bytes=(\d+)-(\d*)", self.headers.get("Range", ""))
        a = int(r[1]) if r else 0; b = min(int(r[2]) if r and r[2] else len(d) - 1, len(d) - 1)
        self.send_response(206 if r else 200); self.send_header("Accept-Ranges", "bytes")
        if r: self.send_header("Content-Range", f"bytes {a}-{b}/{len(d)}")
        self.send_header("Content-Length", str(b - a + 1)); self.end_headers()
        try: self.wfile.write(d[a:b + 1])
        except OSError: pass

def serve(secure):
    s = http.server.ThreadingHTTPServer(("0.0.0.0", 0), H); s.daemon_threads = True; s.handle_error = lambda *a: None
    if secure:
        c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); c.load_cert_chain(tmp + "/c.pem", tmp + "/k.pem"); s.socket = c.wrap_socket(s.socket, server_side=True)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s.server_port
port, tls = serve(False), serve(True)

open(tmp + "/helper.py", "w").write('import socket, sys\ntry: socket.create_connection(("127.0.0.1", int(sys.argv[1])), 3); print("ok")\nexcept OSError as e: print(e)\n')
fails, lock = 0, threading.Lock()
def run(perms, hosts=(), found="-", urls=(), sock="-", **env):
    home = tempfile.mkdtemp(dir=tmp); os.makedirs(home + "/stillwater")
    json.dump({"enabled": {"dev.example.a": {"permissions": ["net", "media"], "net": list(hosts)}}}, open(home + "/stillwater/plugins.json", "w"))
    p = subprocess.run([exe, perms, str(port), ",".join(hosts), found, *urls], capture_output=True, text=True, timeout=60,
                       env={**os.environ, "HOME": home, "XDG_CONFIG_HOME": home, "STILLWATER_NET_SOCKET": sock, "STILLWATER_WEB_RESOLVER": tmp + "/helper.py", **env})
    rows = [l.split(": ", 1) for l in p.stdout.splitlines() if ": " in l]
    return rows, p.stderr
def want(what, expect, got):
    global fails
    with lock:
        if expect == got: print("ok   ", what)
        else: fails += 1; print("FAIL ", what, "->", got, "(want", str(expect) + ")")
one = lambda rows, k: next((v for n, v in rows if n == k), None)
all_ = lambda rows, k: [v for n, v in rows if n == k]

SHUT = "Address family not supported by protocol"
def no_hosts():
    for perms in ("", "media"):
        r, _ = run(perms)
        want(f"[{perms}] without hosts: none", "none", one(r, "confined"))
        for k in ("tcp", "tcp6", "mptcp", "fastopen", "a thread's tcp"): want(f"[{perms}] {k}", "no socket: " + SHUT, one(r, k))
        want(f"[{perms}] udp, bluetooth", [SHUT, SHUT], [one(r, "udp"), one(r, "bluetooth")])
        want(f"[{perms}] io_uring", "Function not implemented", one(r, "io_uring"))
        want(f"[{perms}] unix sockets stay", "ok", one(r, "unix"))
        want(f"[{perms}] what the starter starts isn't confined", ["ok", "ok"], [one(r, "starter"), one(r, "the helper's tcp")])
        want(f"[{perms}] it starts nothing else", ["starter sh: sh: Operation not permitted"] + ["starter python3: python3: Operation not permitted"] * 2 + ["starter xdg-open: xdg-open: Operation not permitted"],
             [f"{n}: {v}" for n, v in r if n.startswith("starter ")])

def direct():
    r, _ = run("net,media", [f"http://localhost:{port}"], urls=[f"http://localhost:{port}/a.wav"])
    want("no broker, sockets: too", ["connects by itself: the network service isn't installed", "ok"], [one(run("sockets")[0], k) for k in ("confined", "tcp")])
    want("no broker: connects by itself", ["connects by itself: the network service isn't installed", "ok", "plays from the middle"], [one(r, k) for k in ("confined", "tcp", "played")])

def brokered():
    lan = lan_address()
    b = Rig(["cdn.test=127.0.0.1"] + ([f"nas.local={lan}", f"own.test={lan}", f"inner.test={lan}"] if lan else []))
    here, safe = f"http://localhost:{port}", f"https://localhost:{tls}"
    r, _ = run("net", [here], sock=b.sock)
    want("hosts, no playback: no TCP at all", ["through the network service only", "no socket: " + SHUT], [one(r, "confined"), one(r, "tcp")])

    r, _ = run("sockets", sock=b.sock)
    want("sockets: through the broker, no TCP of its own", ["through the network service only", "no socket: " + SHUT], [one(r, "confined"), one(r, "tcp")])

    H.heads.clear()
    r, e = run("net,media", [here, safe], sock=b.sock, no_proxy="*", urls=[f"{here}/a.wav", f"{safe}/a.wav", f"{here}/a.m3u8", f"{safe}/a.m3u8", f"{here}/to?{safe}/a.wav"])
    want("playback: confined, a server here refused", ["through the network service only"] + ["Permission denied"] * 2 + ["no socket: Permission denied", "Operation not supported", "Permission denied"],
         [one(r, k) for k in ("confined", "tcp", "a thread's tcp", "mptcp", "fastopen", "udp")])
    want("http, https, playlists, a redirect: play, and seek", ["plays from the middle"] * 5, all_(r, "played"))
    want("the servers never see who asks, nor the password", [], [h for h in H.heads if re.search("stillwater|proxy", h[1], re.I)])
    want("a request to a server is an ordinary one", [], [h[0] for h in H.heads if not h[0].startswith("/")])
    want("nothing refused", "", "\n".join(l for l in e.splitlines() if "refused" in l))
    log = b.ask("RECENT")
    want("the log says who", {"app:dev.example.a"}, {x["who"] for x in log})

    r, e = run("net,media", [here], sock=b.sock, urls=[f"{safe}/a.wav", f"{here}/to?{safe}/a.wav", f"{here}/elsewhere.m3u8"])
    want("not listed: said so at once", f"localhost is not on the plugin's list", all_(r, "stream allowed")[0])
    want("nor by itself, by a redirect or as a segment", 0, sum("plays" in x for x in all_(r, "played")))
    want("each refusal is logged by name", sorted([f"localhost:{tls}: not on the plugin's list", f"cdn.test:{tls}: not on the plugin's list"]),
         sorted(set(re.findall(r"stream refused: (.*)", e))))

    if lan:
        nas = f"http://nas.local:{port}"
        r, e = run("net,media", [nas, f"lan:https://own.test:{tls}", f"inner.test:{tls}"], sock=b.sock,
                   urls=[f"{nas}/a.wav", f"http://{lan}:{port}/a.wav", f"https://own.test:{tls}/a.m3u8", f"https://inner.test:{tls}/a.wav"])
        want("the local network: a listed name and a lan: one play; an unlisted address and an internet name leading there don't",
             [True, False, True, False], ["plays" in x for x in all_(r, "played")])

    r, e = run("net,media", [here], sock=b.sock, found=f"https://cdn.test:{tls}/x.m3u8", urls=[f"https://cdn.test:{tls}/a.wav"])
    want("where the web resolver found a stream: asked for", "yes", one(r, "stream allowed"))
    want("... but an internet name leading here isn't connected to", [f"cdn.test:{tls}: not an address it may reach"], re.findall(r"stream refused: (.*)", e))

    b.ask("OFF app:dev.example.a")
    r, e = run("net,media", [here], sock=b.sock, urls=[f"{here}/a.wav"])
    want("turned off by the person", [False, [f"localhost:{port}: turned off in Settings"]], ["plays" in one(r, "played"), re.findall(r"stream refused: (.*)", e)])
    b.stop()
    r, e = run("net,media", [here], sock=b.sock, urls=[f"{here}/a.wav"])
    want("the broker down: nothing goes around it", [False, "Permission denied"], ["plays" in one(r, "played"), one(r, "tcp")])

with ThreadPoolExecutor() as ex:
    for f in [ex.submit(x) for x in (no_hosts, direct, brokered)]:
        try: f.result(timeout=110)
        except Exception as e: fails += 1; print("FAIL ", type(e).__name__, e)
end(); shutil.rmtree(tmp, ignore_errors=True)
print("all good" if not fails else f"{fails} failed")
os._exit(1 if fails else 0)
