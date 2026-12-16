#!/usr/bin/env python3
# A myshell-wm.sock client for tests: says HELLO, sends each argument as a
# command line, listens for SECONDS and prints what came back (EVENT: lines
# and LOCKED; the chatty ones left out; GET_WINDOWS JSON summarized).
#   sock.py SECONDS [COMMAND...]
import json, os, socket, sys, time

s = socket.socket(socket.AF_UNIX)
s.connect(os.environ.get("MYSHELL_WM_SOCKET") or os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test %d\n" % os.getpid())
for c in sys.argv[2:]:
    s.sendall(c.encode() + b"\n")
s.settimeout(0.2)
end, buf = time.time() + float(sys.argv[1]), b""
while time.time() < end:
    try:
        buf += s.recv(1 << 20)
    except socket.timeout:
        pass
quiet = ("EVENT:WINDOWS_CHANGED", "EVENT:PING", "EVENT:SCROLL_STATE")
for line in buf.decode(errors="replace").splitlines():
    if line.startswith("{"):
        j = json.loads(line)
        print("WINDOWS workspaces", len(j["workspaces"]), "active", j.get("active"), [len(w["windows"]) for w in j["workspaces"]])
    elif (line.startswith("EVENT:") or line == "LOCKED") and not line.startswith(quiet):
        print(line[:160])
time.sleep(0.2)  # the server drops unread data on a quick hang-up
