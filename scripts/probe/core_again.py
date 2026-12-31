#!/usr/bin/env python3
"""What programs do when the core is replaced under them (docs/split-plan.md, section 18, step 2). Headless; about 40 s.

  core_again.py [CASE ...]        CORE=<binary>, KEEP=1: the run folder stays, with a picture of the screen before and after
  BETWEEN=1 core_again.py ...     each program (and xwayland-satellite) behind stillwater-between, TIMES=N: over N cores
  USE=1 BETWEEN=1 core_again.py CASE    one of between_use.py's: typed into and clicked on before and after, the core killed with its menu open
  MOVES=1 KEEP=1 BETWEEN=1 core_again.py CASE    one that draws all the time: does it still

  PEN=1 BETWEEN=1 core_again.py    an app that knows pens: a stroke before and after, the core killed with the pen on it

The listening socket is this script's, as stillwater-person's would be: programs connect to it and are handed on to the core's own, so
one that connects while there is no core waits. The core is killed (-9), a second later there is a new one. For each program: does its
process live on, and is there a window of its again."""
import ctypes.util, json, os, shutil, signal, socket, subprocess, sys, tempfile, threading, time

sys.dont_write_bytecode = True
here = os.path.realpath(os.path.dirname(__file__) + "/../..")
core = os.path.realpath(os.environ.get("CORE", here + "/target/release/stillwater-core"))
run = tempfile.mkdtemp(prefix="msc-again-", dir="/tmp")
for d in ("core", "home", "rt", "shots"):
    os.mkdir(f"{run}/{d}", 0o700)
hold = f"{run}/rt/wayland-hold"
links = []  # (program's end, core's end)
gone = threading.Event()


def pump(a, b):
    try:
        while True:
            data, fds, _, _ = socket.recv_fds(a, 65536, 64)
            if not data:
                break
            n = socket.send_fds(b, [data], fds) if fds else b.send(data)
            for f in fds:
                os.close(f)
            if n < len(data):
                b.sendall(data[n:])
    except OSError:
        pass
    for s in (a, b):
        try:
            s.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass


def core_socket():
    names = [n for n in os.listdir(f"{run}/core") if n.startswith("wayland-") and not n.endswith(".lock")]
    return f"{run}/core/{names[0]}" if names else None


def holder():
    l = socket.socket(socket.AF_UNIX)
    l.bind(hold)
    l.listen(128)
    while True:
        c, _ = l.accept()
        while True:  # no core: it waits, and so do those after it
            s = socket.socket(socket.AF_UNIX)
            try:
                s.connect(core_socket() or "/nonexistent")
                break
            except OSError:
                s.close()
                time.sleep(0.05)
        for p in ((c, s), (s, c)):
            threading.Thread(target=pump, args=p, daemon=True).start()


base = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "USER", "LOGNAME")}
base |= {"HOME": f"{run}/home", "XDG_DATA_DIRS": "/usr/local/share:/usr/share", "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent"}
core_log = open(f"{run}/core.log", "ab")
corep = None


def begin():
    global corep
    for n in os.listdir(f"{run}/core"):
        os.unlink(f"{run}/core/{n}")
    env = base | {"XDG_RUNTIME_DIR": f"{run}/core", "MYSHELL_CORE_HEADLESS": "1920x1080", "RUST_LOG": "info", "MYSHELL_CORE_HEADLESS_SHOTS": f"{run}/shots", "XDG_CONFIG_HOME": f"{run}/home/core",
                  "__GL_SHADER_DISK_CACHE_PATH": here + "/build/probe/shader-cache", "MESA_SHADER_CACHE_DIR": here + "/build/probe/shader-cache"}
    env["PATH"] = f"{run}/nobin:{env['PATH']}"
    os.makedirs(f"{run}/home/core/myshell-core", exist_ok=True)
    open(f"{run}/home/core/myshell-core/config.toml", "w").write("xwayland = false\n")
    corep = subprocess.Popen([core, "--headless", "--no-shell"], env=env, stdout=core_log, stderr=core_log)


def windows():
    env = base | {"XDG_RUNTIME_DIR": f"{run}/core", "WAYLAND_DISPLAY": os.path.basename(core_socket() or "x")}
    try:
        out = subprocess.run([core, "msg", "windows"], env=env, capture_output=True, text=True, timeout=5).stdout
        return out
    except subprocess.TimeoutExpired:
        return ""


def msg(*args):
    env = base | {"XDG_RUNTIME_DIR": f"{run}/core", "WAYLAND_DISPLAY": os.path.basename(core_socket() or "x")}
    subprocess.run([core, "msg", *map(str, args)], env=env, capture_output=True, timeout=20)
    time.sleep(0.15)


