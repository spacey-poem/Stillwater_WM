#!/usr/bin/env python3
# What scripts/probe/speech.sh does in its session.   speech.py REPO RUN_DIR MSC_BIN PART
import http.server, json, os, re, signal, subprocess, sys, threading, time

root, run, msc, part = sys.argv[1:5]
def say(*a): print(*a, flush=True)
def check(name, ok, why=""): say(("PASS " if ok else "FAIL ") + name + ("" if ok else "  " + str(why).replace("\n", " | ")[:600])); return ok
def msg(*a): return subprocess.run([msc, "msg", *map(str, a)], capture_output=True, text=True).stdout
def speech(*a): return re.sub("pill down.*", "pill away", msg("plugin", "speech", *a))
def until(f, secs=6):
    end = time.time() + secs
    while time.time() < end:
        if v := f(): return v
        time.sleep(0.05)
    return f()
def read(f):
    try: return open(f).read()
    except OSError: return ""
def key(*codes):
    for c in codes: msg("realkey", c, "press")
    for c in reversed(codes): msg("realkey", c, "release")
    time.sleep(0.05)
def windows(): return [w for ws in json.loads(msg("plugin", "windows") or "{}").get("workspaces", []) for w in ws["windows"]]
def front(): return next((w for w in windows() if w.get("focused")), {})
def named(i): return next((w for w in windows() if i in (w.get("app_id") or "")), None)
def told(): return read(run + "/said")
def said(since=0): return [l[4:] for l in told()[since:].splitlines() if l.startswith("SAY ")]
conf = os.environ["XDG_CONFIG_HOME"] + "/stillwater/speech.conf"
def configure(**k):
    os.makedirs(os.path.dirname(conf), exist_ok=True)
    open(conf + ".new", "w").write("".join(f"{a}={b}\n" for a, b in k.items())); os.replace(conf + ".new", conf)
started = []
def start(*a, **k): p = subprocess.Popen(a, stdin=subprocess.DEVNULL, start_new_session=True, **k); started.append(p); return p
def service():
    p = start("python3", root + "/scripts/probe/speech_service.py", run + "/said.sock", run + "/said")
    until(lambda: os.path.exists(run + "/said.sock")); return p
def probe(app, log):
    p = start(root + "/build/probe/key_probe", "80", stdout=open(log, "w"), env={**os.environ, "PROBE_APP_ID": app})
    until(lambda: app in (front().get("app_id") or "")); return p
def bin(name, text):
    d = os.environ["HOME"] + "/bin"; os.makedirs(d, exist_ok=True)
    open(d + "/" + name, "w").write(text); os.chmod(d + "/" + name, 0o755); return d + "/" + name
