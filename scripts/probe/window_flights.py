# Drives a session (scripts/probe/window_flights.sh) and reads the core's trace of it: PART, the repository, the core.
# Asked of every frame:
#   inside   a window that is drawn is within the screen, or within its workspace wherever the camera has that: what comes
#            from a point off the screen isn't. (One that was seen may go on from there: its view was turned away.)
#   blink    none in sight is suddenly drawn, or suddenly not
#   jump     none goes farther from one frame to the next than a spring takes it
#   straight the window that was asked for goes from where it was to where it stays, never outside the two, seen all the way
#   rest     at the end each is in its workspace, that is in view, and nothing is left on the screen itself
import json, os, random, socket, subprocess, sys, time

part, here, core = sys.argv[1:]
kind = part.removeprefix("s-").rstrip("12")
trace = open(os.environ["MYSHELL_CORE_HEADLESS_TRACE"])
W, H = map(int, os.environ["MYSHELL_CORE_HEADLESS"].split("x"))
floats = kind in ("float", "fwild")
wm = socket.socket(socket.AF_UNIX)
wm.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
wm.sendall(b"HELLO test %d\n" % os.getpid())
wm.setblocking(False)
ids, procs = {}, {}


def heard():
    try:
        while wm.recv(1 << 20):
            pass
    except BlockingIOError:
        pass


def say(line):
    heard()
    wm.sendall(line.encode() + b"\n")


def msg(*a):
    return subprocess.run([core, "msg", *a], capture_output=True, text=True).stdout


def plug(*a):
    return msg("plugin", *a)


half = ""


def frames():
    global half
    *lines, half = (half + trace.read()).split("\n")
    return [json.loads(l) for l in lines]


def settled(most=3.0, still=0.45):
    """The frames until nothing has moved for a while (`still` s)."""
    out, end, quiet = [], time.time() + most, time.time()
    where = None
    while time.time() < end and time.time() - quiet < (still if len(out) > 3 else max(still, 0.8)):
        time.sleep(0.05)
        new = frames()
        out += new
        for f in new:
            now = [(w["id"], w["rect"], w["ws"]) for w in f["windows"]] + [f["camera"], f["nodes"]]
            if now != where or any(w["fixed"] and w["app"] in ids for w in f["windows"]):
                where, quiet = now, time.time()
    return out


def windows():
    return {w["app_id"]: dict(w, ws=s["id"], n=s["fixed"]) for s in json.loads(plug("windows"))["workspaces"] for w in s["windows"]}