said = 0
states = []


def use(key, what, clicks, menus):
    """A click in the window's middle, a key, a right click; the menu stays open."""
    global said
    msg("realkey", 1)  # (an X11 menu stays open over the new core)
    msg("pointer", 960, 700)
    for how in ("press", "release"):
        msg("pointer", 961, 700, how)
    msg("realkey", key)
    msg("pointer", 965, 705)
    for how in ("press", "release"):
        msg("pointer", 965, 705, how, "right")
    time.sleep(0.7)
    title = next((w["title"] for w in json.loads(windows() or "[]")), "none")
    f = title.split()
    frames = int(f[-1].rstrip("-")) if f[-1].isdigit() else int(title.split("frames ")[1].split()[0]) if "frames " in title else 0
    ok = title.startswith(f"typed {what} clicks {clicks} menus {menus} ") and frames > said + 5
    said = frames
    print("PASS" if ok else "FAIL", f"{want[0]}: {title!r}, wanted {what} {clicks} {menus} and more frames")


def moves(name):
    if want[0] == "states":
        time.sleep(1)
        now = sorted((w["title"], w["floating"], w["maximized"], w["fullscreen"]) for w in json.loads(windows() or "[]"))
        states.append(now)
        print("PASS" if now and now == states[0] else "FAIL", "states:", name, now)
        return shot(name)
    shot(name + "-1")
    shot(name + "-2")
    pics = [open(f"{run}/shots/at-{name}-{i}.png", "rb").read() for i in (1, 2)]
    print("PASS" if pics[0] != pics[1] else "FAIL", f"{want[0]}: it moves, {name}")


def stroke(name, lift):
    """What the app logged of a pen that comes, draws, and maybe goes."""
    log = f"{run}/pen.log"
    n = len(open(log).read())
    for what, x, press in (("move", 900, 0), ("down", 900, 0.5), ("move", 940, 0.5)) + ((("up", 940, 0), ("gone", 0, 0)) if lift else ()):
        msg("pen", what, x, 600, press)
    time.sleep(0.3)
    got = open(log).read()[n:]
    print("PASS" if "pen in top" in got and "pen down" in got and "press 5" in got and ("pen up" in got) == lift else "FAIL", f"pen: {name}: {got!r}"[:700])


def shot(name):
    if not os.environ.get("KEEP"):
        return
    open(f"{run}/shots/shot", "w").close()
    time.sleep(1.5)
    for n in os.listdir(f"{run}/shots"):
        if n.endswith(".png") and not n.startswith("at-"):
            os.rename(f"{run}/shots/{n}", f"{run}/shots/at-{name}.png")


def count(text, what):
    return text.lower().count(what.lower())


