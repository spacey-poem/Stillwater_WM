"""A broker with its dialer from the build tree, on sockets of their own, names pinned: for daemon.py and tools/app-host/tests/outside.py."""
import json, os, shutil, socket, subprocess, sys, tempfile, threading, time

root = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../.."))
build = os.environ.get("NET_BUILD", os.path.join(root, "build/system"))

def listen(host, serve):
    s = socket.socket(socket.AF_INET); s.bind((host, 0)); s.listen(256)
    def run():
        while True:
            try: c, _ = s.accept()
            except OSError: return
            threading.Thread(target=serve, args=(c,), daemon=True).start()
    threading.Thread(target=run, daemon=True).start()
    return s.getsockname()[1]

def echo(c):
    try:
        while d := c.recv(65536): c.sendall(d)
        c.shutdown(socket.SHUT_WR)
    except OSError: pass
    c.close()

def flood(c):  # sends for ever
    try:
        while True: c.sendall(b"x" * 65536)
    except OSError: pass
    c.close()

started, dirs = [], []

class Rig:
    """One broker with its dialer and a stand-in for the storage daemon, which holds "good" for a pass."""
    def __init__(self, pins=(), managed=None, find_on="lo", adapter=False):
        self.dir = tempfile.mkdtemp(prefix="swnet-"); d = self.dir; dirs.append(d)
        self.sock, self.managed = d + "/net.sock", d + "/network.json"
        self.asked, self.metered = [], d + "/metered"
        self.more = ["--metered", self.metered] + (["--adapter", d + "/sw0.sock"] if adapter else ["--adapter", d + "/no-sw0"])
        if managed is not None: open(self.managed, "w").write(managed)
        st = socket.socket(socket.AF_UNIX); st.bind(d + "/storaged.sock"); st.listen(16)
        def storaged():
            while True:
                c, _ = st.accept(); q = b""
                while x := c.recv(4096): q += x
                self.asked.append(q.decode()); c.sendall(b"OK app\n" if q.endswith(b"\ngood") else b"ERR no\n"); c.close()
        threading.Thread(target=storaged, daemon=True).start()
        self.dialer = subprocess.Popen([build + "/stillwater-net-dialer", "--socket", d + "/dialer.sock"] + [x for p in pins for x in ("--pin", p)] + ["--find-on", find_on])
        started.append(self.dialer)
        self.netd = None; self.start()
        while not os.path.exists(d + "/dialer.sock"): time.sleep(.01)
    def start(self):
        if os.path.exists(self.sock): os.unlink(self.sock)
        d = self.dir
        self.netd = subprocess.Popen([build + "/stillwater-netd", "--socket", self.sock, "--dialer", d + "/dialer.sock", "--state", d, "--managed", self.managed,
                                      "--storaged", d + "/storaged.sock", *self.more], stderr=subprocess.DEVNULL)
        started.append(self.netd)
        while True:
            try: self.raw().close(); return
            except OSError: time.sleep(.01)
    def raw(self):
        s = socket.socket(socket.AF_UNIX); s.settimeout(15); s.connect(self.sock); return s
    def connect(self, to, **h):
        s = self.raw()
        s.sendall(("CONNECT %s HTTP/1.1\r\n" % to + "".join("X-Stillwater-%s: %s\r\n" % (k.capitalize(), v) for k, v in h.items()) + "\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            x = s.recv(1)
            if not x: break
            head += x
        return (int(head.split()[1]) if head else 0), s
    def code(self, to, **h):
        c, s = self.connect(to, **h); s.close(); return c
    def crowd(self, to, **h):  # turned away: a 503, or the door shut while it still spoke
        try: return self.connect(to, **h)
        except OSError: return 503, self.raw_closed()
    def raw_closed(self): s = socket.socket(socket.AF_UNIX); s.close(); return s
    def ask(self, line):
        s = self.raw(); s.sendall(line.encode() + b"\n"); q = b""
        while x := s.recv(65536): q += x
        s.close(); return json.loads(q)
    def stop(self):
        for p in (self.netd, self.dialer): p.kill(); p.wait()

def lan_address():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try: s.connect(("198.51.100.1", 9)); return s.getsockname()[0]
    except OSError: return None

def end():
    for p in started: p.kill()
    for d in dirs: shutil.rmtree(d, ignore_errors=True)