def start(app, **env):
    e = dict(os.environ, PROBE_APP_ID=app, PROBE_CLOSES="1", **env)
    probe = "window_probe" if kind == "ssd" else "key_probe"  # (both draw at each size they are given)
    if kind == "ssd":
        e["PROBE_SSD"] = "1"
    procs[app] = subprocess.Popen([f"{here}/build/probe/{probe}", "300"], env=e, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(60):
        time.sleep(0.05)
        if app in (w := windows()):
            ids[app] = w[app]["id"]
            return
    print(f"FAIL {app} opened")


act = {
    "max": lambda a: say(f"MAXIMIZE_WINDOW {ids[a]}"),
    "unmax": lambda a: say(f"UNMAXIMIZE_WINDOW {ids[a]}"),
    "focus": lambda a: say(f"FOCUS_WINDOW {ids[a]}"),
    "min": lambda a: say(f"MINIMIZE_WINDOW {ids[a]}"),
    "restore": lambda a: say(f"RESTORE_WINDOW {ids[a]}"),
    "ws": lambda n: say(f"ACTIVATE_WORKSPACE {n}"),
    "number": lambda n: say(f"SHOW_FIXED_WORKSPACE {n}"),
    "to": lambda a, n: say(f"MOVE_WINDOW_TO_FIXED_WORKSPACE {ids[a]} {n}"),
    "alone": lambda a, at: say(f"INSERT_WORKSPACE_WITH_WINDOW {at} {ids[a]}"),
    "full": lambda *_: (msg("realkey", "87", "press"), msg("realkey", "87", "release")),  # F11: the focused one
    "close": lambda a: procs[a].kill(),
    "open": lambda a: start(a),
    "wait": lambda ms: time.sleep(ms / 1000),
}

SLACK = 12


def overlap(r):
    w, h = min(r[0] + r[2], W) - max(r[0], 0), min(r[1] + r[3], H) - max(r[1], 0)
    return max(0, w) * max(0, h) / max(1, r[2] * r[3])


def outside(r):
    return max(-r[0], -r[1], r[0] + r[2] - W, r[1] + r[3] - H)


def shown(f):
    return {w["app"]: w for w in f["windows"] if w["drawn"] and w["alpha"] > 0.03 and w["app"] in ids}


def within(w, f):
    """Where it is in its workspace (on the screen, for one that is on that itself)."""
    r = list(w["rect"])
    if not w["fixed"]:
        r[1 if f["down"] else 0] -= (w["ws"] - f["camera"]) * (H if f["down"] else W)
    return r


def wrong(fs, hero=None, tray=(), whole=False):
    """What is wrong in these frames: [(what, which window, when)]."""
    out = []
    if len(fs) < 3:
        return [("frames", hero, "hardly any")]
    t0 = fs[0]["ms"]
    leaves = set()
    for i, f in enumerate(fs):
        now = {w["app"]: w for w in f["windows"] if w["app"] in ids and w["app"] not in tray and not w["minimized"]}
        for a, w in now.items():
            on = w["drawn"] and w["alpha"] > 0.03 and overlap(w["rect"]) > 0.01
            if i and overlap(w["rect"]) > 0.1 and on and outside(within(w, f)) > SLACK:
                # One that was seen may go on from there (its view turned away, or picked up half-way in).
                if a in leaves or i and (p := shown(fs[i - 1]).get(a)) and overlap(p["rect"]) > 0:
                    leaves.add(a)
                else:
                    out.append(("inside", a, f"at {f['ms'] - t0} ms {w['rect']} ws {w['ws']} fixed {w['fixed']} camera {f['camera']:.2f}"))
            elif outside(within(w, f)) <= SLACK:
                leaves.discard(a)
            if not i or not (p := next((x for x in fs[i - 1]["windows"] if x["app"] == a), None)) or p["minimized"]:
                continue
            # (A frame is worked out for when it is to be seen: a late one's step may show in the next.)
            dt = min(100, max(16, *(fs[k]["ms"] - fs[k - 1]["ms"] for k in (i, max(i - 1, 1)))))
            if max(overlap(p["rect"]), overlap(w["rect"])) < 0.1:
                continue
            # There all at once, or not there any more, on what of the screen can be seen.
            if w["drawn"] != p["drawn"] and min(overlap(p["rect"]), overlap(w["rect"])) > 0.05 and (w if w["drawn"] else p)["alpha"] > 0.5:
                out.append(("blink", a, f"at {f['ms'] - t0} ms {'there' if w['drawn'] else 'gone'} {w['rect']} ws {w['ws']} fixed {w['fixed']} camera {f['camera']:.2f}"))
            # On the screen, or in its workspace (which the camera goes by, faster than any window goes).
            both = [(p["rect"], w["rect"])] + ([(within(p, fs[i - 1]), within(w, f))] if not w["fixed"] and not p["fixed"] else [])
            far = min(max(abs(x[k] - y[k]) for k in (0, 1)) + max(abs(x[k] - y[k]) for k in (2, 3)) / 2 for x, y in both)
            if (w["fixed"], w["ws"]) != (p["fixed"], p["ws"]):  # from the one to the other: as fast as the camera is, too
                far -= abs(f["camera"] - fs[i - 1]["camera"]) * max(W, H)
            # (What leaves has some screens to go, on the same curve.)
            if far > 60 + (25 if a in leaves or outside(w["rect"]) > SLACK else 9) * dt:
                out.append(("jump", a, f"at {f['ms'] - t0} ms {p['rect']} (ws {p['ws']} fixed {p['fixed']} camera {fs[i - 1]['camera']:.2f}) -> {w['rect']} (ws {w['ws']} fixed {w['fixed']} camera {f['camera']:.2f})"))
        # The camera goes to where it is sent, by a window that stays in its workspace (an insert moves them all along).
        if i:
            p = fs[i - 1]
            by = [w["ws"] - q["ws"] for w in f["windows"] for q in p["windows"] if w["id"] == q["id"] and not w["fixed"] and not q["fixed"]]
            if by:
                c1, to = f["camera"], f["to"]
                if not any(min(c0, to) - 0.15 <= c1 <= max(c0, to) + 0.15 for c0 in (p["camera"] + n for n in {0, -1, 1, -2, 2, *by})):  # (some put in, some taken out)
                    out.append(("camera", None, f"at {f['ms'] - t0} ms {p['camera']:.2f} -> {c1:.2f}, to {to:.2f}, workspaces moved {set(by)}"))
    if hero:
        way = [(f["ms"] - t0, shown(f).get(hero)) for f in fs]
        gone = [t for t, w in way if not w or overlap(w["rect"]) < 0.95]
        if gone:
            out.append(("straight", hero, f"not in full view at {gone[0]} ms: {dict(way)[gone[0]] and dict(way)[gone[0]]['rect']}"))
        elif way:
            a, b = way[0][1]["rect"], way[-1][1]["rect"]
            hull = [min(a[0], b[0]), min(a[1], b[1]), max(a[0] + a[2], b[0] + b[2]), max(a[1] + a[3], b[1] + b[3])]
            if whole:  # (it has filled the screen on the way)
                hull = [0, 0, W, H]
            for t, w in way:
                r = w["rect"]
                if max(hull[0] - r[0], hull[1] - r[1], r[0] + r[2] - hull[2], r[1] + r[3] - hull[3]) > SLACK:
                    out.append(("straight", hero, f"at {t} ms {r}, between {a} and {b}"))
                    break
    last = fs[-1]
    if abs(last["camera"] - last["active"]) > 0.01 or abs(last["to"] - last["active"]) > 0.01:
        out.append(("rest", None, f"the camera at {last['camera']:.2f}, to {last['to']:.2f}, the view on {last['active']}"))
    for w in last["windows"]:
        if w["app"] in ids and (w["fixed"] or w["moving"]) and not w["minimized"]:
            out.append(("rest", w["app"], f"fixed {w['fixed']} moving {w['moving']}"))
    return out


def told(name, bad):
    kinds = {}
    for what, a, how in bad:
        kinds.setdefault((what, a), []).append(how)
    print(f"PASS {name}" if not bad else f"FAIL {name}: " + "; ".join(f"{w} {a or ''} {len(h)}x, {h[0]}" for (w, a), h in kinds.items()), flush=True)


def case(name, hero, *steps, tray=()):
    """`steps`, after `hero` (the one to go straight) was put in view; `tray`: in it for a part of it."""
    if hero:
        act["focus"](hero)
    settled(2)
    frames()
    # (One frame as it was before.)
    msg("pointer", str(600 + len(name) % 7), "790")
    time.sleep(0.12)
    for s in steps:
        act[s[0]](*s[1:])
    fs = settled(*(8, 1.5) if tray else ())
    told(name, wrong(fs, hero, tray, len(steps) > 1))


def lay():
    for a in "abcdefn":
        start(a)
    for a, at in (("f", 9), ("d", 9)):
        act["alone"](a, at)
        settled(1.5)
    act["focus"]("d"), settled(1.5)
    act["to"]("n", 4), settled(1.5)
    if floats:
        for ws in range(1, 9):
            plug("floating", "set", str(ws), "on")
    act["focus"]("a"), settled(1.5)


if floats:
    say("SET_INPUT floating_windows 1")
    say("SET_INPUT floating_start 1")
if kind == "row":
    say("SET_SHELL_LAYOUT bottombar islands left shrink")
    time.sleep(1.5)
lay()
print(plug("fixed"), plug("tiles"), sep="\n")

if "wild" in kind:
    rnd = random.Random(int(os.environ.get("SEED") or 0) or int(part[-1]) + 2 * floats)
    big, seen, said = set(), 0, []
    frames()
    end = time.time() + 55
    log, spans = [], []
    apps = sorted(ids)
    while time.time() < end:
        a = rnd.choice(apps)
        w = rnd.random()
        if w < 0.55:
            op = ("unmax", a) if a in big else ("max", a)
            (big.discard if a in big else big.add)(a)
        elif w < 0.70:
            op = ("full",)
        elif w < 0.85:
            op = ("focus", a)
        else:
            op = ("ws", rnd.randint(1, 6))
        act[op[0]](*op[1:])
        said.append(op)
        if len(said) % 6:
            time.sleep(rnd.choice((0.03, 0.08, 0.15, 0.3, 0.6)))
            continue
        fs = settled()
        bad = wrong(fs)
        if bad:
            spans.append((list(said[-6:]), bad))
            told("wild " + " ".join("-".join(map(str, o)) for o in said[-6:]), bad)
        seen += len(fs)
    if not spans:
        told(f"{len(said)} things done, {seen} frames", [])
elif part.endswith("1"):
    case("maximized, one of several", "a", ("max", "a"))
    case("restored", "a", ("unmax", "a"))
    case("full screen", "a", ("full",))
    case("back from it", "a", ("full",))
    case("maximized, then full screen", "b", ("max", "b"), ("wait", 700), ("full",))
    case("full screen to maximized", "b", ("full",))
    case("and restored", "b", ("unmax", "b"))
    case("turned round half-way", "a", ("max", "a"), ("wait", 120), ("unmax", "a"))
    case("and again", "a", ("max", "a"), ("wait", 90), ("unmax", "a"), ("wait", 90), ("max", "a"))
    case("restored, turned round", "a", ("unmax", "a"), ("wait", 100), ("max", "a"), ("wait", 100), ("unmax", "a"))
    case("full screen and maximized at once", "a", ("full",), ("wait", 60), ("max", "a"))
    case("both off", "a", ("full",), ("wait", 60), ("unmax", "a"))
    case("alone on its workspace", "f", ("max", "f"))
    case("and back", "f", ("unmax", "f"))
    case("from a number", "n", ("max", "n"))
    case("back to it", "n", ("unmax", "n"))
else:
    case("maximized out of view", None, ("focus", "a"), ("wait", 900), ("max", "d"))
    case("restored out of view", None, ("focus", "a"), ("wait", 900), ("unmax", "d"))
    case("maximized while the view is on its way", None, ("focus", "a"), ("wait", 110), ("max", "a"))
    case("restored while the view is on its way", None, ("focus", "f"), ("wait", 110), ("unmax", "a"))
    case("the view sent elsewhere meanwhile", None, ("max", "a"), ("wait", 120), ("ws", 2))
    case("back, the view sent elsewhere", None, ("focus", "a"), ("wait", 900), ("unmax", "a"), ("wait", 120), ("ws", 3))
    case("two, one right after the other", None, ("focus", "a"), ("wait", 900), ("max", "a"), ("wait", 80), ("max", "b"))
    case("both back", None, ("unmax", "b"), ("wait", 80), ("unmax", "a"))
    case("three at once", None, ("max", "a"), ("max", "b"), ("max", "c"))
    case("all their workspace's: back to it", None, ("unmax", "a"), ("wait", 150), ("unmax", "c"), ("wait", 150), ("unmax", "b"))
    case("a neighbour goes meanwhile", "a", ("max", "a"), ("wait", 900), ("close", "c"), ("wait", 300), ("unmax", "a"))
    case("minimized while maximized", None, ("max", "a"), ("wait", 900), ("min", "a"), ("wait", 900), tray=("a",))
    case("out again", None, ("restore", "a"), ("wait", 900), tray=("a",))
    case("restored after that", "a", ("unmax", "a"))
    case("a new one meanwhile", None, ("max", "b"), ("wait", 100), ("open", "g"))
    case("and back beside", None, ("unmax", "b"))
print(plug("fixed"), plug("tiles"), sep="\n")
for p in procs.values():
    p.kill()