gtk = "import gi; gi.require_version('Gtk','%s'); from gi.repository import Gtk, GLib\n"
gtk4 = gtk % "4.0" + "a=Gtk.Application(application_id='org.probe.gtk4')\na.connect('activate',lambda a:Gtk.ApplicationWindow(application=a,title='gtk4').present())\na.run()"
gtk3 = gtk % "3.0" + "GLib.set_prgname('org.probe.gtk3'); w=Gtk.Window(title='gtk3'); w.show_all(); Gtk.main()"
sdl = """
import ctypes as c, time, sys
s=c.CDLL('libSDL3.so.0'); s.SDL_CreateWindow.restype=c.c_void_p; s.SDL_CreateRenderer.restype=c.c_void_p; s.SDL_GetError.restype=c.c_char_p; s.SDL_GetCurrentVideoDriver.restype=c.c_char_p
s.SDL_SetAppMetadata(b'probe',b'1',b'org.probe.sdl3')
assert s.SDL_Init(0x20), s.SDL_GetError()
print(s.SDL_GetCurrentVideoDriver(), flush=True)
w=s.SDL_CreateWindow(b'sdl3'+sys.argv[1].encode(),400,300,c.c_uint64(0)); r=s.SDL_CreateRenderer(c.c_void_p(w),None); e=(c.c_uint32*64)()
print('window',w,'renderer',r,s.SDL_GetError(),flush=True)
while True:
    while s.SDL_PollEvent(e) and e[0]!=0x7f00: print('event',hex(e[0]),flush=True)
    s.SDL_SetRenderDrawColor(c.c_void_p(r),40,160,40,255); s.SDL_RenderClear(c.c_void_p(r)); s.SDL_RenderPresent(c.c_void_p(r)); time.sleep(.016)
"""
qt = f"{run}/qt_window"
qtlibs = [ctypes.util.find_library(n) or "" for n in ("Qt6Widgets", "Qt6Gui", "Qt6Core")]
chrome = ["google-chrome", "--no-first-run", "--no-default-browser-check", "--password-store=basic", "--disable-sync", "about:blank"]
code = ["code", "--new-window", "--disable-extensions", "--skip-welcome", "--skip-release-notes", "--wait", "--password-store=basic"]
cases = {  # name: argv, environment, what `msg windows` calls it, x11
    "qt6": ([qt, "a"], {}, "qt6a", 0),
    "qt6+reconnect": ([qt, "b"], {"QT_WAYLAND_RECONNECT": "1"}, "qt6b", 0),
    "sdl3": (["python3", "-c", sdl, "a"], {"SDL_VIDEODRIVER": "wayland"}, "sdl3a", 0),
    "sdl3, own frame": (["python3", "-c", sdl, "b"], {"SDL_VIDEODRIVER": "wayland", "SDL_VIDEO_WAYLAND_ALLOW_LIBDECOR": "0"}, "sdl3b", 0),
    "gtk4": (["python3", "-c", gtk4], {}, "org.probe.gtk4", 0),
    "gtk3": (["python3", "-c", gtk3], {}, "org.probe.gtk3", 0),
    "terminal (ptyxis)": (["ptyxis", "-s", "-T", "probe", "--", "sleep", "300"], {}, "ptyxis", 0),
    "chrome": (chrome + [f"--user-data-dir={run}/home/c1", "--ozone-platform=wayland", "--class=chromew"], {}, "chrome", 0),
    "code": (code + [f"--user-data-dir={run}/home/v1", "--ozone-platform=wayland"], {}, "code", 0),
    "chrome, X11": (chrome + [f"--user-data-dir={run}/home/c2", "--ozone-platform=x11", "--class=chromex"], {}, "chromex", 1),
    "xterm": (["xterm", "-class", "xtermx", "-e", "sleep", "300"], {}, "xtermx", 1),
}
cases["files"] = ([here + "/build/tools/files-neo/stillwater-files-neo"], {}, "files", 0)
cases["settings"] = ([here + "/build/tools/settings/stillwater-settings"], {}, "settings", 0)
# Any other program: `APP_ID=its.app.id core_again.py /path/to/program`; APP_HOME=DIR: its home folder (one that unpacks a lot: not in /tmp).
for n in sys.argv[1:]:
    if n.startswith("/"):
        cases[n] = ([n], {"XDG_SESSION_TYPE": "wayland", "HOME": os.environ.get("APP_HOME", f"{run}/home")}, os.environ.get("APP_ID", os.path.basename(n)), 0)
# REOPEN=1: those that ended are opened once more, as the card's "Open again" does: is what they showed back?
pages = {"chrome": ([f"file://{run}/home/first.html"], ["--restore-last-session"], "first page"), "code": ([f"{run}/home/first-folder"], [], "first-folder")}
if os.environ.get("REOPEN"):
    os.makedirs(f"{run}/home/first-folder", exist_ok=True)
    open(f"{run}/home/first.html", "w").write("<title>first page</title>one")
    for n, (page, _, _) in pages.items():
        cases[n] = ([a for a in cases[n][0] if a != "about:blank"],) + cases[n][1:]
if os.environ.get("USE"):
    sys.path.insert(0, here + "/scripts/probe")
    import between_use
    cases = between_use.cases(run, chrome)
if os.environ.get("MOVES"):
    sys.path.insert(0, here + "/scripts/probe")
    import between_use
    cases = between_use.moving
pens = bool(os.environ.get("PEN"))
if pens:
    cases = {"pen": ([here + "/build/probe/touch_probe", "100"], {"PROBE_PEN": "1", "PROBE_APP_ID": "probe.pen"}, "probe.pen", 0)}
between = [here + "/target/release/stillwater-between"] if os.environ.get("BETWEEN") else []
want = sys.argv[1:] or (list(pages) if os.environ.get("REOPEN") else [n for n in cases if n not in ("files", "settings")])  # (those of our own: only when named)


def alive(p):
    return p.poll() is None


def ended(p):
    r = p.poll()
    return "" if r is None else f"signal {-r}" if r < 0 else f"code {r}"


