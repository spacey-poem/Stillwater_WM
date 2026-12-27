#!/usr/bin/env python3
"""A stand-in for myshell-userswitchd for scripts/probe/display.sh: no root, no PAM. Its people are all this
account; PERSON starts `stillwater-person` as the real one does (its socket at 3, a clean environment).

  display_helper.py RUN SOCKET PERSON_EXE [NAME=UID ...]      the password is "abc", the log RUN/helper.log
HELPER_SESSION=PATH: that instead, with --person (the installed stillwater-session).
A person's process whose core is gone says AGAIN and waits for the next core, as with the real one (HELPER_AGAIN seconds for one to
come, 4 here; the second core in ten minutes: ERR enough).
RUN/elsewhere: PERSON answers `ERR elsewhere` while it exists; RUN/slow: UNLOCK takes a second more."""
import os, secrets, select, signal, socket, struct, subprocess, sys, threading, time

run, path, exe = sys.argv[1:4]
people = [a.split("=") for a in sys.argv[4:]]
session = os.environ.get("HELPER_SESSION")
sessions = {}  # name -> token, person process, bus
lock = threading.Lock()
again_seconds = float(os.environ.get("HELPER_AGAIN", 4))
core = {"pid": 0, "fd": -1, "counted": False, "meant": False}
display = {}  # pid -> pidfd of the core and its login screen
cores_gone = []


def ended(fd, ms=0):
    return fd < 0 or bool(select.select([fd], [], [], ms / 1000)[0])


def in_vain():
    alive = time.monotonic()
    while True:
        time.sleep(0.25)
        with lock:
            if any(not ended(f) for f in display.values()) or not any("waiting" in s for s in sessions.values()):
                alive = time.monotonic()
            elif time.monotonic() - alive > again_seconds:
                for n, s in sessions.items():
                    if "waiting" in s:
                        log(f"{n}: no core came")
                        s["enough"] = True
                        s.pop("waiting").close()


def again(c, pid, say):
    n = next((n for n, s in sessions.items() if "person" in s and s["person"].pid == pid and s["person"].poll() is None), None)
    if not n:
        return say("ERR denied")
    s = sessions[n]
    if not s.get("enough") and not ended(core["fd"], 2000):
        return say("ERR core")
    if not core["counted"]:
        core["counted"] = True
        core["meant"] = time.monotonic() <= core.pop("restarting", 0)
        if not core["meant"]:
            cores_gone.append(time.monotonic())
    if s.get("enough") or not core["meant"] and len([t for t in cores_gone if time.monotonic() - t < 600]) >= 2:
        s["enough"] = True
        log(f"{n}: enough")
        return say("ERR enough")
    ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    s["waiting"] = ours
    log(f"{n} waits")
    socket.send_fds(c, [b"OK\n"], [theirs.fileno()])
    theirs.close()
logfile = open(f"{run}/helper.log", "a", buffering=1)


def log(line):
    logfile.write(f"{time.monotonic():.2f} {line}\n")


def person(name):
    rt = f"{run}/{name}"
    os.makedirs(rt, mode=0o700, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if k.startswith("PERSON_")}
    env = {k[7:]: v for k, v in env.items()}
    env.update(MYSHELL_TEST_UID=dict(people)[name], XDG_RUNTIME_DIR=rt, USER=name, LOGNAME=name, HOME=f"{run}/home-{name}", STILLWATER_AGAIN_SOCKET=path)
    os.makedirs(env["HOME"], exist_ok=True)
    bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--nopidfile", f"--address=unix:path={rt}/bus"], env=env)
    env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={rt}/bus"
    ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    r, w = theirs.fileno(), 3

    def three():
        os.setsid()
        os.dup2(r, w) if r != w else os.set_inheritable(w, True)

    p = subprocess.Popen([session, "--person"] if session else [exe, f"{run}/setup.sh"], env=env, preexec_fn=three, pass_fds=(3,), stdin=subprocess.DEVNULL,
                         stdout=open(f"{run}/person-{name}.log", "a"), stderr=subprocess.STDOUT)
    theirs.close()
    sessions[name] |= {"person": p, "bus": bus}
    return ours


