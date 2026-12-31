# Reads the frames scripts/probe/maximized_motion.sh recorded: argv[1] the folder of its cases, argv[2] the part.
# Every second pixel of every second row; the window's green is what shows where there's no bar and no popout.
import glob, os, sys

root, part = sys.argv[1:]
W, H = map(int, open(f"{root}/size").read().split())
GREEN = (51, 170, 51)
bad = lambda what, why: print(f"FAIL {what}: {why}")
good = lambda what: print(f"PASS {what}")


def frames(case):
    fs = sorted(glob.glob(f"{root}/{case}/*.rgb"))
    t0 = int(os.path.basename(fs[0])[:-4]) if fs else 0
    for f in fs:
        yield int(os.path.basename(f)[:-4]) - t0, open(f, "rb").read()


def green(b, x, y):
    i = (y * W + x) * 3
    return all(abs(b[i + k] - GREEN[k]) < 14 for k in range(3))


# How much of a zone isn't the window, by every third recorded pixel.
def covered(b, zone):
    x0, y0, x1, y1 = zone
    pts = [(x, y) for y in range(y0, y1, 3) for x in range(x0, x1, 3)]
    return sum(not green(b, x, y) for x, y in pts) / len(pts)


# The bar's strip, and everything well clear of it (recorded px).
ZONES = {
    "bottom": ((0, H - 18, W, H), (0, 0, W, H - 34)),
    "top": ((0, 0, W, 14), (0, 26, W, H)),
    "side": ((0, 0, 18, H), (40, 0, W, H)),
    "islands": ((W - 18, 0, W - 6, H), (0, 0, W - 40, H)),
    "tidebar": ((0, H - 20, W, H - 6), (0, 0, W, H - 44)),
    "maclike": ((0, 0, W, 12), (0, 24, W, H - 60)),
}


# These bars slide by the interface's own frames: what opens comes with them, as one piece (BarSlide, Sheet::rides_). A
# popout beside the islands and one of a plugin's bar still wait for the bar.
RIDES = ("bottom", "top", "side")


# The menu's body (light, where the window's green and its shadow aren't) hangs from the screen's edge through the bar: how
# many recorded px of window show between the two, at worst.
def gap(b):
    pointer = lambda x, y: 244 <= x < 270 and 194 <= y < 226
    light = lambda x, y: b[(y * W + x) * 3] > 100 and not pointer(x, y)
    if part == "side":
        lines = [[(x, y) for x in range(W)] for y in range(0, H, 2)]
    else:
        lines = [[(x, y if part == "top" else H - 1 - y) for y in range(H)] for x in range(0, W, 2)]
    worst = 0
    for line in lines:
        body = [i for i, q in enumerate(line) if i > 24 and light(*q)]
        if len(body) > 6:
            worst = max(worst, sum(green(b, *q) for q in line[: body[0]]))
    return worst


def bars():
    bar, rest = ZONES[part]
    table = open(f"{root}/table", "w")
    seen = {}
    for case in ("bare", "shut"):
        seen[case] = [(t, covered(b, bar), covered(b, rest)) for t, b in frames(case)]
        for r in seen[case]:
            print(case, "%d %.3f %.3f" % r, file=table)
    if len(seen["bare"]) < 5 or len(seen["shut"]) < 5:
        return bad("frames", "hardly any")
    full, none = seen["bare"][-1], seen["shut"][-1]
    if part == "maclike":  # its strip stays over a maximized window: the menu is the strip's, so the dock is not to come for it
        if full[2] < 0.03 or none[2] > 0.003:
            return bad("the menu comes and goes", f"{none[2]:.3f}, {full[2]:.3f}")
        good("the menu comes and goes")
        dock = max(covered(b, (0, H - 24, W, H)) for case in seen for _, b in frames(case))
        return bad("the dock stays away", f"{dock:.3f}") if dock > 0.003 else good("the dock stays away")
    if full[1] < none[1] + 0.02 or full[2] < 0.03:
        return bad("the bar and the menu come", f"bar {none[1]:.3f} -> {full[1]:.3f}, menu {full[2]:.3f}")
    good("the bar and the menu come")
    there = none[1] + 0.95 * (full[1] - none[1])
    early = [r for r in seen["bare"] if r[2] > none[2] + 0.003 and r[1] < there]
    first = next(r[0] for r in seen["bare"] if r[2] > none[2] + 0.003)
    if part in RIDES:
        good(f"the menu comes with the bar (from {first} ms)") if early else bad("the menu comes with the bar", f"only at {first} ms, the bar there")
        gaps = [(case, t, g) for case in seen for t, b in frames(case) if (g := gap(b))]
        bad("the bar and the menu are one piece", gaps[:4]) if gaps else good("the bar and the menu are one piece")
        alone = [r for r in seen["bare"] if r[2] > none[2] + 0.02 and r[1] <= none[1] + 0.002]
        bad("no menu without a bar", alone[:3]) if alone else good("no menu without a bar")
    else:
        bad("the bar is there first", f"at {early[0][0]} ms {early[0][1]:.3f} of {full[1]:.3f}") if early else good(f"the bar is there first (menu from {first} ms)")
    late = [r for r in seen["shut"] if r[2] > none[2] + 0.003 and r[1] < there]
    bad("the menu has gone before the bar goes", f"at {late[0][0]} ms menu {late[0][2]:.3f}, bar {late[0][1]:.3f}") if late else good("the menu has gone before the bar goes")
    good("and the bar goes") if none[1] < there else bad("and the bar goes", "it stays")


