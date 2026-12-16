#!/usr/bin/env python3
# A stand-in for the shell's palette providers (CommandPaletteManager's
# mirror, MyShell repo core/commandpalette.cpp): pushes SHELL_PALETTE lines
# like the shell does, answers `palette sync`, records `palette activate` in
# Recent the way activateMirrored does, and prints every palette event.
#
#   palette_feed.py SECONDS [--caps] [--topbar]
#
# --caps also says SHELL_CAPS compositor_input (as the real shell does), so
# the Skia bar takes the input and the core's palette takes over
# (EVENT:SHELL_FLAG skia_palette).
#
# The apps are this machine's .desktop files (so a search runs over a real
# number of items); the rest is a small sample of each module's shape:
# Settings (a tree of values with aliases and an Open in Settings menu),
# Scratchpad (a query row), Downloads (thumb: icons, a detail row), This App
# (a menu tree searched deep), Running Apps.
import configparser, glob, os, socket, sys, time
from urllib.parse import quote, unquote

def enc(s):
    return quote(s, safe="-_.~")

def entry(e):
    return ",".join([enc(e.get("id", "")), enc(e.get("text", "")), enc(e.get("desc", "")), enc(e.get("icon", "")),
                     enc(e.get("action", "")), "1" if e.get("compact") else "0"])

def entries(lst, sep):
    return sep.join(entry(e) for e in lst) if lst else "-"

def nested(d):
    return ";".join(enc(k) + "=" + entries(v, "/") for k, v in d.items()) if d else "-"

def apps():
    out, seen = [], set()
    for path in sorted(glob.glob("/usr/share/applications/*.desktop") + glob.glob(os.path.expanduser("~/.local/share/applications/*.desktop"))):
        cp = configparser.RawConfigParser(strict=False, interpolation=None)
        try:
            cp.read(path, encoding="utf-8")
            d = cp["Desktop Entry"]
        except Exception:
            continue
        if d.get("NoDisplay", "false") == "true" or d.get("Type", "Application") != "Application" or "Name" not in d:
            continue
        aid = os.path.basename(path)
        if aid in seen:
            continue
        seen.add(aid)
        out.append({"id": aid, "text": d["Name"], "desc": d.get("Comment", ""), "icon": d.get("Icon", ""), "action": aid})
    return out

APPS = apps()
PROVIDERS = {
    "provider_1": ("AppLauncher", APPS,
                   {a["id"]: [{"id": "open", "text": "Open", "icon": "open_in_new", "action": a["id"]},
                              {"id": "details", "text": "Details", "icon": "info", "action": "details:" + a["id"]}] for a in APPS[:40]},
                   {}),
    "provider_2": ("Downloads",
                   [{"id": "/home/u/Downloads/photo.jpg", "text": "photo.jpg", "desc": "2.1 MB · Today", "icon": "thumb:/usr/share/backgrounds/default.png", "action": "/home/u/Downloads/photo.jpg"},
                    {"id": "/home/u/Downloads/report.pdf", "text": "report.pdf", "desc": "340 kB · Yesterday", "icon": "application-pdf", "action": "/home/u/Downloads/report.pdf"}],
                   {"/home/u/Downloads/report.pdf": [{"id": "open", "text": "Open", "icon": "open_in_new", "action": "/home/u/Downloads/report.pdf"},
                                                     {"id": "reveal", "text": "Show in Folder", "icon": "folder_open", "action": "reveal:/home/u/Downloads/report.pdf"},
                                                     {"id": "by", "text": "Downloaded by Firefox", "icon": "download"}]},
                   {}),
    "provider_3": ("Running Apps",
                   [{"id": "win:1", "text": "Switch to Firefox", "desc": "GitHub - Mozilla Firefox", "icon": "firefox", "action": "focus:1", "compact": True},
                    {"id": "win:1:close", "text": "Close Firefox", "icon": "firefox", "action": "close:1", "compact": True}],
                   {}, {}),
    "provider_4": ("Settings Timer",
                   [{"id": "timer:dark", "text": "Dark mode", "desc": "Change for a while", "icon": "symbol:dark_mode", "action": "settimer:dark"}],
                   {}, {}),
    "provider_5": ("Settings",
                   [{"id": "setting:dark", "text": "Dark mode", "desc": "Appearance · On", "icon": "symbol:dark_mode", "action": "setting:dark"},
                    {"id": "setting:dim", "text": "Screen dim", "desc": "Power · 2 min", "icon": "symbol:brightness_low", "action": "setting:dim"},
                    {"id": "setting:warmth", "text": "Warmth", "desc": "Display · 6500 K", "icon": "symbol:thermostat", "action": "setting:warmth"}],
                   {"setting:dark": [{"id": "open", "text": "Open in Settings", "icon": "settings", "action": "opensettings:appearance"}]},
                   {"setting:dark": [{"id": "dark:0", "text": "Off", "desc": "Light theme", "icon": "symbol:radio_button_unchecked", "action": "setval:dark:0"},
                                     {"id": "dark:1", "text": "On", "desc": "Current", "icon": "symbol:radio_button_checked", "action": "setval:dark:1"}],
                    "setting:dim": [{"id": "dim:60", "text": "1 min", "action": "setval:dim:60"}, {"id": "dim:120", "text": "2 min", "desc": "Current", "action": "setval:dim:120"},
                                    {"id": "dim:300", "text": "5 min", "action": "setval:dim:300"}, {"id": "dim:0", "text": "Never", "action": "setval:dim:0"}],
                    "setting:warmth": [{"id": "w:6500", "text": "6500 K", "desc": "Current", "action": "setval:warmth:6500"},
                                       {"id": "w:4500", "text": "4500 K", "desc": "Night light", "action": "setval:warmth:4500"}]}),
    "provider_6": ("Scratchpad",
                   [{"id": "continue", "text": "Continue current page", "desc": "Shopping list", "icon": "symbol:edit_note", "action": "continue"},
                    {"id": "new", "text": "New page", "icon": "symbol:note_add", "action": "new"},
                    {"id": "search", "text": "Search the scratchpad", "icon": "symbol:search", "action": "query:search"}],
                   {}, {}),
    "provider_7": ("This App",
                   [{"id": "app", "text": "Firefox", "icon": "firefox"}, {"id": "edit", "text": "Edit", "icon": "symbol:edit"}],
                   {}, {"app": [{"id": "win:new", "text": "New Window", "action": "win:new"}, {"id": "win:quit", "text": "Quit", "action": "win:quit"}],
                        "edit": [{"id": "m:1", "text": "Undo", "desc": "Ctrl+Z", "action": "menu:1"}, {"id": "m:2", "text": "Paste", "desc": "Ctrl+V", "action": "menu:2"}]}),
}
recent = []  # [pid, item, ms]