def end(name):
    s = sessions.pop(name, None)
    if s and "waiting" in s:
        s["waiting"].close()
    for k in ("person", "bus"):
        if s and k in s:
            try:
                s[k].wait(5) if k == "person" else s[k].terminate()
            except subprocess.TimeoutExpired:
                log(f"{name}'s process had to be killed")
                s[k].kill()
            s[k].wait()


def serve(c):
    line = b""
    while not line.endswith(b"\n"):
        b = c.recv(4096)
        if not b:
            return
        line += b
    cmd, *w = line.decode().strip().split(" ")
    say = lambda t: c.sendall((t + "\n").encode())
    names = [n for n, _ in people]
    log(cmd + (" " + w[0] if w else ""))
    pid = struct.unpack("3i", c.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))[0]
    if cmd == "AGAIN":
        with lock:
            return again(c, pid, say)
    if cmd != "PIN" and pid not in display:
        try:
            display[pid] = os.pidfd_open(pid)
        except OSError:
            pass
    if cmd == "LIST":
        say("OK remember=1 background_audio=mute")
        for n, uid in people:
            say(f"USER {n} {uid} {int(n in sessions and not sessions[n].get('enough', False))} {n.capitalize()} Example")
        return say("END")
    if cmd == "RESTARTING":
        core["restarting"] = time.monotonic() + 10
        return say("OK")
    if cmd == "ONSCREEN" and w == ["-"]:
        return say("OK")
    if cmd == "POWER":
        return say("OK")
    if not w or w[0] not in names:
        return say("ERR unknown-user")
    n = w[0]
    with lock:
        if cmd == "UNLOCK":
            time.sleep(1.2 if os.path.exists(f"{run}/slow") else 0.2)
            if w[1:] != ["abc"]:
                return say("ERR auth")
            sessions.setdefault(n, {"token": secrets.token_hex(16)})
            return say("OK " + sessions[n]["token"])
        if cmd == "ONSCREEN":
            return say("OK" if n in sessions and w[1:] == [sessions[n]["token"]] else "ERR token")
        if cmd == "LOGOUT":
            end(n)
            return say("OK")
        if cmd == "PERSON":
            if n not in sessions:
                return say("ERR locked")
            if w[1:] != [sessions[n]["token"]]:
                return say("ERR token")
            if os.path.exists(f"{run}/elsewhere"):
                return say("ERR elsewhere")
            core.update(pid=pid, fd=os.pidfd_open(pid), counted=False)
            if "waiting" in sessions[n] and sessions[n]["person"].poll() is None:
                s = sessions[n].pop("waiting")
                log(f"{n} goes on")
                socket.send_fds(c, [b"OK\n"], [s.fileno()])
                return s.close()
            if "person" in sessions[n]:  # one that ended by itself
                t = sessions[n]["token"]
                end(n)
                sessions[n] = {"token": t}
            s = person(n)
            socket.send_fds(c, [b"OK\n"], [s.fileno()])
            return s.close()
    say("ERR unknown-command")


def handle(c):
    try:
        serve(c)
    except OSError as e:
        log(f"lost: {e}")
    finally:
        c.close()


def stop(*_):
    for n in list(sessions):
        s = sessions[n]
        if "person" in s:
            s["person"].terminate()
        end(n)
    os._exit(0)


signal.signal(signal.SIGTERM, stop)
l = socket.socket(socket.AF_UNIX)
l.bind(path)
l.listen(16)
threading.Thread(target=in_vain, daemon=True).start()
while True:
    c, _ = l.accept()
    threading.Thread(target=handle, args=(c,), daemon=True).start()