def flight():
    for case, name in (("max", "maximized"), ("back", "restored"), ("round", "turned round half-way")):
        out = []
        for t, b in frames(case):
            # (Without a graphics card the bar's canvas isn't drawn there: only where it isn't.)
            pts = [(x, y) for y in range(1, H - 1, 4) for x in range(1, (440 if part == "sflight" else W) - 1, 4) if green(b, x, y)]
            if not pts:
                out.append((t, None, 0))
                continue
            xs, ys = [p[0] for p in pts], [p[1] for p in pts]
            box = (min(xs), min(ys), max(xs), max(ys))
            inside = ((box[2] - box[0]) // 4 + 1) * ((box[3] - box[1]) // 4 + 1)
            out.append((t, box, len(pts) / inside))
        with open(f"{root}/table-{case}", "w") as f:
            for r in out:
                print(*r, file=f)
        if len(out) < 6:
            bad(name, "hardly any frames")
            continue
        gone = [r[0] for r in out if not r[1]]
        cut = [(r[0], round(r[2], 2)) for r in out if r[1] and r[2] < 0.97]
        bad(f"{name}: seen all the way", gone) if gone else good(f"{name}: seen all the way")
        bad(f"{name}: whole, over the others", cut[:4]) if cut else good(f"{name}: whole, over the others")
        if gone or case == "round":
            jump = max((abs(a[1][k] - b[1][k]) / max(16, b[0] - a[0]) for a, b in zip(out, out[1:]) if a[1] and b[1] for k in range(4)), default=0)
            bad(f"{name}: no jump", f"{jump:.1f} px/ms") if jump > 5 else good(f"{name}: no jump")
            continue
        # Each edge goes one way, from where it was to where it stays.
        back = [(b[0], k) for a, b in zip(out, out[1:]) for k in range(4) if (b[1][k] - a[1][k]) * (out[-1][1][k] - out[0][1][k]) < 0 or (out[-1][1][k] == out[0][1][k] and abs(b[1][k] - out[0][1][k]) > 8)]
        bad(f"{name}: straight there", back[:4]) if back else good(f"{name}: straight there")


def closing():
    open_, shut = list(frames("bare")), list(frames("shut"))
    zone = (0, 0, W, H - 34)
    rest = open_[-1][1]
    # Where the menu is, in from its edges; and what differs there from the picture it had at rest.
    base = shut[-1][1]
    pts = [(x, y) for y in range(0, H - 34) for x in range(0, W) if any(abs(rest[(y * W + x) * 3 + k] - base[(y * W + x) * 3 + k]) > 14 for k in range(3))]
    if len(pts) < 2000:
        return bad("the menu's levels while it closes", "no menu")
    x0, y0, x1, y1 = min(p[0] for p in pts) + 12, min(p[1] for p in pts) + 12, max(p[0] for p in pts) - 12, max(p[1] for p in pts) - 12
    here = [(x, y) for y in range(y0, y1) for x in range(x0, x1)]
    # (A pixel aside is the same: it goes along with the card's edges as that shrinks.)
    same = lambda b, q, dx, dy: all(abs(b[(q[1] * W + q[0]) * 3 + k] - rest[((q[1] + dy) * W + q[0] + dx) * 3 + k]) <= 24 for k in range(3))
    unlike = lambda b, q: not any(same(b, q, dx, dy) for dx, dy in ((0, 0), (0, -1), (0, 1), (-1, 0), (1, 0), (-1, -1), (1, -1), (-1, 1), (1, 1)))
    # As long as nearly all of it is seen, it is to look as it did.
    whole = covered(rest, zone) - covered(base, zone)
    early = [(t, sum(unlike(b, q) for q in here) / len(here)) for t, b in shut if covered(b, zone) - covered(base, zone) > 0.95 * whole]
    with open(f"{root}/table", "w") as f:
        print((x0, y0, x1, y1), *early, sep="\n", file=f)
    if len(early) < 2:
        return bad("the menu's levels while it closes", "gone at once")
    worst = max(early, key=lambda r: r[1])
    bad("the menu's levels while it closes", f"at {worst[0]} ms {worst[1]:.2f} of it is another picture") if worst[1] > 0.06 else good("the menu's levels while it closes")


closing() if part == "closing" else flight() if part.endswith("flight") else bars()
