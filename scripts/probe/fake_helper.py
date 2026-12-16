#!/usr/bin/env python3
# A stand-in for myshell-userswitchd (system/userswitch/) in headless runs:
# one account "bob" (uid 2000, password "secret"). START makes bob's two
# listening sockets in the run folder (bob-wl: Wayland, bob-wm.sock: his
# myshell-wm.sock) and hands them over like the real helper (SCM_RIGHTS).
# Every request is logged to helper.log, passwords left out.
#   fake_helper.py RUN_DIR      (the core runs with
#                                MYSHELL_USER_SWITCH_SOCKET=RUN_DIR/helper.sock)
import os, socket, sys

run = sys.argv[1]
path = os.path.join(run, "helper.sock")
log = open(os.path.join(run, "helper.log"), "a", buffering=1)
unlocked = False
try:
    os.unlink(path)
except FileNotFoundError:
    pass
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen(4)


def listener(name):
    p = os.path.join(run, name)
    try:
        os.unlink(p)
    except FileNotFoundError:
        pass
    s = socket.socket(socket.AF_UNIX)
    s.bind(p)
    s.listen(16)
    return s


while True:
    c, _ = srv.accept()
    line = b""
    while not line.endswith(b"\n"):
        got = c.recv(4096)
        if not got:
            break
        line += got
    words = line.decode(errors="replace").strip().split(" ")
    cmd, user = words[0], (words[1] if len(words) > 1 else "")
    log.write(f"{cmd} {user}\n")
    if cmd == "LIST":
        c.sendall(f"OK remember=0 background_audio=play\nUSER bob 2000 {int(unlocked)} Bob\nEND\n".encode())
    elif user != "bob":
        c.sendall(b"ERR unknown-user\n")
    elif cmd == "UNLOCK":
        ok = len(words) > 2 and " ".join(words[2:]) == "secret"
        unlocked = unlocked or ok
        c.sendall(b"OK\n" if ok else b"ERR auth\n")
    elif cmd == "START":
        wl, wm = listener("bob-wl"), listener("bob-wm.sock")
        socket.send_fds(c, [b"OK\n"], [wl.fileno(), wm.fileno()])
        wl.close()
        wm.close()
    elif cmd in ("GRANT", "LOGOUT"):
        if cmd == "LOGOUT":
            unlocked = False
        c.sendall(b"OK\n")
    else:
        c.sendall(b"ERR unknown\n")
    c.close()
