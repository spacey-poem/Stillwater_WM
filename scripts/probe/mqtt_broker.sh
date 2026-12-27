#!/usr/bin/env bash
# Topics (sdk/examples/mqtt) on a real Mosquitto, headless: plain, and over TLS; a message each way, checked with Mosquitto's own
# clients. PASS/FAIL lines; pictures in /tmp/msc-mqtt-broker/.
#   scripts/probe/mqtt_broker.sh [PLUGIN.so]
# Needs podman (image docker.io/library/eclipse-mosquitto:2), openssl, `sdk/examples/mqtt/build.sh build/plugin-pkg`.
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" mqtt-broker 55 true "$@"
python3 - "$here" "$core" <<'PY'
import json, os, shutil, subprocess, sys, tempfile, time
root, core = sys.argv[1:]; sys.dont_write_bytecode = True; sys.path.insert(0, root + "/system/net/tests")
from rig import Rig, end
out, tmp, M, box = "/tmp/msc-mqtt-broker", tempfile.mkdtemp(prefix="mqtt-"), "dev.example.topics", "sw-mqtt-%d" % os.getpid()
def check(what, ok, got=""): print(("PASS " if ok else "FAIL ") + what + ("" if ok else f": {got}"), flush=True)
def run(*a, **k): return subprocess.run([*map(str, a)], capture_output=True, text=True, **k)
def openssl(*a): run("openssl", *a, cwd=tmp, check=True)
openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=Probe", "-keyout", "ca.key", "-out", "ca.pem", "-days", "2")
openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost", "-keyout", "s.key", "-out", "s.req")
open(tmp + "/ext", "w").write("subjectAltName=DNS:localhost\nbasicConstraints=CA:FALSE\n")
openssl("x509", "-req", "-in", "s.req", "-CA", "ca.pem", "-CAkey", "ca.key", "-days", "2", "-extfile", "ext", "-out", "s.pem")
open(tmp + "/mosquitto.conf", "w").write("listener 1883\nlistener 8883\ncertfile /etc/mosquitto/certs/s.pem\nkeyfile /etc/mosquitto/certs/s.key\nallow_anonymous true\nlog_type all\n")
for f in ("s.key", "s.pem", "mosquitto.conf"): os.chmod(f"{tmp}/{f}", 0o644)
os.makedirs(tmp + "/etc/certs"); [shutil.copy(f"{tmp}/{f}", tmp + "/etc/certs") for f in ("s.pem", "s.key")]; shutil.copy(tmp + "/mosquitto.conf", tmp + "/etc")
# (Run from another place: a system's AppArmor profile for mosquitto would hold in the container too, and podman couldn't even end it.)
# The person's own podman: the session's folders aren't its.
penv = {k: v for k, v in os.environ.items() if not k.startswith("XDG_")} | {"HOME": __import__("pwd").getpwuid(os.getuid()).pw_dir, "XDG_RUNTIME_DIR": f"/run/user/{os.getuid()}", "DBUS_SESSION_BUS_ADDRESS": f"unix:path=/run/user/{os.getuid()}/bus"}
pod = lambda *a: run("podman", "--cgroup-manager=cgroupfs", *a, env=penv)
r = pod("create", "--rm", "--name", box, "-p", "127.0.0.1::1883", "-p", "127.0.0.1::8883", "docker.io/library/eclipse-mosquitto:2",
        "sh", "-c", "cp /usr/sbin/mosquitto /tmp/broker && exec /tmp/broker -c /etc/mosquitto/mosquitto.conf")
pod("cp", tmp + "/etc/.", box + ":/etc/mosquitto"); r = pod("start", box)
app = None
try:
    port = lambda p: int(pod("port", box, p).stdout.strip().rsplit(":", 1)[1])
    plain, safe = port(1883), port(8883)
    logs = lambda: (lambda x: x.stdout + x.stderr)(pod("logs", box))
    data, cfg = os.path.expanduser("~/.local/share/stillwater/plugins"), os.environ.get("XDG_CONFIG_HOME", os.path.expanduser("~/.config"))
    os.makedirs(data, exist_ok=True); os.makedirs(cfg + "/stillwater", exist_ok=True); shutil.copytree(f"{root}/build/plugin-pkg/{M}", f"{data}/{M}")
    json.dump({"enabled": {M: {"permissions": ["sockets"], "endpoints": {"home": {"address": f"localhost:{plain}", "tls": False}, "internet": {"address": f"localhost:{safe}", "tls": True}}}}}, open(cfg + "/stillwater/plugins.json", "w"))
    b = Rig()
    log = open(tmp + "/app.log", "w")
    app = subprocess.Popen([root + "/build/tools/app-host/stillwater-app", M, "topics"], env={**os.environ, "STILLWATER_NET_SOCKET": b.sock, "STILLWATER_TEST_CA": tmp + "/ca.pem"}, stdout=log, stderr=log)
    def msg(*a): run(core, "msg", *a)
    def shot(n): run("grim", f"{out}/{n}.png")
    def click(x, y):
        msg("pointer", x, y); time.sleep(.1); msg("pointer", x, y, "press"); time.sleep(.05); msg("pointer", x, y, "release"); time.sleep(.6)
    KEYS = dict(p=25, o=24, r=19, c=46, h=35, f=33) | {"\n": 28}
    def keys(s):
        for c in s: msg("realkey", KEYS[c]); time.sleep(.03)
    def soon(f, secs=8):
        t = time.time() + secs
        while not (x := f()) and time.time() < t: time.sleep(.2)
        return x
    def both(name, want):
        check(name + ": connects and subscribes", soon(lambda: "SUBACK" in logs()[at:]), logs()[-800:])
        pod("exec", box, "mosquitto_pub", "-t", "porch/lights", "-m", "on over " + name, "-q", "1"); time.sleep(.8); shot(name)
        sub = subprocess.Popen(["podman", "--cgroup-manager=cgroupfs", "exec", box, "mosquitto_sub", "-t", "#", "-C", "1", "-W", "8", "-v"], env=penv, stdout=subprocess.PIPE, text=True); time.sleep(1)
        click(260, 752); keys("porch"); click(700, 752); keys("off\n")
        got = sub.communicate()[0]; check(name + ": what it sends arrives", got == want, got); shot(name + "-sent")
    at = 0; both("plain", "porch off\n")
    at = len(logs()); click(31, 129); click(273, 98); click(156, 215); click(31, 85); both("tls", "porchporch offoff\n")  # (Topics keeps what was typed)
    log.flush(); rows = b.ask("RECENT"); check("through the network service, one each", {x["port"] for x in rows} == {plain, safe}, rows)
except Exception as e: check("ran", False, repr(e) + r.stderr)
finally:
    if app: app.kill()
    pod("rm", "-f", "-t", "1", box); shutil.copy(tmp + "/app.log", out + "/app.log") if app else None
    end(); shutil.rmtree(tmp, ignore_errors=True); os._exit(0)
PY
echo finished
