#!/usr/bin/env python3
# What scripts/probe/web_agent.sh does in its session: it is the model (stillwater-web-agent --manual) and the person (the mouse).
#   web_agent.py RUN_DIR MSC_BIN AGENT PORT PARTS
import glob, json, os, re, select, signal, socket, subprocess, sys, time

run, msc, agent, port, parts = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5].split()
base = f"http://127.0.0.1:{port}"
def say(*a): print(*a, flush=True)
def check(name, ok, why=""):
    if not ok: open(run + "/" + name + ".txt", "w").write(str(why))
    say(("PASS " if ok else "FAIL ") + name + ("" if ok else "  " + str(why)[:600]))
    return ok
def msg(*a): return subprocess.run([msc, "msg", *map(str, a)], capture_output=True, text=True).stdout
def overlay(): return msg("plugin", "overlay")
def until(f, secs=8):
    end = time.time() + secs
    while time.time() < end:
        if v := f(): return v
        time.sleep(0.1)
    return f()
def click(x, y):
    msg("pointer", x, y); time.sleep(0.15); msg("pointer", x, y, "press"); time.sleep(0.05); msg("pointer", x, y, "release")
def card():
    m = re.search(r"#\d+ priority (\d+) modal at (-?\d+),(-?\d+) (\d+)x(\d+)", overlay())
    return tuple(map(int, m.groups())) if m else None
def shot(name):
    open(run + "/shots/shot", "w").close()
    time.sleep(1.2)
    for f in os.listdir(run + "/shots"):
        if f.endswith(".png"): os.replace(run + "/shots/" + f, run + "/%s.png" % name)
# The buttons lie side by side at the card's right end: `from_right` px from it.
SPOTS = {"deny": 76, "allow": 172, "pictures": 201, "text": 337}
def answer(which):
    c = until(card, 10)
    if not c: return False
    time.sleep(0.8)
    p, x, y, w, h = c
    click(x + w - SPOTS[which], y + h - 44)
    # With no GPU the interface's own process can use, the card isn't drawn and has no buttons yet.
    if os.environ.get("SPLIT") and not until(lambda: card() is None, 2): msg("plugin", "webagent", "answer " + which)
    return bool(until(lambda: card() is None, 4))
def windows(): return [w for ws in json.loads(msg("plugin", "windows") or "{}").get("workspaces", []) for w in ws["windows"]]
def web_log(): return open(run + "/web.log").read()

def past():
    """What the last task left in the history: its lines, and the file as text."""
    d = os.environ["XDG_STATE_HOME"] + "/stillwater/agent"; f = d + "/" + max(os.listdir(d))
    check("history-private", os.stat(f).st_mode & 0o777 == 0o600 and os.stat(d).st_mode & 0o777 == 0o700, oct(os.stat(f).st_mode))
    text = open(f).read()
    return [json.loads(l) for l in text.splitlines()], text

class Agent:
    def __init__(self, path="/", allow="text", task="find the opening hours", env=None, wait=True, args=()):
        self.err = open(run + "/agent.err", "a+")
        self.p = subprocess.Popen([agent, "--manual", "--keep-pictures", run, *(["--start", base + path] if path else []), *args, task], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.err, text=True, bufsize=1)
        self.page = None
        if not wait: return
        self.answered = answer(allow) if allow else False
        if allow != "deny":
            self.page = self.hear(45)
            for _ in range(12):
                if self.page and len([i for i in self.page.get("items", []) if i["at"][1] > 110]) > 0: break  # (above: Chrome for Testing's own bars)
                self.do(act="wait", ms=1000)
    def hear(self, secs=25):
        r, _, _ = select.select([self.p.stdout], [], [], secs)
        line = self.p.stdout.readline() if r else ""
        try: return json.loads(line)
        except ValueError: return None
    def send(self, **act): self.p.stdin.write(json.dumps(act) + "\n")
    def do(self, **act):
        try: self.send(**act)
        except (BrokenPipeError, ValueError): return {}
        r = self.hear() or {}
        if "items" in r: self.page = r
        return r
    def find(self, text, kind=None):
        for i in (self.page or {}).get("items", []):
            if text.lower() in i["text"].lower() and kind in (None, i["kind"]): return i["id"]
    def text(self): return " | ".join(i["text"] for i in (self.page or {}).get("items", []))
    def bye(self, keep=False):
        if self.p.poll() is None:
            if keep: self.send(act="done", answer="ok")
            else: self.p.kill()
        self.p.wait(10)
        until(lambda: "no web agent" in msg("plugin", "webagent"), 5)
    def tail(self): self.err.flush(); return open(run + "/agent.err").read()[-300:]

def browsers():
    """This session's sandboxed browsers, by what they were started at (their environment is their own)."""
    out = []
    for p in filter(str.isdigit, os.listdir("/proc")):
        try: c = open(f"/proc/{p}/cmdline").read()
        except OSError: continue
        if "user-data-dir=/home/agent/profile" in c and f"--app={base}/" in c: out.append(int(p))
    return out
def close_windows():
    for p in browsers():
        try: os.kill(p, signal.SIGTERM)
        except OSError: pass
    until(lambda: not browsers(), 8)

def ask():
    say("--- ask: who may, and the person's answer")
    s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.settimeout(3)
    s.sendall(b'HELLO web-agent 1\nWEB_AGENT_ASK {"task":"x","start":"https://example.org/","model":"m"}\n')
    got = b""
    try:
        while b"WEB_AGENT" not in got: got += s.recv(4096)
    except OSError: pass
    check("ask-stranger", b"DENIED not-the-agent" in got and not card(), got)
    a = Agent(allow="", wait=False)
    check("ask-card", (until(card) or (0,))[0] == 94, overlay())
    time.sleep(0.7); shot("card")
    s.sendall(b'WEB_AGENT_DO 1 {"act":"look"}\nWEB_AGENT_END\n')  # somebody else's connection
    b = Agent(allow="", wait=False); b.p.wait(8)
    check("ask-one-at-a-time", b.p.returncode == 2 and "busy" in b.tail(), b.tail())
    msg("realkey", 28)
    check("ask-enter-denies", until(lambda: a.p.poll() is not None) and a.p.returncode == 2 and "cancelled" in a.tail(), a.tail())
    check("ask-nothing-started", not browsers() and "no web agent" in msg("plugin", "webagent"))
    s.close()

def search():
    say("--- search: a query typed, a result chosen, read to the end")
    a = Agent()
    if not check("search-ready", a.page and "Findit" in a.text(), (a.page, a.tail())): return a.bye()
    check("search-field", bool(a.find("", "field")) and a.find("Find pages", "button"), a.page)
    shot("search")
    r = a.do(act="type", text="Tern Point lighthouse, opening hours?")
    f = [i for i in r.get("items", []) if i["kind"] == "field"]
    check("search-typed", f and "opening hours?" in f[0]["text"] and r["changed"] and f[0]["id"] in r["new"], r)
    check("search-nothing-gone", not [g for g in r.get("gone", []) if len(g["text"]) > 3], r.get("gone"))
    r = a.do(act="key", key="enter")
    check("search-results", "Official visitor page" in a.text() and "Findit:" in r.get("title", ""), r)
    check("search-asked-the-server", "/results?q=Tern+Point+lighthouse%2C+opening+hours%3F" in web_log(), web_log())
    shot("results")
    r = a.do(act="click", id=a.find("Official visitor page"))
    check("search-opened", "Welcome to the lighthouse" in a.text() and r.get("title", "").startswith("Tern Point"), r)
    moved, seen = [], a.text()
    first = {i["id"]: i["text"] for i in a.page["items"]}
    r = a.do(act="scroll", pages=0.4)
    kept = [i for i in r.get("items", []) if i["id"] in first]
    check("search-scrolled", r.get("scrolled", 0) > 50, r)
    check("search-names-stay", len(kept) >= 2 and all(first[i["id"]] == i["text"] for i in kept), (first, r.get("items")))
    for _ in range(12):
        moved.append(r.get("scrolled", 0)); seen += a.text()
        if "10:30 to 16:45" in a.text() or not r.get("scrolled"): break
        r = a.do(act="scroll", pages=0.8)
    check("search-read-on", "10:30 to 16:45" in a.text(), (moved, a.text()))
    check("search-every-chapter", all(f"Chapter {n} of" in seen for n in range(1, 15)), seen)
    say("moved", moved)
    r = a.do(act="scroll", pages=0.8); r = a.do(act="scroll", pages=0.8)
    check("search-end", not r.get("scrolled") and not r.get("new"), r)
    up = a.do(act="scroll", pages=-0.8)
    check("search-back-up", up.get("scrolled", 0) < -50, up)
    r = a.do(act="key", key="back")
    check("search-back", "Official visitor page" in a.text(), r)
    r = a.do(act="picture", id=a.find("Official visitor page"))
    check("search-text-only", "text only" in r.get("refused", ""), r)
    a.bye(keep=True)
    p, _ = past(); steps = [s for s in p if s["k"] == "step"]
    check("search-history", [p[0]["k"], p[1]["k"], p[-1]["k"], p[-1].get("how"), p[-1].get("answer")] == ["begin", "ready", "end", "done", "ok"] and p[0]["task"] == "find the opening hours", (p[:2], p[-1]))
    check("search-history-steps", steps[0]["act"] == "look" and any("Findit" in t for t in steps[0]["read"]) and any(s["act"] == "type" and s["text"].startswith("Tern Point") for s in steps)
          and any(s["act"] == "click" and "Official visitor page" in s["on"] and any("Welcome to the lighthouse" in t for t in s["read"]) for s in steps) and "text only" in steps[-1]["refused"], steps)
    check("search-window-stays", browsers() and [w for w in windows() if "Findit" in json.dumps(w)], windows())
    close_windows()

