#!/usr/bin/env python3
"""myshell-vault end to end, in a throwaway folder: make, unlock, write, read, rename, delete, lock,
open again, a wrong password, a new password, --check, --info, a second unlock refused, and upload
progress as Google Drive reports it (user.myshell.drive.pending on each object), including the
wait after locking. Needs FUSE (fusermount3). Run it under dbus-run-session so its tray icon stays
off your own bar:

    dbus-run-session -- python3 tools/vault/tests/vault_e2e.py build/tools/files-neo/myshell-vault
"""
import json
import os
import subprocess
import sys
import tempfile
import time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/tools/files-neo/myshell-vault")
fails = 0


def check(cond, what):
    global fails
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        fails += 1


def wait(pred, secs=10.0):
    end = time.time() + secs
    while time.time() < end:
        try:
            if pred():
                return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


def run(args, password=None, env=None):
    p = subprocess.run([BIN] + args, input=(password + "\n") if password is not None else "",
                       capture_output=True, text=True, timeout=120, env=env)
    return p.returncode, p.stdout.strip()


def mounted(mp):
    with open("/proc/self/mountinfo") as f:
        return any(line.split()[4] == mp for line in f)


def status(state):
    with open(os.path.join(state, "status.json")) as f:
        return json.load(f)


def objects(src):
    out = []
    for root, _, files in os.walk(os.path.join(src, "f")):
        out += [os.path.join(root, n) for n in files]
    return out


def vault_pid(state):
    try:
        return status(state)["pid"]
    except (OSError, ValueError, KeyError):
        return None


def alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


tmp = tempfile.mkdtemp(prefix="vault-e2e-")
src, mp, state = (os.path.join(tmp, d) for d in ("source", "mnt", "state"))
env = dict(os.environ, XDG_RUNTIME_DIR=os.path.join(tmp, "run"))
os.makedirs(env["XDG_RUNTIME_DIR"], mode=0o700)


def unlock(pw, *extra, e=env):
    return run(["--source", src, "--mountpoint", mp, "--state-dir", state, "--name", "Test vault", *extra], pw, e)


def lock():
    pid = vault_pid(state)
    subprocess.run(["fusermount3", "-u", mp], check=False)
    return pid


