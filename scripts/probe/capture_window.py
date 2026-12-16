#!/usr/bin/env python3
# CAPTURE_WINDOW over myshell-wm.sock as the shell's screenshot editor does
# it: the reply line plus the memfd beside it; prints the size and the
# pixels at the top and bottom middle of the picture.
import array, mmap, os, socket, sys

s = socket.socket(socket.AF_UNIX)
s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test %d\nCAPTURE_WINDOW %s\n" % (os.getpid(), (sys.argv[1] if len(sys.argv) > 1 else "0").encode()))
s.settimeout(3)
buf, fds = b"", []
while b"CAPTURE" not in buf or not buf.split(b"CAPTURE", 1)[1].count(b"\n"):
    data, anc, _, _ = s.recvmsg(1 << 16, socket.CMSG_SPACE(4 * 4))
    if not data:
        break
    buf += data
    for level, kind, payload in anc:
        if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
            fds += array.array("i", payload[: len(payload) - len(payload) % 4]).tolist()
line = next(l for l in buf.decode().splitlines() if l.startswith("CAPTURE"))
print(line)
if line.startswith("CAPTURE ") and fds:
    _, wid, w, h, stride, fmt, scale, app = line.split()
    w, h, stride = int(w), int(h), int(stride)
    m = mmap.mmap(fds[0], stride * h, prot=mmap.PROT_READ)
    px = lambda x, y: tuple(m[y * stride + x * 4 : y * stride + x * 4 + 4])
    print("top", px(w // 2, h // 8), "bottom", px(w // 2, h * 7 // 8))