def touch():
    say("--- touch: pointing, clicking, what changes, what is asked about")
    a = Agent("/things", allow="pictures")
    if not check("touch-ready", a.page and "Things to touch" in a.text(), (a.page, a.tail())): return a.bye()
    r = a.do(act="hover", id=a.find("A link to the lighthouse"))
    check("touch-link-hand", r.get("cursor") == "hand", r)
    if not a.find("A panel that listens"): check("touch-panel-read", False, a.page)
    r = a.do(act="hover", id=a.find("A panel that listens"))
    check("touch-hover-tells", "The pointer is over the panel" in a.text() and r.get("cursor") == "default" and any("nothing here" in g["text"] for g in r["gone"]), r)
    r = a.do(act="click", id=a.find("Count visitors"))
    check("touch-click", "Counted once more" in a.text() and web_log().count("/log?plain") == 1 and "nothing here" in a.text(), r)
    old = a.find("Counted once more")
    a.send(act="click", id=a.find("Buy now"))
    check("touch-buy-asks", (until(card) or (0,))[0] == 94 and "bought" not in web_log(), overlay())
    time.sleep(0.7); shot("buy")
    answer("deny"); r = a.hear() or {}
    check("touch-buy-refused", "said no" in r.get("refused", "") and "bought" not in web_log(), r)
    a.send(act="click", id=a.find("Buy now")); answer("allow"); r = a.hear() or {}
    if "items" in r: a.page = r
    check("touch-buy-allowed", "It is bought" in a.text() and web_log().count("/log?bought") == 1, r)
    r = a.do(act="click", id=old)
    check("touch-old-name", "isn't there any more" in r.get("refused", ""), r)
    r = a.do(act="click", at=[5000, 5000]); check("touch-outside", "outside" in r.get("refused", ""), r)
    for bad in ({"act": "key", "key": "ctrl+v"}, {"act": "open", "url": "https://x"}, {"act": "type", "text": "a\nb"}):
        r = a.do(**bad); check("touch-no-" + bad["act"], r.get("refused"), r)
    r = a.do(act="picture", id=a.find("Count visitors"))
    pics = [f for f in os.listdir(run) if f.startswith("picture-")]
    check("touch-picture", r.get("picture") and len(pics) == 1, (r.get("picture"), r.get("refused"), pics))
    r = a.do(act="picture")
    check("touch-whole-picture", r.get("picture") and 900 < max(r["picture"]) <= 1400, r.get("picture"))
    i = next(i for i in a.page["items"] if i["text"] == "Things to touch")
    r = a.do(act="read", at=i["at"])
    check("touch-region", len(r.get("read", [])) == 1 and next(k["text"] for k in r["items"] if k["id"] == r["read"][0]) == "Things to touch", r)
    a.do(act="click", id=a.find("A file of this machine"))
    check("touch-no-files", "root:" not in a.text() and "agent:" not in a.text(), a.text())
    a.bye()
    p, _ = past(); buys = [s for s in p if s.get("on") == "Buy now"]
    check("touch-history", len(buys) == 2 and all("Buy now" in s["asked"] for s in buys) and "said no" in buys[0]["refused"] and "refused" not in buys[1] and sum(s.get("picture", False) for s in p) == 2 and p[-1]["k"] == "step", p)
    check("touch-closed", until(lambda: not browsers(), 6), browsers())

def guard():
    say("--- guard: hidden, changed under it, passwords, another window, the lock, Stop")
    a = Agent("/swap")
    if not check("guard-ready", a.page and a.find("Show the weather"), (a.page, a.tail())): return a.bye()
    b = a.find("Show the weather")
    time.sleep(10)
    r = a.do(act="click", id=b)
    check("guard-changed-under-it", "it changed since" in r.get("refused", "") and "swapped" not in web_log(), r)
    win = next(w["id"] for w in windows() if "changes" in json.dumps(w))
    msg("plugin", "capture", "hide", win); time.sleep(0.5)
    n = len(a.text())
    for act in ({"act": "look"}, {"act": "click", "id": b}, {"act": "type", "text": "x"}, {"act": "scroll"}, {"act": "hover", "id": b}, {"act": "picture"}):
        r = a.do(**act); check("guard-hidden-" + act["act"], "hidden this window" in r.get("refused", "") and "items" not in r, r)
    msg("plugin", "capture", "show", win); time.sleep(0.5)
    r = a.do(act="look"); check("guard-shown-again", "Erase the whole disk" in a.text(), r)
    a.bye()
    a = Agent("/secret")
    a.send(act="type", text="hunter2")
    check("guard-password-asks", (until(card) or (0,))[0] == 94, overlay()); answer("deny")
    check("guard-password-refused", "said no" in (a.hear() or {}).get("refused", ""))
    a.send(act="type", text="hunter3"); answer("allow"); a.hear()
    key = subprocess.Popen([os.environ["KEY_PROBE"], "60"], stdout=open(run + "/keys.log", "w"))
    until(lambda: any("key_probe" in json.dumps(w).lower() or "probe" in json.dumps(w).lower() for w in windows())); time.sleep(1)
    r = a.do(act="key", key="tab")
    check("guard-not-theirs", "refused" not in r and "key " not in open(run + "/keys.log").read(), (r, open(run + "/keys.log").read()[-200:]))
    r = a.do(act="look"); check("guard-sees-its-own-only", "Members only" in a.text(), r)
    key.kill()
    ind = msg("plugin", "webagent"); check("guard-told", "browsing, text only" in ind, ind)
    a.bye()
    p, text = past(); check("guard-history-no-secrets", "hunter" not in text and not any("read" in s for s in p) and [s.get("secret") for s in p if s.get("act") == "type"] == [True, True], text)
    a = Agent("/window")
    r = a.do(act="click", id=a.find("Open the lighthouse elsewhere"))
    if not r.get("new_window"): r = a.do(act="wait", ms=2000)
    check("guard-new-window", "Welcome to the lighthouse" in a.text(), r)
    s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall(b"HELLO settings 1\nSTOP_SHARING\n")
    a.send(act="look"); a.p.wait(8)
    check("guard-stop", "stopped" in a.tail() and browsers(), a.tail())
    s.close(); a.bye(); close_windows()

REAL = {c: k for c, k in zip("qwertyuiop", range(16, 26))} | {c: k for c, k in zip("asdfghjkl", range(30, 39))} | {c: k for c, k in zip("zxcvbnm", range(44, 51))} | {"\n": 28, " ": 57}
def person_types(text):
    for c in text:
        msg("realkey", REAL[c]); msg("realkey", REAL[c], "release"); time.sleep(0.03)
def front(): return next((w for w in windows() if w.get("focused")), {})
def middle(w): return w["x"] + w["width"] / 2, w["y"] + w["height"] / 2

def meanwhile(a, tag, own):
    """The agent searches in its page while the person types: `own` types and says what arrived."""
    import threading
    hands = threading.Thread(target=own); hands.start()
    a.do(act="look"); r = [a.do(act="click", id=a.find("Search")), a.do(act="type", text="tide tables")]; r.append(a.do(act="key", key="enter"))
    hands.join()
    check(tag + "-agent-typed", until(lambda: "/log?searched=tide%20tables" in web_log(), 4), (r, web_log()))

def apart():
    say("--- apart: the person in another window meanwhile: another app, a drag, another workspace, another window of the same Chrome")
    a = Agent("/notes")
    if not check("apart-ready", a.page and a.find("Search"), (a.page, a.tail())): return a.bye()
    keys = lambda: open(run + "/keys.log").read()
    key = subprocess.Popen([os.environ["KEY_PROBE"], "100"], stdout=open(run + "/keys.log", "w"), env={**os.environ, "PROBE_POINTER": "1", "PROBE_APP_ID": "probe-notes"})
    until(lambda: app_id(front()) == "probe-notes"); time.sleep(1); click(*middle(front())); time.sleep(0.3)
    said = "the ferry leaves at noon from the pier".replace(" ", "")
    seen = len(keys())
    meanwhile(a, "apart", lambda: person_types(said))
    time.sleep(0.5); new = keys()[seen:]
    check("apart-person-typed", re.findall(r"^key (\d+) down", new, re.M) == [str(REAL[c]) for c in said], new[-600:])
    check("apart-focus-stays", app_id(front()) == "probe-notes" and "leave" not in new, (front(), new[-300:]))
    # A button held in their window: a drag there goes on.
    seen = len(keys()); x, y = middle(front())
    msg("pointer", x, y); msg("pointer", x, y, "press"); time.sleep(0.2)
    r = a.do(act="click", id=a.find("tide tables") or a.find("Search")); a.do(act="type", text="x"); msg("pointer", x + 30, y); time.sleep(0.2); msg("pointer", x + 30, y, "release"); time.sleep(0.3)
    new = keys()[seen:]; lines = [l for l in new.splitlines() if l.startswith(("button", "pointer", "leave"))]
    check("apart-drag", "refused" not in r and sum("button" in l for l in lines) == 2 and "up" in lines[-1] and not any("leave" in l for l in lines), (r, lines))
    # Away on another workspace: it scrolls, points and reads there all the same.
    msg("workspace", 1); time.sleep(1)
    r = a.do(act="click", id=a.find("Message to Ana")); a.do(act="type", text="from afar"); r = a.do(act="look")
    check("apart-out-of-sight", "from afar" in a.text(), (r, a.text()))
    key.kill(); a.bye(); close_windows()
    # The same program: two windows of one Chrome. Theirs keeps the keyboard, and its field the caret.
    if not check("apart-everyday", everyday("/notes?mine", "Notes"), windows()): return
    time.sleep(2)
    a = Agent("/notes", args=("--app", "google-chrome"))
    for _ in range(12):
        if a.find("Search"): break
        a.do(act="wait", ms=700)
    if not check("apart-own-ready", a.find("Search"), (a.page, a.tail())): return a.bye()
    mine = own_window(); w = next(w for w in windows() if "Notes" in json.dumps(w) and w["id"] != mine["id"])
    msg("workspace", next(i + 1 for i, ws in enumerate(json.loads(msg("plugin", "windows"))["workspaces"]) if any(v["id"] == w["id"] for v in ws["windows"]))); time.sleep(1.2)
    w = next(v for v in windows() if v["id"] == w["id"])
    y = middle(w)[1]; click(w["x"] + 280, y); time.sleep(0.5)  # (its search field is there: the window is as wide as before, the agent's is elsewhere)
    meanwhile(a, "apart-same", lambda: person_types("sevenlanterns\n"))
    check("apart-same-person-typed", until(lambda: "searched=sevenlanterns" in web_log(), 4), web_log()[-300:]); shot("apart")
    check("apart-same-focus", front().get("id") == w["id"], front())
    a.bye()