PAGE = """<title>Harbour</title><body style="font:20px sans-serif;margin:40px"><h1>The harbour</h1><p>The ferry leaves at noon.</p>
<p><button style="font:20px sans-serif;padding:10px 22px">Buy a ticket</button></p><p><label><input type=checkbox> Window seat</label></p>
<p><input aria-label="Your name" value="Mira"></p><p><input type=password aria-label="Secret" value="hunter2"></p>"""
def chrome():
    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(s): s.send_response(200); s.send_header("Content-Type", "text/html"); s.end_headers(); s.wfile.write(PAGE.encode())
        def log_message(s, *a): pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
    start("google-chrome", f"--user-data-dir={run}/prof", "--no-first-run", "--no-default-browser-check", "--ozone-platform=wayland", "--password-store=basic", f"--app=http://127.0.0.1:{srv.server_port}/",
          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    w = until(lambda: named("chrome-127.0.0.1"), 25); time.sleep(2.5); return w

def reading():
    srv = service()
    if not check("a page is open", chrome(), windows()): return
    speech("read")
    check("the pill says so", until(lambda: "Reading" in speech()), speech())
    done = until(lambda: "reading" not in speech().split("\n")[0], 15)
    s = said(); text = " / ".join(s)
    check("its title first", s and "Harbour" in s[0], s)
    order = [text.find(w) for w in ("The harbour", "The ferry leaves at noon", "Buy a ticket", "Window seat")]
    check("its words, from top to bottom", -1 not in order and order == sorted(order), text)
    check("no password", "hunter2" not in text, text)
    check("said to the end, the pill away", done and "Reading" not in speech(), speech())
    n = len(told()); speech("read"); until(lambda: said(n)); speech("read")
    check("asked again it stops", until(lambda: "CANCEL" in told()[n:].split("SAY", 1)[-1]) and "Reading" not in speech(), (told()[n:], speech()))
    time.sleep(0.5); k = len(told()); time.sleep(0.6); check("and is quiet", len(told()) == k, told()[k:])
    n = len(told()); speech("read"); until(lambda: said(n)); msg("plugin", "reload"); time.sleep(2.5)
    check("a reload keeps it", "program=running" in speech() and len(said(n)) > 3, (speech(), said(n)))
    until(lambda: "reading" not in speech().split("\n")[0], 10)
    msg("plugin", "capture", "hide focused"); time.sleep(0.4); n = len(told()); speech("read"); until(lambda: said(n))
    time.sleep(0.6); check("one hidden from captures isn't read", said(n) and "can't be read" in " ".join(said(n)) and "ferry" not in " ".join(said(n)), said(n))
    msg("plugin", "capture", "show focused")
    # No speech service at all: told once, nothing hangs.
    srv.kill(); srv.wait(); os.unlink(run + "/said.sock"); time.sleep(0.4)
    speech("read"); check("no service: said on a card", until(lambda: "fault" in speech(), 12) and "Reading" not in speech(), speech())
    service(); time.sleep(0.2); n = len(told()); speech("read"); check("there again: it reads again", until(lambda: "The harbour" in " ".join(said(n)), 8), (said(n), speech()))

def reader():
    service()
    subprocess.run("gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress".split(), capture_output=True)
    start("/usr/libexec/at-spi2-registryd", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); time.sleep(0.4)
    configure(rate=20, reader=0)
    key(125, 56, 31)  # Super+Alt+S
    check("Super+Alt+S turns it on", until(lambda: "Screen reader on" in said()), (told(), speech()))
    check("kept in speech.conf", "reader=1" in read(conf) and "rate=20" in read(conf), read(conf))
    check("the speed chosen", "SET self RATE 20" in told(), told())
    if not check("a page is open", chrome(), windows()): return
    def tab(want, what, *keys):
        n = len(told()); key(*(keys or (15,)))
        check(what, until(lambda: re.search(want, " / ".join(said(n))), 5), (said(n), speech()))
        return said(n)
    # The page's tree is there once Chrome has seen that somebody reads.
    for _ in range(12):
        n = len(told()); key(15)
        if until(lambda: "Buy a ticket" in " ".join(said(n)), 1): break
    check("a button, and what it is", re.search(r"Buy a ticket.*button", " / ".join(said(n))), (said(n), speech()))
    tab(r"Window seat.*check ?box.*not checked", "a box that isn't ticked")
    tab(r"(?<!not )checked", "ticked", 57)
    tab(r"Your name.*Mira", "a field and what is in it")
    s = tab(r"Secret|[Pp]assword", "a password field by its name")
    check("never what is in it", "hunter2" not in told(), told())
    k = probe("probe-notes", run + "/keys"); time.sleep(0.6)
    n = len(told()); time.sleep(0.5); check("a program that says nothing: silence", not said(n), said(n)); k.kill()
    n = len(told()); key(125, 56, 31)
    check("Super+Alt+S turns it off", until(lambda: "Screen reader off" in said(n)) and "reader=0" in read(conf), (said(n), read(conf)))
    time.sleep(0.8); n = len(told()); key(15); key(15); time.sleep(0.8); check("then it is silent", not said(n), said(n))
    configure(rate=0, reader=1); check("on by the file, as Settings does it", until(lambda: "Screen reader on" in said(n), 12), speech())

# The palette and Alt+Tab, which are on no accessibility bus: the interface gives the reader their words.
def shell():
    service()
    subprocess.run("gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress".split(), capture_output=True)
    start("/usr/libexec/at-spi2-registryd", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); time.sleep(0.4)
    configure(rate=0, reader=0)
    key(125); until(lambda: "Search" in msg("plugin", "palette") or True); time.sleep(1); key(1); time.sleep(0.8)
    check("the reader off: nothing said", not said(), said())
    key(125, 56, 31); until(lambda: "Screen reader on" in said())
    probe("probe-notes", run + "/keys"); time.sleep(0.4)
    if not check("a page is open", chrome(), windows()): return
    def does(what, want, *presses, never=None):
        n = len(told())
        for p in presses: key(*(p if isinstance(p, tuple) else (p,)))
        ok = until(lambda: said(n) and re.search(want, " / ".join(said(n))), 5); time.sleep(0.4)
        check(what, ok and not (never and re.search(never, " / ".join(said(n)))), (said(n), speech()))
    abc = lambda s: [CODE[c] for c in s]
    does("Super: the palette, and what Enter would take", r"^Command palette\. .*1 of \d", 125)
    does("the open windows are in the empty box", r"probe-notes.*window", 102, 108, 108, 103, 103)
    does("typed: what is found, how many", r"probe-notes.*window, 1 of", *abc("probe"))
    does("Tab: its menu", r"Menu of .*Switch to, 1 of 3", 15)
    does("down in it", r"^Close, 2 of 3", 108)
    does("out of it", r"probe-notes", 1)
    does("cleared", r"window", 1)
    does("nothing has it", r"Nothing found", *abc("qqxzj"))
    does("Escape twice: closed, back in the page", r"Closed\. Harbour", 1, 1)
    does("the page is heard again", r"button|check ?box|Name|name|Secret|link|Harbour", 15, 15)
    # Alt+Tab, Alt held: each step is said once, the apps passed on the way say nothing of their own.
    n = len(told()); msg("realkey", 56, "press"); key(15); time.sleep(0.7)
    s = said(n); check("Alt+Tab: the window, which of how many", len(s) == 1 and re.search(r"probe-notes.*2 of 2", s[0]), s)
    n = len(told()); key(15); time.sleep(0.9)
    s = said(n); check("on to the next, once", len(s) == 1 and re.search(r"Harbour.*1 of 2", s[0]), s)
    n = len(told()); msg("realkey", 56, "release"); time.sleep(0.9)
    s = said(n); check("let go: that window", s and "Harbour" in s[0], s)
    n = len(told()); msg("realkey", 56, "press"); key(15); key(1); msg("realkey", 56, "release"); time.sleep(0.8)
    check("Escape: back where it was", "Harbour" in (said(n) or [""])[-1], said(n))
    # The bar's popouts, while the keyboard is in them.
    does("Super+A: Control and its first control", r"^Control\. .*Display", (125, CODE["a"]))
    does("Tab: the next", r"^More about Display, button", 15, never="Control[.]")
    does("Ctrl+Tab: the next page's name", r"^Display\. ", (29, 15))
    does("Escape: back in the page", r"Closed\. ", 1)
    does("Super+X, a pin", r"on the bar, (on|off)", (125, CODE["x"]), 15)
    does("turned over: only that", r"^(on|off)$", 57)
    key(57); key(1); time.sleep(0.5); msg("plugin", "notify", "test"); time.sleep(0.6)
    does("Super+N: how many, the first", r"^Notifications, 1\. A test notification, Test, ", (125, CODE["n"]))
    key(1); time.sleep(0.5)
    n = len(told()); key(125); until(lambda: said(n)); msg("plugin", "reload"); time.sleep(2.5); k = len(told()); key(15); key(15)
    check("a reload with it open leaves no silence", until(lambda: said(k), 4), (said(n), speech()))

def hears(what, want, act, never=None, secs=5):
    n = len(told()); act()
    ok = until(lambda: re.search(want, " / ".join(said(n))), secs); time.sleep(0.4)
    s = " / ".join(said(n)); check(what, ok and not (never and re.search(never, s)), (said(n), speech())); return said(n)
def press(*keys): return lambda: [key(*(k if isinstance(k, tuple) else (k,))) for k in keys]
def silent(what, act):
    n = len(told()); act(); time.sleep(0.7); check(what, not said(n), said(n))
def word(s): return press(*[CODE[c] for c in s])
def cards():
    service(); configure(rate=0, reader=0); polkit = lambda a: lambda: msg("plugin", "polkit", a)
    silent("the reader off: a card says nothing", polkit("test")); polkit("close")(); time.sleep(0.4)
    key(125, 56, 31); until(lambda: "Screen reader on" in said()); time.sleep(0.3); probe("probe-notes", run + "/keys"); time.sleep(0.4)
    hears("a password asked for: what for, whose", r"^Authentication required\. Authentication is needed to run '/usr/bin/true' as the super user\. Password, User\. Escape: cancel$", polkit("test"))
    silent("typed: nothing said", word("sesame"))
    hears("wrong: said", r"^That didn't work\. Try again\.", polkit("wrong"))
    hears("closed: where one is", r"^Closed\. .*probe-notes|^Closed\. ", polkit("close"))
    hears("a finger wanted", r"Place your right index finger", polkit("finger"))
    hears("missed", r"^Failed to match fingerprint", polkit("finger miss")); polkit("close")(); time.sleep(0.5)
    show = lambda c: lambda: msg("plugin", "overlay", "show", "ask", json.dumps(c))
    hears("a question, and what Enter does", r"^Delete it\? It can't be undone\. Enter: Delete\. Escape: close", show({"title": "Delete it?", "body": "It can't be undone.", "buttons": [{"id": "no", "label": "Keep"}, {"id": "yes", "label": "Delete"}]}))
    msg("plugin", "overlay", "close", "ask"); time.sleep(0.5)
    hears("a list", r"^Which one\? A, 1 of 3", show({"title": "Which one?", "items": [{"id": c, "text": c.upper()} for c in "abc"]}))
    hears("down in it", r"^B, 2 of 3", press(108)); msg("plugin", "overlay", "close", "ask"); time.sleep(0.5)
    # A program that would like to be taken for the system.
    import socket
    c = socket.socket(socket.AF_UNIX); c.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
    ask = json.dumps({"title": "Authentication required", "body": "Type your password.", "input": {"password": True}})
    hears("a program's card: whose it is comes first", r"^Asked for by \S+, not the system\. Authentication required", lambda: c.sendall(f"HELLO probe 0\nOVERLAY_SHOW x {ask}\n".encode()))
    silent("typed there: nothing", word("sesame")); c.close(); time.sleep(0.5)
    hears("the power menu", r"^Power menu\.", lambda: msg("plugin", "session", "menu"))
    hears("its entries", r"^\w[\w ]+, 1 of \d", press(106), never="Power menu"); press(1)()
    check("what was typed is nowhere in it", "sesame" not in told(), told())
def lock():
    log = os.environ["XDG_RUNTIME_DIR"] + "/core.log"
    locked = lambda: read(log).count("session locked") > read(log).count("session unlocked")
    service(); configure(rate=0, reader=0); probe("probe-notes", run + "/keys"); time.sleep(0.4)
    silent("the reader off: the lock says nothing", lambda: (press((125, 38))(), until(locked), time.sleep(1.2)))
    hears("Super+Alt+S there turns it on, and says where one is", r"Locked\. \d+:\d\d.*Password", press((125, 56, 31)))
    check("kept in speech.conf", "reader=1" in read(conf), read(conf))
    silent("typing: nothing said", word("wrongone"))
    hears("wrong: said", r"^(Verifying / )?Incorrect password\. try again", press(28))
    silent("nor what stands in the field after", word("h"))
    hears("taken back: empty", r"^Empty$", press(14))
    hears("Escape: all of it again", r"^Locked\. \d+:\d\d", press(1))
    hears("Caps Lock", r"^Caps Lock is on$", press(58)); hears("and off", r"^Caps Lock is off$", press(58))
    hears("the power key: its menu", r"^Power menu\. Sleep, 1 of 4$", press(116))
    hears("down, down", r"Restart, 3 of 4$", press(108, 108))
    hears("Restart asks again", r"^Press Enter again to restart", press(28))
    hears("out of it", r"^Closed\. Password$", press(1))
    n = len(told()); msg("plugin", "reload"); time.sleep(2.5); k = len(told())
    hears("a reload: it goes on", r"^Locked\. ", press(1))
    silent("no app is heard behind it", lambda: msg("plugin", "speech", "read"))
    n = len(told()); word("right")(); press(28)()
    check("unlocked: said, and the window", until(lambda: re.search(r"Unlocked", " / ".join(said(n)))) and not locked(), (said(n), speech()))
    time.sleep(0.6); n = len(told())
    hears("locked again with the reader on", r"^Locked\. \d+:\d\d.*Password", press((125, 38)), never="Unlocked")
    hears("Super+Alt+S: off", r"^Screen reader off$", press((125, 56, 31)))
    silent("and quiet", press(1)); word("right")(); press(28)()
    check("what was typed is nowhere in it", until(lambda: not locked()) and not re.search("wrongone|SAY.*\\bright\\b", told()), told())

# Somebody speaks (a tone) after half a second, for 0.8 s, waits, speaks again, and is silent then.
MIC = """import math, struct, sys, time
def out(secs, loud):
    for _ in range(int(secs * 50)):
        sys.stdout.buffer.write(b"".join(struct.pack("<h", int(loud * math.sin(i * 0.15))) for i in range(320))); sys.stdout.buffer.flush(); time.sleep(0.018)
out(0.5, 0)
for _ in range(2): out(0.8, 9000); out(1.2, 0)
while True: out(1, 0)
"""
CODE = {c: k for c, k in zip("qwertyuiop", range(16, 26))} | {c: k for c, k in zip("asdfghjkl", range(30, 39))} | {c: k for c, k in zip("zxcvbnm", range(44, 51))} | {" ": 57}
def typed(log, since=0): 
    back = {str(v): k for k, v in CODE.items()} | {"28": "<Enter>", "15": "<Tab>"}
    return "".join(back.get(c, "?") for c in re.findall(r"^key (\d+) down", read(log)[since:], re.M))
def dictating():
    configure(engine="no-such-ears", model=""); p = probe("probe-notes", run + "/mine2"); speech("dictate")
    check("no engine: off again, nothing typed", until(lambda: "dictation off" in speech()) and typed(run + "/mine2") == "", speech()); p.kill()
    until(lambda: not windows())
    open(run + "/mic.py", "w").write(MIC); open(run + "/model.bin", "w").write("model")
    # What it is started with is written down; its words have a line break and a tab in them, which must never be keys.
    exe = bin("ears", f"""#!/bin/sh
echo "$@ $(head -c 4 /proc/self/fd/3)" >>{run}/ears
n=$(wc -l <{run}/ears)
sleep 0.2
[ "$n" -gt 1 ] && printf ' at noon\\n' || printf ' the ferry\\n\\tleaves\\n'
""")
    configure(engine=exe, model=run + "/model.bin", language="en")
    mine = probe("probe-notes", run + "/mine"); time.sleep(0.4)
    speech("dictate")
    check("the pill: listening", until(lambda: "pill Listening" in speech() or re.search("pill.*(Listening|Hearing you)", speech())), speech())
    check("it hears", until(lambda: "hearing" in speech(), 4), speech())
    other = probe("probe-other", run + "/other")
    check("what was said, into the window it was begun in", until(lambda: typed(run + "/mine") == "the ferry leaves at noon", 12), (typed(run + "/mine"), speech(), read(run + "/ears")))
    check("nothing into the one in front", typed(run + "/other") == "" and "probe-other" in front().get("app_id", ""), (typed(run + "/other"), front()))
    check("the engine: model, language, sound", f"-m {run}/model.bin -l en" in read(run + "/ears") and read(run + "/ears").count("RIFF") == 2, read(run + "/ears"))
    mics = lambda: subprocess.run(["pgrep", "-f", run + "/mic.py"], capture_output=True, text=True).stdout.split()
    check("the microphone is on", mics(), speech())
    speech("dictate"); check("asked again: off", until(lambda: "dictation off" in speech() and not mics()), (speech(), mics()))
    # Ended while speaking: that is written still.
    n = len(read(run + "/other")); speech("dictate"); until(lambda: "hearing" in speech(), 5); time.sleep(0.5); speech("stop")
    check("ended in the middle: written still", until(lambda: typed(run + "/other", n) == "at noon", 6), (typed(run + "/other", n), speech()))
    until(lambda: "dictation off" in speech())
    n = len(read(run + "/other")); speech("dictate"); until(lambda: "hearing" in speech(), 5); other.kill()
    check("its window closed: off, nothing elsewhere", until(lambda: "dictation off" in speech() and not mics(), 6) and typed(run + "/mine") == "the ferry leaves at noon", (speech(), typed(run + "/mine")))
    until(lambda: "probe-notes" in (front().get("app_id") or "")); speech("dictate"); until(lambda: mics())
    msg("plugin", "reload"); time.sleep(2)
    check("a reload keeps it", "dictation on" in speech() and mics(), speech())
    lock = start(root + "/build/tools/lock/stillwater-lock")
    check("locked: the microphone is off", until(lambda: "held" in speech() and not mics(), 10), (speech(), mics()))
    n = len(read(run + "/mine")); speech("dictate"); time.sleep(0.6); check("nor can it be begun there", not mics() and "dictation off" in speech(), speech())
    lock.send_signal(signal.SIGKILL)
def real():
    import shutil
    if not shutil.which("speech-dispatcher"): return say("SKIP no Speech Dispatcher here")
    # Its sound goes nowhere, in its own time: a machine that runs tests may have no output at all.
    d = os.environ["XDG_CONFIG_HOME"] + "/speech-dispatcher"; subprocess.run(["cp", "-r", "/etc/speech-dispatcher", d])
    t = read(d + "/speechd.conf"); open(d + "/speechd.conf", "w").write(t + '\nAudioOutputMethod "libao"\n')
    open(os.environ["HOME"] + "/.libao", "w").write("default_driver=null\n")
    r = os.environ["STILLWATER_SPEECH_DIR"] + "/stillwater-reader"
    v = subprocess.run([r, "--voices"], capture_output=True, text=True, timeout=20)
    check("its voices", v.returncode == 0 and re.search(r"\ten", v.stdout) and "speechd:" not in v.stdout, (v.stdout[:200], v.stderr))
    t = time.time(); p = subprocess.run([r, "--say", "The ferry leaves at noon."], capture_output=True, text=True, timeout=30)
    check("it says a sentence to the end", p.returncode == 0, p.stderr); say(f"  ({time.time() - t:.1f} s)")
    chrome(); speech("read")
    check("a window, by the real one", until(lambda: "Reading" in speech()) and until(lambda: "Reading" not in speech() and "fault" not in speech(), 40), speech())

try: {"read": [reading], "reader": [reader], "shell": [shell], "cards": [cards], "lock": [lock], "dictate": [dictating], "real": [real]}[part][0]()
except Exception as e: import traceback; check("the probe", False, traceback.format_exc())
for p in started:
    try: os.killpg(p.pid, signal.SIGKILL)
    except OSError: pass
subprocess.run(["pkill", "-f", run + "/"])
try: os.kill(int(read(os.environ["XDG_RUNTIME_DIR"] + "/speech-dispatcher/pid/speech-dispatcher.pid")), signal.SIGTERM)  # what `real` had started
except (ValueError, OSError): pass
say("finished")