try:
    rc, out = run(["--info", "--source", src])
    check(rc == 1 and "no vault.enc" in out, "--info: nothing there yet")
    rc, out = unlock("hunter2")
    check(rc == 1 and out.startswith("error missing:"), "unlocking nothing: " + out)

    # Made, mounted
    rc, out = unlock("hunter2", "--create")
    check(rc == 0 and out == "ok", "made: " + out)
    check(mounted(mp), "mounted")
    check(os.path.exists(os.path.join(src, "vault.enc")), "vault.enc in the source")
    rc, out = run(["--info", "--source", src])
    check(rc == 0 and "Argon2id 128 MiB" in out, "--info: " + out.splitlines()[0] if out else "--info")

    # Files in and out
    secret = b"the plans are under the mat " * 100
    big = os.urandom(3 * 1024 * 1024 + 17)
    os.makedirs(os.path.join(mp, "docs/deep"))
    with open(os.path.join(mp, "docs/plan.txt"), "wb") as f:
        f.write(secret)
    with open(os.path.join(mp, "docs/deep/big.bin"), "wb") as f:
        f.write(big)
    with open(os.path.join(mp, "docs/plan.txt"), "rb") as f:
        check(f.read() == secret, "a small file reads back")
    with open(os.path.join(mp, "docs/deep/big.bin"), "rb") as f:
        f.seek(2 * 1024 * 1024 + 5)
        check(f.read(4096) == big[2 * 1024 * 1024 + 5:2 * 1024 * 1024 + 5 + 4096], "a big file reads from the middle")
    with open(os.path.join(mp, "docs/plan.txt"), "ab") as f:
        f.write(b"!")
    check(os.path.getsize(os.path.join(mp, "docs/plan.txt")) == len(secret) + 1, "appended")
    os.truncate(os.path.join(mp, "docs/deep/big.bin"), 1000)
    with open(os.path.join(mp, "docs/deep/big.bin"), "rb") as f:
        check(f.read() == big[:1000], "truncated")
    os.rename(os.path.join(mp, "docs/plan.txt"), os.path.join(mp, "docs/plan-v2.txt"))
    check(sorted(os.listdir(os.path.join(mp, "docs"))) == ["deep", "plan-v2.txt"], "renamed")
    # An app's save: a temporary renamed over the file
    with open(os.path.join(mp, "docs/.plan-v2.txt.tmp"), "wb") as f:
        f.write(b"rewritten")
    os.rename(os.path.join(mp, "docs/.plan-v2.txt.tmp"), os.path.join(mp, "docs/plan-v2.txt"))
    with open(os.path.join(mp, "docs/plan-v2.txt"), "rb") as f:
        check(f.read() == b"rewritten", "replaced by rename")
    with open(os.path.join(mp, "gone.txt"), "w") as f:
        f.write("x")
    os.unlink(os.path.join(mp, "gone.txt"))
    check(not os.path.exists(os.path.join(mp, "gone.txt")), "deleted")

    # Nothing in the clear at the source
    leaked = False
    for root, _, files in os.walk(src):
        for n in files:
            with open(os.path.join(root, n), "rb") as f:
                if b"the plans are under" in f.read() or b"rewritten" in open(os.path.join(root, n), "rb").read():
                    leaked = True
    check(not leaked, "the source holds no plain text")
    check(len(objects(src)) == 2, "one encrypted copy a file (%d)" % len(objects(src)))

    # status.json: settles at nothing pending (a local folder: synced)
    check(wait(lambda: status(state)["mounted"] and status(state)["uploading"] == 0
               and not status(state)["indexPending"], 15), "status.json settles")

    # A second unlock of the same vault is refused (the first is mounted)
    os.makedirs(mp + "2", exist_ok=True)
    rc, out = run(["--source", src, "--mountpoint", mp + "2", "--state-dir", state], "hunter2", env)
    check(rc == 1 and out.startswith("error mount:"), "a second unlock: " + out)

    pid = lock()
    check(wait(lambda: not alive(pid), 15), "locked: the process is gone")
    check(not mounted(mp), "unmounted")
    check(wait(lambda: not status(state)["running"], 5), "status.json says not running")

    # Wrong, then right
    rc, out = unlock("hunter3")
    check(rc == 1 and out.startswith("error password:"), "wrong password: " + out)
    rc, out = unlock("hunter2")
    check(rc == 0 and out == "ok", "right password")
    with open(os.path.join(mp, "docs/plan-v2.txt"), "rb") as f:
        check(f.read() == b"rewritten", "files kept")
    with open(os.path.join(mp, "docs/deep/big.bin"), "rb") as f:
        check(f.read() == big[:1000], "the truncated file kept")

    # A new password
    try:
        os.setxattr(mp, "user.myshell.vault.password", b"wrong\0newpass")
        check(False, "a new password needs the old one")
    except OSError:
        check(True, "a new password needs the old one")
    os.setxattr(mp, "user.myshell.vault.password", b"hunter2\0newpass")
    check(wait(lambda: not status(state)["indexPending"], 15), "the new header saved")
    pid = lock()
    check(wait(lambda: not alive(pid), 15), "locked again")
    rc, out = unlock("hunter2")
    check(rc == 1 and out.startswith("error password:"), "the old password no longer opens it")

    # --check: reads only
    before = sorted(os.listdir(src))
    rc, out = run(["--check", "--source", src], "newpass")
    check(rc == 0 and "OK:" in out, "--check: " + out.splitlines()[-1] if out else "--check")
    check(sorted(os.listdir(src)) == before, "--check wrote nothing")
    rc, out = run(["--check", "--source", src], "hunter2")
    check(rc == 1 and "FAIL" in out, "--check, wrong password")

    # Google Drive's uploads: the pending attribute on each object, followed until it's gone.
    denv = dict(env, MYSHELL_VAULT_PLACE="drive")
    rc, out = unlock("newpass", e=denv)
    check(rc == 0, "unlocked as if in Google Drive")
    payload = os.urandom(400000)
    f = open(os.path.join(mp, "upload.bin"), "wb")
    f.write(payload)
    f.flush()
    newest = max(objects(src), key=os.path.getmtime)
    os.setxattr(newest, "user.myshell.drive.pending", b"300000")
    f.close()
    check(wait(lambda: status(state)["uploading"] >= 1 and status(state)["total"] >= 400000), "an upload in status.json")
    s = status(state)
    check(s["sent"] <= s["total"] - 300000, "sent: %d of %d" % (s["sent"], s["total"]))
    hold = [n for n in os.listdir(os.path.join(env["XDG_RUNTIME_DIR"], "myshell")) if n.startswith("suspend-hold-vault-")]
    check(len(hold) == 1, "suspend held while uploading")
    os.setxattr(newest, "user.myshell.drive.pending", b"100000")
    check(wait(lambda: status(state)["total"] - status(state)["sent"] <= 100000 + 4096), "progress moves")
    # Locked while it's still going: the process stays, the mount doesn't
    pid = lock()
    check(wait(lambda: not mounted(mp)), "locked during an upload")
    time.sleep(1.5)
    check(alive(pid) and not status(state)["mounted"] and status(state)["uploading"] == 1,
          "it waits for the upload, locked")
    os.removexattr(newest, "user.myshell.drive.pending")
    check(wait(lambda: not alive(pid), 10), "and goes once it's up")
    check(not [n for n in os.listdir(os.path.join(env["XDG_RUNTIME_DIR"], "myshell")) if n.startswith("suspend-hold-vault-")],
          "suspend no longer held")

    # Open again while one still waits: the waiting one goes, the new one opens.
    rc, out = unlock("newpass", e=denv)
    f = open(os.path.join(mp, "upload2.bin"), "wb")
    f.write(b"y" * 5000)
    f.flush()
    newest = max(objects(src), key=os.path.getmtime)
    os.setxattr(newest, "user.myshell.drive.pending", b"5000")
    f.close()
    check(wait(lambda: status(state)["uploading"] >= 1), "another upload")
    pid = lock()
    check(wait(lambda: not mounted(mp)) and alive(pid), "locked, waiting")
    rc, out = unlock("newpass", e=denv)
    check(rc == 0 and out == "ok" and not alive(pid), "unlocking again stops the waiting one: " + out)
    with open(os.path.join(mp, "upload.bin"), "rb") as f2:
        check(f2.read() == payload, "the uploaded file reads back")
    pid = lock()
    os.removexattr(newest, "user.myshell.drive.pending")
    wait(lambda: not alive(pid), 10)
finally:
    if mounted(mp):
        subprocess.run(["fusermount3", "-u", mp], check=False)
    print("folder:", tmp)

print("vault_e2e: " + ("all passed" if not fails else "%d failed" % fails))
sys.exit(1 if fails else 0)