procs = {}
try:
    if any(n.startswith("qt6") for n in want):
        subprocess.run(["g++", "-O1", here + "/scripts/probe/qt_window.cpp", "-o", qt] + ["-l:" + l for l in qtlibs if l], check=True)
        for n in "ab":
            os.symlink(qt, f"{run}/qt6{n}")
            cases["qt6" if n == "a" else "qt6+reconnect"][0][0] = f"{run}/qt6{n}"
    threading.Thread(target=holder, daemon=True).start()
    begin()
    t0 = time.time()
    while not core_socket() and time.time() - t0 < 20:
        time.sleep(0.05)
    env = base | {"XDG_RUNTIME_DIR": f"{run}/rt", "WAYLAND_DISPLAY": "wayland-hold", "QT_QPA_PLATFORM": "wayland", "GDK_BACKEND": "wayland", "GTK_A11Y": "none", "NO_AT_BRIDGE": "1"}
    satellite = None
    display = f":{100 + os.getpid() % 800}"  # (several of these at once)
    if any(cases[c][3] for c in want):
        satellite = subprocess.Popen(between + ["xwayland-satellite", display], env=env, stdout=open(f"{run}/satellite.log", "w"), stderr=subprocess.STDOUT)
        time.sleep(1)
    for n in want:
        argv, extra, _, x = cases[n]
        e = env | extra
        if x:
            e["DISPLAY"] = display
            del e["WAYLAND_DISPLAY"]
        # A bus each: single-instance programs would find one another.
        page = pages[n][0] if os.environ.get("REOPEN") else []
        procs[n] = subprocess.Popen(["dbus-run-session", "--"] + (between if not x else []) + argv + page, env=e, stdout=open(f"{run}/{os.path.basename(n)}.log", "w"), stderr=subprocess.STDOUT, start_new_session=True)
    t0 = time.time()
    while time.time() - t0 < 14:
        time.sleep(1)
        w = windows()
        if all(count(w, cases[n][2]) for n in want):
            break
    if os.environ.get("REOPEN"):
        time.sleep(6)  # (what is open is written down a few seconds later)
        print("before:", [n for n in want if count(windows(), pages[n][2])])
    before = {n: (alive(procs[n]), count(windows(), cases[n][2])) for n in want}
    used = bool(os.environ.get("USE"))
    if used:
        time.sleep(1.5)
        use(30, "a", 1, 1)
    if os.environ.get("MOVES"):
        moves("core 1")
    if pens:
        time.sleep(1)
        stroke("core 1", False)
        n = len(open(f"{run}/pen.log").read())
    shot("before")
    for turn in range(int(os.environ.get("TIMES", "1"))):
        corep.kill()
        corep.wait()
        time.sleep(1)
        begin()
        time.sleep(4 if used or pens or os.environ.get('MOVES') else 9)
        if used:
            shot(f"again{turn}")
            use((48, 46, 32)[turn], "abcd"[: turn + 2], turn + 2, turn + 2)
        if pens:
            got = open(f"{run}/pen.log").read()[n:]
            print("PASS" if "pen out" in got and "pen removed" in got else "FAIL", f"pen: it went with its core: {got!r}")
            stroke(f"core {turn + 2}", True)
        if os.environ.get("MOVES"):
            moves(f"core {turn + 2}")
    if os.environ.get("TIMES") == "0":  # (the core stays: does it live so long by itself)
        time.sleep(9)
    shot("after")
    w = windows()
    print(f"{'':20} {'before':>8} {'after: process':>16} {'window':>8}")
    for n in want:
        a, k = before[n]
        print(f"{n:20} {'window' if k else 'none' if a else 'ENDED':>8} {'lives' if alive(procs[n]) else 'ended ' + ended(procs[n]):>16} {'yes' if count(w, cases[n][2]) else 'no':>8}")
    if os.environ.get("REOPEN"):
        for n in want:
            argv, extra, _, _ = cases[n]
            procs[n + " again"] = subprocess.Popen(["dbus-run-session", "--"] + [a for a in argv if a != "--new-window"] + pages[n][1], env=env | extra, stdout=open(f"{run}/{n}-again.log", "w"),
                                                   stderr=subprocess.STDOUT, start_new_session=True)
        time.sleep(9)
        w = windows()
        for n in want:
            print(f"{n}, opened again: what it showed is", "back" if count(w, pages[n][2]) else "gone")
    if satellite:
        print("xwayland-satellite", "lives" if alive(satellite) else "ended " + ended(satellite))
    open(f"{run}/windows.json", "w").write(w)
finally:
    for p in procs.values():
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    for p in (corep, locals().get("satellite")):
        if p and p.poll() is None:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
    if os.environ.get("KEEP"):
        print("kept:", run)
    else:
        for m in [l.split()[1] for l in open("/proc/mounts") if l.split()[1].startswith(run)]:  # (gvfs, a portal's)
            subprocess.run(["fusermount3", "-uz", m])
        shutil.rmtree(run, ignore_errors=True)
