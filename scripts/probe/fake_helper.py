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
TOKEN = "0123456789abcdef0123456789abcdef"  # UNLOCK's, wanted back to act as bob
try:
    os.unlink(path)
except FileNotFoundError:
    pass
srv = socket.socket(socket.AF_UNIX)
srv.bind(path)
srv.listen(4)


pins, wrong = {}, 0  # account: PIN; wrong ones in a row


def pin(user, words):  # userswitchd's PIN requests, for any account; the password is "secret"
    global wrong
    verb, rest = words[0] if words else "", words[1:]
    if verb == "?":
        return f"OK {len(pins.get(user, ''))} {max(0, 3 - wrong)}"
    if verb == "CLEAR":
        pins.pop(user, None)
        return "OK"
    if verb == "CHECK":
        if wrong >= 3 or user not in pins:
            return "ERR password"
        ok = rest == [pins[user]]
        wrong = 0 if ok else wrong + 1
        return "OK" if ok else "ERR auth"
    if verb in ("SET", "ALLOW"):
        if rest[-1:] != ["secret"] and verb == "SET":
            return "ERR auth"
        if verb == "SET":
            pins[user] = rest[0]
        wrong = 0
        return "OK"
    return "ERR usage"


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
    elif cmd == "PIN":
        c.sendall((pin(user, words[2:]) + "\n").encode())
    elif user not in ("bob", "2000"):  # the plugin's name for a uid without an account, after a reload
        c.sendall(b"ERR unknown-user\n")
    elif cmd == "UNLOCK":
        ok = len(words) > 2 and " ".join(words[2:]) == "secret"
        unlocked = unlocked or ok
        c.sendall(f"OK {TOKEN}\n".encode() if ok else b"ERR auth\n")
    elif cmd in ("START", "GRANT", "SETTINGSD", "USERBUS") and words[2:3] != [TOKEN]:
        log.write("  refused: no token\n")
        c.sendall(b"ERR token\n")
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