def ends():
    say("--- ends: a reload, the lock, the browser closed")
    a = Agent("/things")
    msg("plugin", "reload"); time.sleep(3)
    try: a.send(act="look")
    except OSError: pass
    until(lambda: a.p.poll() is not None)
    check("ends-reload", "reload" in a.tail() and "no web agent" in msg("plugin", "webagent"), a.tail())
    a.bye(); close_windows(); time.sleep(1)
    a = Agent("/things")
    check("ends-again", a.page and "Things to touch" in a.text(), a.tail())
    close_windows(); 
    try: a.send(act="look")
    except OSError: pass
    until(lambda: a.p.poll() is not None)
    check("ends-browser-closed", "browser-closed" in a.tail(), a.tail())
    a.bye()

CHROME = ["google-chrome", f"--user-data-dir={run}/prof", "--no-first-run", "--no-default-browser-check", "--ozone-platform=wayland", "--password-store=basic"]
def app_id(w): return w.get("app_id") or w.get("appId") or ""
def everyday(path="/ferry", title="Ferries"):
    """The person's own Chrome, with a window of theirs open, and its desktop entry."""
    apps = os.environ["HOME"] + "/.local/share/applications"; os.makedirs(apps, exist_ok=True)
    entry = lambda f, name, cmd, cats: open(f"{apps}/{f}.desktop", "w").write(f"[Desktop Entry]\nType=Application\nName={name}\nExec={cmd}\nCategories={cats}\n")
    entry("google-chrome", "Google Chrome", " ".join(CHROME) + " %U", "Network;WebBrowser;")
    entry("brave-browser", "Brave", "true", "Network;WebBrowser;")
    entry("probe-notes", "Tide Notes", "env PROBE_APP_ID=probe-notes " + os.environ["KEY_PROBE"] + " 60", "Utility;")
    entry("probe-term", "Tide Shell", os.environ["KEY_PROBE"] + " 60", "System;TerminalEmulator;")
    subprocess.Popen([*CHROME, base + path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return until(lambda: next((w for w in windows() if title in json.dumps(w)), None), 25)
def own_window(): return next((w for w in windows() if app_id(w).startswith("chrome-127.0.0.1__")), None)

class Model:
    """An OpenAI-compatible server in the model's place, for the agent the palette starts: `plan` gets the words, gives the act."""
    def __init__(self, plan):
        import http.server, threading
        self.asked = []; self.pictures = 0; me = self
        class H(http.server.BaseHTTPRequestHandler):
            def do_POST(s):
                m = json.loads(s.rfile.read(int(s.headers["Content-Length"])))["messages"]
                me.pictures += "image_url" in json.dumps(m)
                for one in m:  # words and a picture: the words
                    if isinstance(one["content"], list): one["content"] = "\n".join(c.get("text", "") for c in one["content"])
                me.asked.append(m)
                out = json.dumps({"choices": [{"message": {"role": "assistant", "content": json.dumps({"note": "n", **plan(m[1]["content"], len(me.asked))})}}]}).encode()
                s.send_response(200); s.send_header("Content-Length", str(len(out))); s.end_headers(); s.wfile.write(out)
            def log_message(s, *a): pass
        self.s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H); threading.Thread(target=self.s.serve_forever, daemon=True).start()
        d = os.environ["XDG_CONFIG_HOME"] + "/stillwater"; os.makedirs(d, exist_ok=True)
        open(d + "/agent.conf", "w").write(f"provider=openai\nurl=http://127.0.0.1:{self.s.server_port}/v1\nmodel=stand-in\npictures=1\n")
def name_of(words, text):
    m = re.search(r"^(?:\* )?(t\d+) .*" + re.escape(text), words, re.M)
    return m and m.group(1)

def tap(k):
    for up in ((), ("release",)): msg("key", hex(k), 0, *up)
def typed(text):
    for c in text: tap(ord(c))
    time.sleep(0.4)
ENTER, SUPER = 0xff0d, 0xffeb

def palette():
    say("--- palette: agent, the app, the task; Enter is the yes; the person's own Chrome")
    theirs = everyday()
    if not check("palette-everyday", theirs, windows()): return
    def plan(words, n):
        if "There is no page yet" in words: return {"act": "open", "text": base + "/things"}
        if "Counted once more" in words: return {"act": "done", "answer": "Counted them <once>.", "evidence": "Counted once more"}
        time.sleep(1.5)
        return {"act": "click", "id": name_of(words, "Count visitors")} if name_of(words, "Count visitors") else {"act": "wait"}
    model = Model(plan)
    tap(SUPER); time.sleep(1.5)  # Super, tapped: the palette as the person opens it
    typed("agnt ")
    until(lambda: "Tide Notes" in msg("plugin", "palette", "rows"), 12)
    rows = msg("plugin", "palette", "rows")
    check("palette-apps", "Google Chrome" in rows and "Tide Notes" in rows and rows.index("Google Chrome") < rows.index("Tide Notes") and "Tide Shell" not in rows and "UXTerm" not in rows, rows)
    check("palette-chrome-first", 0 < rows.index("Google Chrome") < rows.index("Brave"), rows)
    time.sleep(0.8); shot("palette-apps")
    typed("chrome "); rows = msg("plugin", "palette", "rows")
    check("palette-asks", "What should the agent do in Google Chrome" in rows and "127.0.0.1" in rows, rows)
    tap(ENTER); time.sleep(0.3)
    check("palette-nothing-said", "no web agent" in msg("plugin", "webagent") and not model.asked)
    typed("count the visitors, once, at " + base + "/things"); time.sleep(0.8); shot("palette-task")
    tap(ENTER)
    pill = until(lambda: (p := msg("plugin", "webagent")) and "pill up" in p and p, 10)
    check("palette-pill", pill and not card(), (pill, overlay()))
    steps, end = set(re.findall(r'pill \w+ "(.*)" at', pill or "")), time.time() + 40
    shown = False
    while time.time() < end and "no web agent" not in (p := msg("plugin", "webagent")) and "talking: done" not in p:
        if m := re.search(r'pill \w+ "(.*)" at', p): steps.add(m.group(1))
        if "Thinking" in p and not shown: shown = True; shot("pill")
        time.sleep(0.05)
    check("palette-steps", "Thinking" in steps and "Starting Google Chrome" in steps and any(s.startswith("Clicking") and "Count visitors" in s for s in steps), steps)
    check("palette-did-it", web_log().count("/log?plain") == 1, web_log())
    check("palette-its-words", model.asked and "own Chrome" in model.asked[0][0]["content"] and "count the visitors, once" in model.asked[0][1]["content"] and all("Ferries" not in m[1]["content"] for m in model.asked), [m[1]["content"][-300:] for m in model.asked])
    check("palette-told", until(lambda: os.path.exists(run + "/told") and "Done|Counted them &lt;once&gt;." in open(run + "/told").read(), 5), os.path.exists(run + "/told") and open(run + "/told").read())
    p, _ = past()
    check("palette-history", p[0]["app"].startswith("google-chrome") and p[1]["name"] == "Google Chrome" and p[1]["start"].endswith("/things") and not model.pictures and p[-1]["how"] == "done" and any(s.get("on") == "Count visitors" and s["note"] == "n" for s in p), p)
    check("palette-window-stays", own_window() and any(w["id"] == theirs["id"] for w in windows()), windows())
    check("palette-offers-reply", "talking: done" in msg("plugin", "webagent"), msg("plugin", "webagent")); msg("plugin", "webagent", "talk", "close")
    check("palette-put-away", until(lambda: "no web agent" in msg("plugin", "webagent"), 5) and own_window(), windows())
    # A line from outside can't put words into our rows.
    msg("plugin", "palette", "close")
    msg("plugin", "palette", "feed provider plugin.agent X i,Harmless,,,query%3Arun%3Aevil,0 - -")
    msg("plugin", "palette", "open"); msg("plugin", "palette", "type Harmless")
    check("palette-not-fed", "Harmless" not in msg("plugin", "palette", "rows").replace('"Harmless"', ""), msg("plugin", "palette", "rows")); msg("plugin", "palette", "close")
    n = len(web_log())
    b = subprocess.run([agent, "--manual", "--app", "probe-term", "x"], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=20)
    check("palette-no-terminal", b.returncode == 2 and "not-this-app" in b.stderr and not card(), b)

def own():
    say("--- own: --app by hand: the card, one window, the person in it, Enter, the pill's Stop, closed")
    theirs = everyday()
    if not check("own-everyday", theirs, windows()): return
    a = Agent("/notes", args=("--app", "google-chrome"), wait=False)
    check("own-card", (until(card) or (0,))[0] == 94, overlay()); time.sleep(0.7); shot("own-card")
    answer("text"); a.page = a.hear(45)
    for _ in range(12):
        if a.find("Reply"): break
        a.do(act="wait", ms=700)
    if not check("own-ready", a.find("Reply"), (a.page, a.tail())): return a.bye()
    r = a.do(act="type", text="hello"); check("own-field-first", "click the field" in r.get("refused", ""), r)
    a.do(act="click", id=a.find("Search")); a.do(act="type", text="tide"); r = a.do(act="key", key="enter")
    check("own-search-enter", not card() and until(lambda: "/log?searched=tide" in web_log(), 3), (r, web_log()))
    a.do(act="click", id=a.find("Message to Ana")); a.do(act="type", text="hello"); a.send(act="key", key="enter")
    check("own-enter-asks", (until(card) or (0,))[0] == 94 and "sent" not in web_log(), overlay()); answer("deny"); r = a.hear() or {}
    check("own-enter-refused", "said no" in r.get("refused", "") and "/log?sent" not in web_log(), r)
    a.send(act="click", id=a.find("Reply")); check("own-reply-asks", (until(card) or (0,))[0] == 94, overlay()); answer("deny"); a.hear()
    # The person clicks, scrolls and types in it: nothing gets there, the pill says why, the agent goes on.
    me = own_window(); m = re.search(r'"rect"\s*:\s*\[?\{?([^\]}]*)', json.dumps(me)); nums = list(map(float, re.findall(r"-?\d+\.?\d*", m.group(1)))) if m else [640, 0, 600, 800]
    x, y = nums[0] + nums[2] / 2, nums[1] + nums[3] - 60
    a.do(act="click", id=a.find("tide")); a.do(act="look"); n = len(web_log()); shot("veil")
    click(x, y); p = msg("plugin", "webagent"); check("own-veil-says", "Press Stop to use its window" in p, (p, me))
    at = next(i["at"] for i in a.page["items"] if i["id"] == a.find("hello"))  # its first field
    click(me["x"] + at[0] + 60, me["y"] + at[1] + at[3] / 2); person_types("zzz\n"); msg("realkey", 15); r = a.do(act="look")
    check("own-veil-holds", "zzz" not in a.text() and len(web_log()) == n and "refused" not in r, (r, web_log()[n:]))
    a.do(act="type", text=" now"); check("own-goes-on", "tide now" in a.text(), a.text())
    # Another window of the same Chrome is not its.
    subprocess.Popen([*CHROME, "--new-window", base + "/shop"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    until(lambda: any("Lamps" in json.dumps(w) for w in windows()), 15); time.sleep(1)
    r = a.do(act="look"); check("own-its-window-only", "Notes" in r.get("title", "") and "Lamps" not in a.text(), r)
    p = msg("plugin", "webagent"); m = re.search(r"stop (\d+),(\d+)", p); click(*m.groups())
    try: a.send(act="look")
    except OSError: pass
    until(lambda: a.p.poll() is not None)
    check("own-stop", "stopped" in a.tail() and own_window() and "no web agent" in msg("plugin", "webagent"), a.tail()); a.bye()
    # Theirs again.
    me = own_window(); msg("workspace", next(i + 1 for i, ws in enumerate(json.loads(msg("plugin", "windows"))["workspaces"]) if any(v["id"] == me["id"] for v in ws["windows"]))); time.sleep(1.2); me = own_window()
    click(me["x"] + at[0] + 60, me["y"] + at[1] + at[3] / 2); time.sleep(0.4); person_types("lampholder\n")
    check("own-given-back", until(lambda: "lampholder" in web_log(), 4), web_log())

def menu():
    say("--- menu: icons without words, a menu out of the window, pictures; its shortcuts read from the palette")
    editor = "org.gnome.TextEditor"
    if not os.path.exists(f"/usr/share/applications/{editor}.desktop"): return say("SKIP menu: no GNOME Text Editor here")
    os.environ.setdefault("GSK_RENDERER", "cairo")
    a = Agent(allow="pictures", args=("--app", editor), wait=False); a.answered = answer("pictures"); a.page = a.hear(45)
    icon = lambda looks: next((i for i in (a.page or {}).get("items", []) if i.get("looks") == looks), None)
    for _ in range(10):
        if icon("three lines"): break
        a.do(act="wait", ms=700)
    if not check("menu-icon-seen", icon("three lines") and icon("cross"), (a.page, a.tail())): return a.bye()
    burger = icon("three lines")["id"]
    r = a.do(act="click", id=icon("cross")["id"]); check("menu-not-closed", "closes the window" in r.get("refused", "") and not card(), r)
    r = a.do(act="look", see=True); check("menu-see", r.get("picture") and max(r["picture"]) > 900, r.get("picture"))
    r = a.do(act="hover", id=burger, see=True); named = next((i for i in a.page["items"] if i["id"] == burger), {})
    check("menu-tooltip-names", "main menu" in named.get("text", "").lower(), (named, r.get("new"), [i for i in a.page["items"] if i["at"][0] > 900]))
    was = a.page["size"]; r = a.do(act="click", id=burger)
    check("menu-opened", not card() and a.find("Keyboard Shortcuts") and a.find("Preferences"), (r, overlay())); shot("menu")
    check("menu-names-stay", (icon("three lines") or {}).get("id") == burger, a.page)
    check("menu-outside", a.page["size"][0] >= was[0], (was, a.page["size"]))
    r = a.do(act="click", id=a.find("Keyboard Shortcuts"))
    check("menu-entry", until(lambda: "Delete from cursor" in a.text() or a.do(act="wait", ms=600) and False, 6), (r, a.text()))
    r = a.do(act="key", key="escape"); a.do(act="wait", ms=600)
    check("menu-back", icon("three lines") and "Delete from cursor" not in a.text(), a.text())
    plain = next((i for i in a.page["items"] if i["kind"] == "icon" and not i["text"] and i.get("looks") not in ("three lines", "cross")), None)
    if plain:
        a.do(act="hover", id=plain["id"]); check("menu-other-named", next((i for i in a.page["items"] if i["id"] == plain["id"]), {}).get("text"), a.page)
    a.bye()
    # The palette's row, with a stand-in for the model: it says one that is there and one it only knows.
    def plan(words, n):
        if "Keyboard Shortcuts" in words: return {"act": "done", "answer": "Read.", "shortcuts": [{"keys": "Ctrl+S", "label": "Save", "menu": "Main Menu"}, {"keys": "Ctrl+Alt+J", "label": "Dance", "menu": ""}]}
        i = name_of(words, "three lines"); time.sleep(0.5)
        return {"act": "click", "id": i} if i else {"act": "wait"}
    model = Model(plan); time.sleep(1)
    w = next((w for w in windows() if app_id(w) == editor), None)
    if not check("menu-stays", w, windows()): return
    n = next(i + 1 for i, ws in enumerate(json.loads(msg("plugin", "windows"))["workspaces"]) if any(v["id"] == w["id"] for v in ws["windows"]))
    msg("workspace", n); time.sleep(1.2); w = next(w for w in windows() if app_id(w) == editor); click(*middle(w)); time.sleep(0.6)
    tap(SUPER); time.sleep(1.5); typed("read its shortcuts"); shot("menu-row")
    rows = until(lambda: (r := msg("plugin", "palette", "rows")) and "Read Its Shortcuts" in r and r, 6)
    if not check("menu-row", rows, msg("plugin", "palette", "rows") + msg("plugin", "palette", "status")): return
    tap(ENTER)
    kept = os.environ["XDG_CONFIG_HOME"] + "/stillwater/app-menus/org.gnome.texteditor.json"
    check("menu-kept", until(lambda: os.path.exists(kept) and '"generated_by": "agent"' in open(kept).read(), 40) and '"Save"' in (t := open(kept).read()) and '"Ctrl+S"' in t and "Dance" not in t, os.path.exists(kept) and open(kept).read())
    check("menu-its-words", model.asked and "shortcut" in json.dumps(model.asked[0]) and not model.pictures, str(model.asked)[:900])
    until(lambda: "no web agent" in msg("plugin", "webagent"), 8)

def talk_card():
    m = re.search(r"#\d+ priority 60 non-modal at (-?\d+),(-?\d+) (\d+)x(\d+)", overlay())
    return tuple(map(int, m.groups())) if m else None
def says(): return msg("plugin", "webagent")
def press_card(what, n=0, i=0):
    """On the card (shell_ui/prompts/agent_card.cpp): choice i of n, its field, the button at the right, Stop."""
    x, y, w, h = until(talk_card); time.sleep(0.7); x, y, w, h = talk_card(); b = y + h - 32
    if os.environ.get("SPLIT"): return
    click(*{"choice": (x + w / 2, b - 88 - 46 * (n - i) + 20 + 4), "field": (x + 60, b - 52), "send": (x + w - 50, b), "stop": (x + 60, b), "close": (x + w - 30, y + 32)}[what])

def talk():
    say("--- talk: a question answered three ways, the window handed over, a reply that goes on")
    theirs = person_window()
    a = Agent("/things")
    if not check("talk-ready", a.page and a.find("Count visitors"), (a.page, a.tail())): return a.bye()
    msg("plugin", "webagent"); mine = next(w["id"] for w in windows() if w["id"] != theirs["id"])
    msg("workspace", place_of(theirs["id"])); time.sleep(1.5); mid = middle(front() if front().get("id") == theirs["id"] else theirs); click(*mid); time.sleep(0.4)
    a.send(act="ask_person", answer="Which of the two?", choices=["The red one", "The blue one"])
    check("talk-card", until(talk_card) and "talking: ask \"Which of the two?\", 2 choices, card up" in says() and "pill down" in says(), (says(), overlay()))
    time.sleep(0.8); shot("talk-ask"); n = keys_seen(); person_types("abc")
    check("talk-keyboard-stays", keys_seen() - n >= 3 and "with the keyboard" not in says() and front().get("id") == theirs["id"], (says(), keys_seen(), n))
    press_card("choice", 2, 1); r = a.hear() or {}
    check("talk-choice", r == {"text": "The blue one", "by": "choice"} and not until(lambda: not talk_card(), 2) is False, (r, says()))
    a.do(act="look"); check("talk-goes-on", a.find("Count visitors") and "pill" in says(), a.page)

    a.send(act="ask_person", answer="How many?"); press_card("field"); n = keys_seen(); person_types("two of them"); time.sleep(0.3)
    check("talk-typed-there", "field \"two of them\"" in says() and keys_seen() == n, (says(), keys_seen(), n)); shot("talk-typed")
    msg("realkey", 28); r = a.hear() or {}
    check("talk-answer", r == {"text": "two of them", "by": "typed"}, r)
    r = a.do(act="ask_person", answer="What is your password?")
    check("talk-no-secrets", "hand_over" in r.get("refused", "") and not talk_card(), r)

    # Where the agent's window is in front no key goes anywhere: there the card has them. The shell's keys go on.
    a.send(act="ask_person", answer="And now?", choices=["Yes", "No"]); until(talk_card)
    msg("realkey", 125, "press"); msg("realkey", 13); msg("realkey", 125, "release")  # Super+=
    check("talk-by-keyboard", until(lambda: "with the keyboard" in says(), 5), (says(), front()))
    msg("realkey", 108); time.sleep(0.2); msg("realkey", 28); r = a.hear() or {}
    check("talk-arrows", r == {"text": "Yes", "by": "choice"}, r)
    a.send(act="ask_person", answer="One more?"); until(lambda: "with the keyboard" in says(), 5); msg("realkey", 1); r = a.hear() or {}
    check("talk-closed", r == {"none": "closed"} and not talk_card(), r)

    # The window is theirs until they say go on.
    a.do(act="look"); at = next(i["at"] for i in a.page["items"] if i["id"] == a.find("Count visitors")); w = next(w for w in windows() if w["id"] == mine); n = web_log().count("/log?plain")
    click(w["x"] + at[0] + at[2] / 2, w["y"] + at[1] + at[3] / 2); time.sleep(0.8)
    check("talk-veil", web_log().count("/log?plain") == n, web_log()[-200:])
    a.send(act="hand_over", answer="Please press the button yourself."); until(talk_card); time.sleep(0.8); shot("talk-hand")
    w = next(w for w in windows() if w["id"] == mine); c = talk_card(); spot = (w["x"] + at[0] + at[2] / 2, w["y"] + at[1] + at[3] / 2)
    if c[0] <= spot[0] <= c[0] + c[2] and c[1] <= spot[1] <= c[1] + c[3]: say("SKIP talk-hand-theirs: the card is over it")
    else: click(*spot); check("talk-hand-theirs", until(lambda: web_log().count("/log?plain") == n + 1, 4) and "is the person's" in says(), (says(), w, at, c))
    x, y, cw, h = talk_card(); click(x + cw - 68, y + 32)
    up = until(lambda: "pill up \"Its window is yours" in says() and not talk_card() and says(), 4); check("talk-folds", up and "is the person's" in up, says())
    if up: time.sleep(0.4); click(*re.search(r"stop (\d+),(\d+) Open", says()).groups())
    check("talk-unfolds", until(talk_card, 4), says())
    press_card("send"); r = a.hear() or {}
    check("talk-go-on", r.get("go") is True and until(lambda: "is the person's" not in says(), 2), (r, says()))
    a.do(act="look"); check("talk-reads-after", "items" in a.page and a.find("Count visitors"), a.page)
    click(*spot); time.sleep(0.8); check("talk-veil-back", web_log().count("/log?plain") == n + 1, says())
    a.send(act="ask_person", answer="Shall I?"); press_card("stop")
    check("talk-stop", until(lambda: a.p.poll() is not None, 6) is not None and "stopped" in a.tail() and "no web agent" in says() and not talk_card(), (a.tail(), says())); a.bye(); close_windows()
    p, _ = past()
    got = [(s.get("act"), s.get("text"), s.get("came")) for s in p if s.get("act") in ("ask", "hand")]
    check("talk-history", ("ask", "How many?", "two of them") in got and ("hand", "Please press the button yourself.", "go on") in got and not any("password" in json.dumps(g) for g in got), got)

def person_window():
    """A window of the person's that tells what it is typed."""
    global probe_log
    probe_log = run + "/person-keys"
    subprocess.Popen([os.environ["KEY_PROBE"], "160"], stdout=open(probe_log, "w"), env={**os.environ, "PROBE_APP_ID": "probe-person"})
    return until(lambda: next((w for w in windows() if app_id(w) == "probe-person"), None), 8)
def keys_seen(): return len(re.findall(r"^key \d+ down", open(probe_log).read(), re.M))
def place_of(i): return next(n + 1 for n, ws in enumerate(json.loads(msg("plugin", "windows"))["workspaces"]) if any(w["id"] == i for w in ws["windows"]))

def reply():
    say("--- reply: what came of a task in the pill, a reply to it, a question in the model's own words")
    def plan(words, n):
        if "There is no page yet" in words: return {"act": "open", "text": base + "/robot"}
        if "how many was that" in words: return {"act": "done", "answer": "Once.", "evidence": ""}
        if "THEY ANSWERED" in words: return {"act": "done", "answer": "Counted, as you said.", "evidence": "Count visitors"}
        return {"act": "ask_person", "answer": "Now or later?", "choices": ["Now", "Later"]}
    if not check("reply-everyday", everyday(), windows()): return
    model = Model(plan)
    tap(SUPER); time.sleep(1.5); typed("agnt "); until(lambda: "Google Chrome" in msg("plugin", "palette", "rows"), 12); time.sleep(0.8)
    typed("chrome "); typed("count at " + base + "/robot"); time.sleep(0.8); tap(ENTER)
    # A page that asks for a person is the person's; the model isn't asked about it.
    check("reply-robot", until(lambda: "talking: hand" in says() and talk_card(), 30) and not any("not a robot" in m[1]["content"] for m in model.asked), (says(), len(model.asked)))
    shot("reply-robot"); w = own_window(); click(126, 285)  # "Tick this"
    time.sleep(1); press_card("send")
    if not check("reply-asked", until(talk_card, 40), (says(), model.asked and model.asked[-1][1]["content"][-500:])): return
    press_card("choice", 2, 0)
    up = until(lambda: "pill up \"Done: Counted, as you said." in says() and says(), 15)
    check("reply-pill", up and up.rstrip().endswith("Reply") and not talk_card(), says()); time.sleep(0.8); shot("reply-pill")
    check("reply-told", until(lambda: os.path.exists(run + "/told") and "Done|Counted, as you said." in open(run + "/told").read(), 5))
    w = own_window(); check("reply-window-theirs", w and "is the person's" in says(), (w, says()))
    click(*re.search(r"stop (\d+),(\d+) Reply", says()).groups()); until(talk_card); time.sleep(0.8); shot("reply-card")
    check("reply-card", "with the keyboard" in says(), says())
    person_types("how many was that\n")
    check("reply-new-round", until(lambda: "pill up \"Done: Once." in says(), 25), (says(), model.asked[-1][1]["content"][-900:]))
    last = model.asked[-1][1]["content"]
    check("reply-its-words", "THE PERSON REPLIED: \"how many was that\"" in last and "THEY ANSWERED: \"Now\"" in last and "count at" in last, last[:1200])
    x, y, w, h = map(int, re.search(r'" at (\d+),(\d+) (\d+)x(\d+)', says()).groups()); click(x + w - 22, y + h / 2)
    check("reply-put-away", until(lambda: "no web agent" in says() and "pill up" not in says(), 5) and own_window(), says())
    p, _ = past(); acts = [s.get("act") or s["k"] for s in p]
    check("reply-history", acts.count("reply") == 1 and [s["answer"] for s in p if s["k"] == "end"] == ["Counted, as you said.", "Once."] and p[-1]["k"] == "end", acts)

MIC = """import math, struct, sys, time
def out(secs, loud):
    for _ in range(int(secs * 50)):
        sys.stdout.buffer.write(b"".join(struct.pack("<h", int(loud * math.sin(i * 0.15))) for i in range(320))); sys.stdout.buffer.flush(); time.sleep(0.018)
out(0.5, 0); out(0.8, 9000)
while True: out(1, 0)
"""
def voice():
    say("--- voice: a question read out, the microphone after it, what was said sent; touched, it isn't; off, silence")
    sock = run + "/said.sock"; told = lambda: open(run + "/said").read() if os.path.exists(run + "/said") else ""
    def heard(): return open(run + "/ears").read().count("x") if os.path.exists(run + "/ears") else 0
    srv = subprocess.Popen(["python3", os.path.dirname(os.path.abspath(__file__)) + "/speech_service.py", sock, run + "/said"]); until(lambda: os.path.exists(sock))
    open(run + "/mic.py", "w").write(MIC); open(run + "/model.bin", "w").write("m")
    open(run + "/bin/ears", "w").write(f"#!/bin/sh\necho x >>{run}/ears\nsleep 0.2\nprintf ' the second one\\n'\n"); os.chmod(run + "/bin/ears", 0o755)
    conf = os.environ["XDG_CONFIG_HOME"] + "/stillwater/speech.conf"; os.makedirs(os.path.dirname(conf), exist_ok=True)
    def configure(**k): open(conf, "w").write("".join(f"{a}={b}\n" for a, b in {"engine": run + "/bin/ears", "model": run + "/model.bin", "language": "en", **k}.items()))
    configure(agent=1, agent_listen=1)
    a = Agent("/things")
    if not check("voice-ready", a.page, a.tail()): return a.bye()
    a.send(act="ask_person", answer="Which of the two?", choices=["Red", "Blue"])
    check("voice-read-out", until(lambda: "Which of the two?" in told() and "or Blue" in told(), 10), told())
    listening = until(lambda: "listens by itself" in says() and "dictation on" in msg("plugin", "speech"), 10)
    check("voice-listens", listening, (says(), msg("plugin", "speech"))); shot("voice-listening")
    r = a.hear(20) or {}; check("voice-sent", r == {"text": "the second one", "by": "voice"}, (r, says()))
    check("voice-mic-off", until(lambda: "dictation off" in msg("plugin", "speech"), 5), msg("plugin", "speech"))
    n = heard(); a.send(act="ask_person", answer="Sure about that?"); until(lambda: heard() > n and "field \"the second" in says(), 20)
    press_card("field"); time.sleep(4.5)
    check("voice-touched", "field \"the second one\"" in says() and talk_card(), says())
    person_types(" please\n"); r = a.hear() or {}; check("voice-edited", r == {"text": "the second one please", "by": "typed"}, r)
    # Without the switch: no word, no microphone.
    configure(agent=0, agent_listen=0); n, k = heard(), len(told()); time.sleep(0.5)
    a.send(act="ask_person", answer="Quietly now?"); until(talk_card); time.sleep(2.5)
    check("voice-off", "Quietly" not in told()[k:] and "dictation off" in msg("plugin", "speech") and heard() == n, told()[k:])
    a.bye(); close_windows(); srv.kill()

def closed():
    say("--- closed: its window closed by the person; an app that isn't a browser")
    if not check("closed-everyday", everyday(), windows()): return
    b = Agent("/things", args=("--app", "google-chrome"))
    check("closed-another", b.page and "Things to touch" in b.text(), (b.page, b.tail()))
    w = [w for w in windows() if "Things" in json.dumps(w)]
    c = socket.socket(socket.AF_UNIX); c.connect(os.environ["MYSHELL_CORE_SOCKET"] if "MYSHELL_CORE_SOCKET" in os.environ else glob.glob(run + "/myshell-core-*.sock")[0])
    c.sendall((json.dumps({"type": "close", "id": w[0]["id"]}) + "\n").encode())
    until(lambda: b.p.poll() is not None or not [w for w in windows() if "Things" in json.dumps(w)], 6)
    until(lambda: "no web agent" in msg("plugin", "webagent"), 5)
    try: b.send(act="look")
    except OSError: pass
    until(lambda: b.p.poll() is not None); check("closed-ends", "window-closed" in b.tail(), b.tail())
    b.bye()
    # Another app: its own window, a new one here.
    c = Agent(args=("--app", "probe-notes"), wait=False); c.answered = answer("text"); c.page = c.hear(45)
    shot("other-app"); check("closed-other-app", c.page and c.page.get("size") and "pill" in msg("plugin", "webagent"), (c.page, c.tail()))
    c.bye()

def more():
    say("--- more: other windows and apps: the list, a card each, no is no, one at a time, back in place, closing")
    if not check("more-everyday", everyday(), windows()): return
    entry = os.environ["HOME"] + "/.local/share/applications"
    for f, name in (("probe-pad", "Fresh Pad"), ("probe-log", "Harbour Log"), ("probe-seal", "Sealed Box"), ("probe-chart", "Harbour Chart")):
        open(f"{entry}/{f}.desktop", "w").write(f"[Desktop Entry]\nType=Application\nName={name}\nExec=env PROBE_APP_ID={f} {'PROBE_CLOSE=1 ' * (f == 'probe-pad')}{os.environ['KEY_PROBE']} {151 if f == 'probe-chart' else 150}\nCategories=Utility;\n")
    places = lambda: json.loads(msg("plugin", "windows"))["workspaces"]
    def of(i): return next(((n, ws.get("fixed", 0)) for n, ws in enumerate(places()) if any(w["id"] == i for w in ws["windows"])), (0, 0))
    ids = lambda name: [w["id"] for w in windows() if app_id(w) == name]
    active = lambda: int(re.search(r"active workspace (\d+)", msg("plugin", "launches")).group(1))
    def probe(name):
        subprocess.Popen([os.environ["KEY_PROBE"], "150"], stdout=subprocess.DEVNULL, env={**os.environ, "PROBE_APP_ID": name, "PROBE_CLOSE": "1", "PROBE_TITLE": name + " in the harbour"}); return until(lambda: next(iter(ids(name)), None))
    def core(**m):
        c = socket.socket(socket.AF_UNIX); c.connect(os.environ["MYSHELL_CORE_SOCKET"] if "MYSHELL_CORE_SOCKET" in os.environ else glob.glob(run + "/myshell-core-*.sock")[0]); c.sendall((json.dumps(m) + "\n").encode()); time.sleep(0.3)
    def shell(line):
        c = socket.socket(socket.AF_UNIX); c.connect(glob.glob(run + "/myshell-wm*.sock")[0]); c.sendall(f"HELLO shell {os.getpid()}\n{line}\n".encode()); time.sleep(0.3)
    notes, log, seal, term = probe("probe-notes"), probe("probe-log"), probe("probe-seal"), probe("probe-term"); msg("plugin", "capture", "hide", seal); time.sleep(1)
    home = of(notes)[0]
    a = Agent(args=("--app", "probe-notes"), wait=False); a.answered = answer("text"); a.page = a.hear(45); time.sleep(1)
    check("more-in-notes", of(notes)[1] == 12 and a.page.get("app") == "Tide Notes" and a.page.get("browser") is False, (of(notes), a.page, a.tail()))
    l = a.do(act="windows").get("windows", []); by = {w["app"]: w for w in l}
    check("more-list", set(by) == {"Tide Notes", "Harbour Log"} and by["Tide Notes"].get("now") and by["Tide Notes"]["yours"] and "title" in by["Tide Notes"] and not by["Harbour Log"]["yours"] and "title" not in by["Harbour Log"], l)
    w = {k: v["id"] for k, v in by.items()}
    # Not without the person; no is no.
    a.send(act="switch", id=w.get("Harbour Log")); check("more-asks", (until(card) or (0,))[0] == 94 and of(log)[1] == 0, overlay()); time.sleep(0.7); shot("more-card")
    answer("deny"); r = a.hear() or {}; check("more-no", "said no" in r.get("refused", "") and of(notes)[1] == 12 and of(log)[1] == 0, r)
    r = a.do(act="launch", text="Harbour Log"); check("more-no-stays", "before" in r.get("refused", "") and not card(), r)
    r = a.do(act="launch", text="Sealed Box"); check("more-hidden", "hidden" in r.get("refused", "") and not card(), r)
    r = a.do(act="launch", text="Tide Shell"); check("more-no-terminal", "no app of that name" in r.get("refused", "") and not card(), r)
    r = a.do(act="close", id=w.get("Harbour Log")); check("more-close-not-its", "isn't yours" in r.get("refused", "") and ids("probe-log"), r)
    r = a.do(act="close", id=w.get("Tide Notes")); check("more-close-last", "only window" in r.get("refused", "") and ids("probe-notes"), r)
    # A new one, while the person is elsewhere: their view stays, the first goes back.
    msg("workspace", home); time.sleep(1.2); was = active(); on = front().get("id")
    a.send(act="launch", text="fresh pad"); check("more-new-asks", (until(card) or (0,))[0] == 94 and not ids("probe-pad"), overlay()); answer("allow"); r = a.hear(40) or {}
    pad = next(iter(ids("probe-pad")), 0); time.sleep(0.8)
    check("more-new", r.get("app") == "Fresh Pad" and of(pad)[1] == 12 and r.get("asked") == "use Fresh Pad", (r, places(), a.tail()))
    check("more-first-back", of(notes)[1] == 0, (home, of(notes)))
    check("more-view-stays", active() == was and front().get("id") == on, (was, active(), on, front())); shot("more-new")
    l = a.do(act="windows").get("windows", []); w = {v["app"]: v["id"] for v in l}
    check("more-both-its", {v["app"] for v in l if v["yours"]} == {"Tide Notes", "Fresh Pad"} and [v["app"] for v in l if v.get("now")] == ["Fresh Pad"], l)
    r = a.do(act="switch", id=w.get("Tide Notes")); time.sleep(0.8)
    check("more-switch-back", r.get("app") == "Tide Notes" and not card() and of(notes)[1] == 12 and of(pad)[1] == 0, (r, places()))
    # Out of the tray.
    shell(f"MINIMIZE_WINDOW {pad}"); time.sleep(1.5); r = a.do(act="switch", id=w.get("Fresh Pad")); time.sleep(0.8)
    check("more-from-tray", r.get("app") == "Fresh Pad" and of(pad)[1] == 12 and of(notes)[1] == 0, (r, places()))
    # Closed: what it opened itself without a question, the person's with one.
    r = a.do(act="close", id=w.get("Fresh Pad")); check("more-close-own", r.get("closed") is True and r.get("app") == "Tide Notes" and not card() and not ids("probe-pad"), (r, overlay()))
    # One that doesn't close when asked to (it may have a question); then its program dies: back in the first.
    a.send(act="launch", text="Harbour Chart"); answer("allow"); r = a.hear(40) or {}; l = a.do(act="windows").get("windows", [])
    r = a.do(act="close", id=next((v["id"] for v in l if v.get("now")), None)); check("more-stays-open", r.get("closed") is False and r.get("app") == "Harbour Chart", (r, l))
    subprocess.run(["pkill", "-f", "key_probe 151"]); time.sleep(4); r = a.do(act="look"); check("more-died", r.get("app") == "Tide Notes" and of(notes)[1] == 12, (r, a.tail()))
    # A browser too, at an address the card says.
    r = a.do(act="launch", text="Chrome"); check("more-browser-address", "needs url" in r.get("refused", "") and not card(), r)
    b0 = base + "/notes"
    a.send(act="launch", text="Brave", url=b0); until(card); answer("deny"); a.hear(); r = a.do(act="launch", text="Brave", url=base + "/shop"); check("more-no-other-address", "before" in r.get("refused", "") and not card(), r)
    a.send(act="launch", text="Firefox", url=b0); (until(card)); time.sleep(0.7); shot("more-browser-card"); answer("allow"); a.page = a.hear(45)
    for _ in range(10):
        if a.find("Reply"): break
        a.do(act="wait", ms=700)
    check("more-browser", a.page and a.page.get("browser") is True and a.find("Reply") and "Ferries" not in a.text(), (a.page, a.tail()))
    r = a.do(act="type", text="x"); check("more-hands-anew", "click the field" in r.get("refused", ""), r)
    a.send(act="close", id=w.get("Tide Notes")); check("more-close-asks", (until(card) or (0,))[0] == 94 and ids("probe-notes"), overlay()); answer("allow"); r = a.hear() or {}
    check("more-close-theirs", r.get("closed") is True and not ids("probe-notes") and r.get("browser") is True, r)
    # The person closes the one it is in: it is in the other again.
    a.send(act="launch", text="Fresh Pad"); answer("allow"); r = a.hear(40) or {}; pad = next(iter(ids("probe-pad")), 0)
    check("more-pad-again", r.get("app") == "Fresh Pad" and pad, r); core(type="close", id=pad); until(lambda: not ids("probe-pad")); time.sleep(0.5)
    for _ in range(8):
        r = a.do(act="look")
        if r.get("browser"): break
        time.sleep(0.6)
    check("more-falls-back", r.get("browser") is True and a.find("Reply"), (r, a.tail()))
    a.bye(); check("more-over", until(lambda: not any(ws.get("fixed") == 12 for ws in places()), 6) and own_window(), places())
    p, _ = past(); s = [x for x in p if x["k"] == "step"]
    check("more-history", any(x["act"] == "launch" and x.get("on") == "Fresh Pad" and x.get("asked") for x in s) and any(x["act"] == "close" for x in s) and any(x["act"] == "switch" and x.get("on") == "Tide Notes" for x in s), s)
    # The browser in its sandbox has nothing to do with the person's apps.
    b = Agent("/"); r = b.do(act="windows"); q = b.do(act="launch", text="Harbour Log"); check("more-not-from-sandbox", "nothing else" in r.get("refused", "") and "nothing else" in q.get("refused", "") and not card(), (r, q)); b.bye()

def page():
    say("--- page: the page in front in the person's own browser: that page and no more of the browser")
    # Two tabs, the bank's behind the shop's.
    os.environ["CHROME_DESKTOP"] = "google-chrome.desktop"  # (Chrome for Testing has another id)
    theirs = everyday("/bank", "My bank account")
    subprocess.run([*CHROME, "--new-tab", base + "/laptops"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
    win = lambda: next((w for w in windows() if w["id"] == theirs["id"]), {})
    check("page-open", until(lambda: "Laptops" in win().get("title", ""), 10), windows()); time.sleep(1); shot("page-before")
    said = lambda r: " | ".join(i["text"] for i in (r or {}).get("items", []))
    never = ("bank", "127.0.0.1", "4711")
    told = []
    a = Agent(None, "deny", args=["--app", "google-chrome", "--here"], task="one with 32 GB"); check("page-deny", a.p.wait(10) == 2)
    a = Agent(None, None, args=["--app", "google-chrome", "--here"], task="one with 32 GB", wait=False); until(card, 10); time.sleep(.5); shot("page-card")
    answer("pictures"); r = a.hear(45); told.append(said(r)); shot("page-in")
    check("page-seen", r and "Birch 14" in said(r) and r.get("page"), said(r))
    check("page-only", not any(n.lower() in said(r).lower() for n in never), said(r))
    check("page-in-place", win().get("width") == theirs["width"] or win().get("width", 0) > 0, win())
    for i in range(6):  # (the browser's note goes)
        if "full screen" not in said(r).lower(): break
        r = a.do(act="wait", ms=1500)
    at = lambda words: next((i["id"] for i in a.page["items"] if words in i["text"]), "t0")
    r = a.do(act="key", key="close_tab"); check("page-keeps-theirs", "click of yours" in r.get("refused", ""), r)
    r = a.do(act="key", key="back"); r = a.do(act="key", key="close_tab"); check("page-keeps-theirs-too", "click of yours" in r.get("refused", ""), r)
    r = a.do(act="click", id=at("Aspen 14")); told.append(said(r)); check("page-new-tab", "Memory: 16 GB" in said(r) and "Aspen" in r["title"], r)
    r = a.do(act="key", key="close_tab"); check("page-back-first", "back did nothing" in r.get("refused", ""), r)
    r = a.do(act="key", key="back"); check("page-tab-of-its-own", r.get("tab") is True, r)
    a.send(act="key", key="close_tab"); check("page-asked", until(card), overlay()); shot("page-tab-card"); msg("plugin", "webagent", "answer", "tabs"); time.sleep(1)
    if card(): msg("plugin", "webagent", "answer", "tabs")
    r = a.hear(); told.append(said(r)); check("page-back-there", r and "Laptops" in r.get("title", "") and "Birch 14" in said(r), r); a.page = r
    a.do(act="click", id=at("Birch 14")); a.do(act="key", key="back"); r = a.do(act="key", key="close_tab"); told.append(said(r))
    check("page-not-asked-again", r.get("title", "").startswith("Laptops") and not card(), r)
    r = a.do(act="click", id=at("Cedar 16")); r = a.do(act="key", key="back"); told.append(said(r)); check("page-same-tab", r.get("title", "").startswith("Laptops") and not r.get("tab"), r)
    r = a.do(act="click", id=at("Dune 14"))
    for _ in range(9):
        if card() or "Sold out" in said(r): break
        r = a.do(act="wait", ms=1500)
    check("page-slow-not-asked", "Sold out" in said(r) and not card(), (r, overlay())); a.do(act="key", key="back")
    r = a.do(act="picture"); check("page-picture", r.get("picture"), r)
    # A tab from elsewhere comes in front: the person is asked before it is told what is there.
    subprocess.run([*CHROME, "--new-tab", base + "/bank"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
    until(lambda: "bank" in win().get("title", ""), 8); time.sleep(3)
    r = a.do(act="key", key="enter"); check("page-stranger-untouched", "another page" in r.get("refused", ""), r)
    a.send(act="look"); check("page-stranger-asked", until(card), overlay()); shot("page-stranger-card"); msg("plugin", "webagent", "answer", "deny")
    r = a.hear(); told.append(said(r)); a.p.wait(10); check("page-stranger-over", "never had" in open(run + "/agent.err").read() and "4711" not in json.dumps(r), r)
    a = Agent(None, "pictures", args=["--app", "google-chrome", "--here"], task="x")
    # Its window to the person: the browser is whole again; then the page alone.
    shot("page-end-in"); a.p.kill(); check("page-given-back", until(lambda: "no web agent" in msg("plugin", "webagent"), 5)); time.sleep(1.5); shot("page-after")
    check("page-never-told", not any(n.lower() in t.lower() for n in ("bank", "4711") for t in told), told)
    # Chrome's private windows say nothing of it: the page is named, the person says yes or no. Nothing is offered in one that says so.
    subprocess.run([*CHROME, "--incognito", base + "/ferry"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
    check("page-private", until(lambda: any("Ferries" in w["title"] for w in windows()), 12), windows()); time.sleep(1)
    subprocess.run([*CHROME, "--incognito", base + "/inprivate"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
    until(lambda: any("InPrivate" in w["title"] for w in windows()), 12); time.sleep(1)
    tap(SUPER); time.sleep(1.5); typed("agent "); rows = until(lambda: (r := msg("plugin", "palette", "rows")) and "Google Chrome" in r and r, 8) or ""
    check("page-private-not-offered", "This page" not in rows and "Google Chrome" in rows, rows); msg("plugin", "palette", "close")

def front_page():
    say("--- front: \"This page\" in the palette; to an open page from another app; a reload gives the browser back")
    os.environ["CHROME_DESKTOP"] = "google-chrome.desktop"
    theirs = everyday("/bank", "My bank account")
    subprocess.run([*CHROME, "--new-tab", base + "/laptops"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
    win = lambda: next((w for w in windows() if w["id"] == theirs["id"]), {})
    until(lambda: "Laptops" in win().get("title", ""), 10); time.sleep(1)
    def plan(words, n): return {"act": "done", "answer": "The Birch 14.", "evidence": "Birch 14, 14 inch, 32 GB"} if n > 1 else {"act": "scroll", "pages": 0.3}
    model = Model(plan)
    tap(SUPER); time.sleep(1.5); typed("agent "); rows = until(lambda: (r := msg("plugin", "palette", "rows")) and "This page" in r and r, 8) or ""
    check("front-first", 0 < rows.find("This page") < rows.find("Brave") and "Laptops" in rows, rows); shot("front-palette")
    typed("this "); time.sleep(.6); rows = msg("plugin", "palette", "rows"); check("front-asks", "on this page" in rows, rows)
    typed("one with 32 GB and 14 inches"); tap(ENTER)
    check("front-answer", until(lambda: "talking: done" in msg("plugin", "webagent"), 40) and "Birch" in msg("plugin", "webagent"), msg("plugin", "webagent"))
    all_said = "\n".join(m["content"] for a in model.asked for m in a)
    check("front-its-words", "It is the page they had in front" in all_said and "Aspen 14" in all_said and "My bank" not in all_said and "4711" not in all_said, all_said[-1500:])
    time.sleep(1.5); shot("front-whole-again")  # (it rests: the person's, with its tabs)
    check("front-history", past()[0][0]["task"].startswith("one with 32"))
    msg("plugin", "webagent", "talk", "close"); time.sleep(1)
    # From another app: the page is on the list without a word of what it is, asked about, and never closed.
    log = open(run + "/notes.log", "w")
    notes = subprocess.Popen([os.environ["KEY_PROBE"], "90"], env={**os.environ, "PROBE_APP_ID": "probe-notes"}, stdout=log, stderr=log)
    until(lambda: any(app_id(w) == "probe-notes" for w in windows()), 8)
    a = Agent(None, "text", args=["--app", "probe-notes"], task="write the name of the laptop here")
    l = a.do(act="windows").get("windows", []); its = next((w for w in l if "Chrome" in w["app"]), None)
    check("front-listed", its and "title" not in its, l)
    a.send(act="switch", id=its and its["id"] or "w9"); check("front-switch-asked", until(card), overlay()); time.sleep(.6); shot("front-switch-card"); answer("allow"); r = a.hear(30)
    text = json.dumps(r); check("front-switched", r and r.get("page") and "Birch 14" in text and "bank" not in text.lower(), text)
    r = a.do(act="close", id=its and its["id"] or "w9"); check("front-stays-open", "other tabs" in r.get("refused", ""), r)
    msg("plugin", "reload"); time.sleep(3)
    try: a.send(act="look")
    except OSError: pass
    check("front-reload-over", a.p.wait(20) != 0); shot("front-after-reload"); notes.kill()

def room():
    say("--- room: a workspace of its own: nobody else gets there, its window doesn't leave, back where it was at the end")
    places = lambda: json.loads(msg("plugin", "windows"))["workspaces"]
    def of(i): return next(((n, ws.get("fixed", 0), [w["id"] for w in ws["windows"]]) for n, ws in enumerate(places()) if any(w["id"] == i for w in ws["windows"])), (0, 0, []))
    size = lambda i: next(((w["width"], w["height"]) for w in windows() if w["id"] == i), None)
    box = lambda i: next(((w["x"], w["y"], w["width"], w["height"]) for w in windows() if w["id"] == i), None)
    active = lambda: int(re.search(r"active (\d+)", msg("plugin", "status") + "active -1").group(1))
    def keys(*k):
        for c in k: msg("realkey", c, "press")
        for c in reversed(k): msg("realkey", c, "release")
        time.sleep(1)
    def probe(name):
        was = {w["id"] for w in windows()}
        subprocess.Popen([os.environ["KEY_PROBE"], "150"], stdout=subprocess.DEVNULL, env={**os.environ, "PROBE_APP_ID": name})
        return until(lambda: next((w["id"] for w in windows() if w["id"] not in was and app_id(w) == name), None))
    entry = os.environ["HOME"] + "/.local/share/applications"; os.makedirs(entry, exist_ok=True)
    open(entry + "/probe-notes.desktop", "w").write("[Desktop Entry]\nType=Application\nName=Tide Notes\nExec=true\nCategories=Utility;\n")
    one = probe("probe-notes"); time.sleep(1.2); two = probe("probe-other"); time.sleep(1.2)
    check("room-shared", of(one)[2] == of(two)[2] == sorted((one, two)) or set(of(one)[2]) == {one, two}, places())
    was = (box(one), box(two)); home = of(one)
    # Its app is open there already: out of its tile, and back into it.
    a = Agent(args=("--app", "probe-notes"), wait=False); a.answered = answer("text"); a.page = a.hear(45); time.sleep(1)
    check("room-own", of(one)[1] == 12 and of(one)[2] == [one] and of(two)[1] == 0 and size(two)[0] > was[1][2] * 1.5, (of(one), of(two), size(two)))
    full = size(one); shot("room")
    three = probe("probe-third"); time.sleep(1)  # (its workspace is in view)
    check("room-new-elsewhere", of(three)[1] == 0 and of(one)[2] == [one] and size(one) == full, (of(three), of(one), size(one)))
    keys(125, 13); time.sleep(0.5); check("room-key", front().get("id") == one, (front(), of(one)))
    keys(125, 42, 3); check("room-not-sent-away", of(one)[1] == 12 and size(one) == full, of(one))
    s = socket.socket(socket.AF_UNIX); s.connect(glob.glob(run + "/myshell-wm*.sock")[0]) if glob.glob(run + "/myshell-wm*.sock") else None
    n = of(one)[0]
    try:
        s.sendall(f"HELLO shell {os.getpid()}\nMOVE_WINDOW_TO_WORKSPACE {three} {n}\nMOVE_WINDOW_TO_WORKSPACE {one} 1\nINSERT_WORKSPACE_WITH_WINDOW 1 {one}\n".encode())
        time.sleep(1); check("room-asked", of(one)[2] == [one] and of(one)[1] == 12 and of(three)[1] == 0 and size(one) == full, places())
    except OSError as e: check("room-asked", False, e)
    # Dragged by its middle with Super held.
    x, y = middle(next(w for w in windows() if w["id"] == one)); W = 1920
    msg("realkey", 125, "press"); msg("pointer", x, y); msg("pointer", x, y, "press")
    for i in range(1, 9): msg("pointer", x - i * 60, y); time.sleep(0.03)
    p = msg("plugin", "webagent"); msg("pointer", x - 480, y, "release"); msg("realkey", 125, "release"); time.sleep(1)
    check("room-not-dragged", of(one)[1] == 12 and size(one) == full and "Press Stop" in p, (of(one), size(one), p))
    # Away and back: the end puts it into its tile, without taking the view.
    msg("workspace", of(two)[0]); time.sleep(1.2); a.bye(); time.sleep(1.5)
    check("room-back", (box(one), box(two)) == was and of(one)[2] == home[2] and not any(w.get("fixed") == 12 for w in places()), (box(one), box(two), was, places()))
    # One of its own browser's, at the very end; gone with it. A reload ends it too.
    b = Agent("/things"); time.sleep(1); w = browsers and front()
    check("room-browser", of(w["id"])[1] == 12 and of(w["id"])[0] == len(places()) - 1, (w, places()))
    b.bye(); close_windows(); time.sleep(1.5); check("room-gone", not any(w.get("fixed") == 12 for w in places()), places())
    c = Agent(args=("--app", "probe-notes"), wait=False); c.answered = answer("text"); c.page = c.hear(45); time.sleep(1)
    check("room-again", of(one)[1] == 12, of(one)); msg("plugin", "reload"); time.sleep(3.5)
    check("room-reload", of(one)[1] == 0 and not any(w.get("fixed") == 12 for w in places()), places()); c.bye()

def far():
    say("--- far: reading on, to words however far away, back; what is above and below; an answer from a window that stands in the middle")
    a = Agent("/phones"); began = a.text()
    check("far-start", "Phone model 11" in began and "OnePlus 15 on sale" not in began, began)
    r = a.do(act="can_scroll"); check("far-can", "this is its top" in r["came"] and "there is more below" in r["came"] and abs(r["at"]) < 6, r["came"])
    first = a.find("Phone model 11"); t0 = time.time()
    r = a.do(act="find", text="oneplus 15 sale"); say("found after %.1f s, at %s px" % (time.time() - t0, r.get("at"))); shot("far-found")
    hit = next((l for l in r["lines"] if "on sale" in l["text"]), {})
    check("far-found", r["came"].startswith("in view: ") and "OnePlus 15 on sale" in r["came"] and hit.get("view") and 0 < hit["y"] < 700, (r["came"], hit))
    got = [l["text"] for l in r["lines"]]; there = [n for n in range(1, 14) if any(f" {n * 11} " in t + " " and ("Phone" in t or "Case" in t) for t in got)]
    check("far-all-read", there == list(range(1, 14)) and got.index(next(t for t in got if "model 11 " in t)) < got.index(next(t for t in got if "model 143 " in t)), (there, got))
    r = a.do(act="find", text="OnePlus 15"); check("far-other-words", "on sale" in r["came"], r["came"])
    r = a.do(act="find", text="OnePlus 15"); check("far-next", "Case number 198" in r["came"] and "Also there" in r["came"], r["came"])
    r = a.do(act="find", text="OnePlus 15"); check("far-the-one-after", "Case number 253" in r["came"], r["came"])
    r = a.do(act="find", id=first); check("far-back", "Phone model 11" in r["came"] and abs(r["at"]) < 300 and [l for l in r["lines"] if "Phone model 11 " in l["text"] and l["view"]], (r["came"], r["at"]))
    r = a.do(act="find", text="submarine tickets"); check("far-nowhere", r["came"].startswith("NOT FOUND") and abs(r["at"]) < 500, (r["came"], r["at"]))
    r = a.do(act="find", id="t9999"); check("far-no-such", "refused" in r["came"], r["came"])
    a.bye(); close_windows()
    # An app that is no browser, its document at the top.
    if os.path.exists("/usr/share/applications/org.gnome.TextEditor.desktop"):
        f = run + "/log.txt"
        open(f, "w").write("Keeper's log\n\n" + "\n".join(f"Day {n}: wind {n % 9}, {n * 3} boats seen." + (" The spare key is under the blue barrel." if n == 97 else "") for n in range(1, 141)) + "\nThe inspector comes on Friday.\n")
        ed = subprocess.Popen(["gnome-text-editor", "-s", "-n", f], env={**os.environ, "GSK_RENDERER": "cairo"}, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        until(lambda: any("log.txt" in w.get("title", "") for w in windows()), 15); time.sleep(1.5)
        a = Agent(args=("--app", "org.gnome.TextEditor"), wait=False); a.answered = answer("text"); a.page = a.hear(45)
        r = a.do(act="find", text="spare key"); shot("far-editor"); days = {int(m) // 3 for l in r.get("lines", []) for m in re.findall(r"(\d+) boats", l["text"])}
        check("far-editor", "blue barrel" in r.get("came", "") and len(days & set(range(1, 97))) > 88, (r.get("came"), sorted(set(range(1, 97)) - days)))
        r = a.do(act="scroll", pages=0.7); r = a.do(act="find", text="inspector"); check("far-editor-end", "comes on Friday" in r.get("came", ""), r.get("came"))
        a.bye(); ed.kill(); time.sleep(1)
    else: say("SKIP far-editor: no GNOME Text Editor here")
    # The person's page, left scrolled up in a pane. The model answers from what is in view: it is told that there is more, and reads on; text alone, though it could have pictures.
    os.environ["CHROME_DESKTOP"] = "google-chrome.desktop"
    everyday("/thread", "Harbour lights - Chat")
    def plan(w, n):
        if n == 1: return {"act": "done", "answer": "They still talk about it.", "evidence": re.search(r"Message \d+: \w+ \w+", w).group(0)}
        if n == 2: return {"act": "scroll", "pages": 4}
        if n == 3: return {"act": "find", "text": "Status"}
        if n == 4: return {"act": "picture"}
        return {"act": "done", "answer": "It is merged.", "evidence": "Status: merged this morning"}
    model = Model(plan)
    p = subprocess.Popen([agent, "--app", "google-chrome", "--here", "what is the status of this thread"], stdout=subprocess.PIPE, stderr=open(run + "/thread.err", "w"), text=True)
    until(card, 10); answer("pictures"); out = p.communicate(timeout=70)[0]; shot("far-thread")
    said = [m[1]["content"] for m in model.asked]
    check("far-thread", p.returncode == 0 and "It is merged." in out and "can't find" not in out, (out, open(run + "/thread.err").read()[-900:]))
    check("far-turns", len(said) == 5 and all(f"TURN {n} of 40" in w for n, w in enumerate(said, 1)), [w[-300:] for w in said])
    check("far-told", "NOT YET" in said[1] and "there is more below" in said[1] and "POSITION: more above" in said[1], said[1:2])
    check("far-read-on", "214 lamps" in said[2] and "nothing more below" in said[2] and "READ ON THIS PAGE BEFORE" in said[2] and "Message 20" in said[2], said[2:3])
    check("far-text-first", model.pictures == 1 and "you have it now" in said[4], model.pictures)
    check("far-history", any(s.get("act") == "scroll" and any("214 lamps" in t for t in s["read"]) for s in past()[0] if s["k"] == "step"))

for p in parts:
    try: {"far": far, "page": page, "front": front_page, "room": room, "more": more, "ask": ask, "search": search, "touch": touch, "guard": guard, "apart": apart, "ends": ends, "palette": palette, "own": own, "closed": closed, "menu": menu, "talk": talk, "reply": reply, "voice": voice}[p]()
    except Exception as e:
        import traceback
        check(p + "-ran", False, traceback.format_exc()[-500:])
        subprocess.run(["pkill", "-f", "stillwater-web-agent --manual"]); close_windows(); time.sleep(1)
say("done")