def meta():
    cats = {"apps": "AppLauncher", "appn": "AppLauncher", "download": "Downloads", "dwnl": "Downloads", "running": "Running Apps",
            "rung": "Running Apps", "setting": "Settings", "settings": "Settings", "stng": "Settings", "timer": "Settings Timer",
            "timr": "Settings Timer", "scratchpad": "Scratchpad", "scpd": "Scratchpad", "scra": "Scratchpad", "calc": "Calculator",
            "this": "This App", "file": "Unified Files"}
    groups = [("AppLauncher", "", "apps"), ("Downloads", "", "dwnl"), ("Running Apps", "", "rung"), ("Settings", "", "stng"),
              ("Settings Timer", "s", "timr"), ("Scratchpad", "", "scpd"), ("Calculator", "", "calc"), ("This App", "str", "this")]
    return "SHELL_PALETTE meta " + ";".join(enc(k) + "=" + enc(v) for k, v in cats.items()) + " " + \
        ";".join(enc(g) + "," + enc(f) + "," + enc(a) for g, f, a in groups)

def provider_line(pid):
    group, items, ctx, kids = PROVIDERS[pid]
    return "SHELL_PALETTE provider %s %s %s %s %s" % (enc(pid), enc(group), entries(items, ";"), nested(ctx), nested(kids))

def recent_line():
    return "SHELL_PALETTE recent " + (";".join("%s,%s,%d" % (enc(p), enc(i), t) for p, i, t in recent) or "-")

def timers_catalog():
    # SHELL_TIMERS catalog: key,name,category,icon,description,value:label|...,current,currentLabel,suggested,timerId
    cs = [("dark", "Dark mode", "Appearance", "dark_mode", "Light or dark theme", [(0, "Off"), (1, "On")], 1, "On", 0),
          ("dim", "Screen dim", "Power", "brightness_low", "Idle dim delay", [(60, "1 min"), (120, "2 min"), (300, "5 min"), (0, "Never")], 120, "2 min", 0)]
    recs = [",".join([enc(k), enc(n), enc(c), enc(i), enc(d), "|".join("%d:%s" % (v, enc(l)) for v, l in o), str(cur), enc(cl), str(sg), ""])
            for k, n, c, i, d, o, cur, cl, sg in cs]
    return "SHELL_TIMERS timers \nSHELL_TIMERS catalog " + ";".join(recs)

def sync(s):
    lines = ["SHELL_PALETTE reset", meta()] + [provider_line(p) for p in PROVIDERS] + [recent_line()]
    s.sendall(("\n".join(lines) + "\n" + timers_catalog() + "\n").encode())
    print("pushed", len(PROVIDERS), "providers,", sum(len(v[1]) for v in PROVIDERS.values()), "items,",
          sum(len(l) for l in lines), "bytes", flush=True)

s = socket.socket(socket.AF_UNIX)
s.connect(os.environ.get("MYSHELL_WM_SOCKET") or os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO palette-feed %d\n" % os.getpid())
if "--topbar" in sys.argv:
    s.sendall(b"SET_SHELL_LAYOUT topbar\n")
if "--caps" in sys.argv:
    s.sendall(b"SHELL_CAPS compositor_input\n")
sync(s)
s.settimeout(0.2)
args = [a for a in sys.argv[1:] if not a.startswith("--")]
end, buf = time.time() + float(args[0] if args else 30), b""
while time.time() < end:
    try:
        chunk = s.recv(1 << 20)
        if not chunk:
            break
        buf += chunk
    except socket.timeout:
        continue
    *lines, buf = buf.split(b"\n")
    for raw in lines:
        line = raw.decode(errors="replace")
        if line.startswith("EVENT:SHELL_FLAG skia_palette"):
            print("heard", line[6:], flush=True)
        if line.startswith("EVENT:SHELL_OPEN timer "):
            print("heard", line[23:], flush=True)
        if not line.startswith("EVENT:SHELL_OPEN palette"):
            continue
        words = line.split(" ")[2:]
        print("heard", " ".join([words[0]] + [unquote(w) for w in words[1:]]), flush=True)
        if words[0] == "sync":
            sync(s)
        elif words[0] == "activate" and len(words) >= 5 and words[4] != "-":
            pid, item = unquote(words[1]), unquote(words[4])
            recent[:] = [r for r in recent if not (r[0] == pid and r[1] == item)]
            recent.insert(0, [pid, item, int(time.time() * 1000)])
            del recent[5:]
            s.sendall((recent_line() + "\n").encode())
time.sleep(0.2)
