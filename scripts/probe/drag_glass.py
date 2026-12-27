# Reads the frames scripts/probe/drag_glass.sh recorded (its cases' folders under argv[1]). A point near the pointer is
# in the dragged thing all along, the window or its card: its colour is to go from the one's to the other's, never past
# either (a flash; glass that gets denser before it changes) and never a long way in one frame (a jump).
import glob, os, sys

root = sys.argv[1]
w, h = map(int, open(f"{root}/size").read().split())
POINTS = [(312, 306), (396, 402)]  # px on screen: in the card, clear of its icon and edge
PAST, STEP = 8, 0.27               # how far past an end (of 255), how much of the way in one frame (1/60 s)
RING = 6                           # recorded px (two on screen) between the glass's edge and its picture's


def frames(case):
    out = []
    for f in sorted(glob.glob(f"{root}/{case}/*.rgb")):
        b = open(f, "rb").read()
        row = []
        for x, y in POINTS:
            px = [b[((y // 2 + j) * w + x // 2 + i) * 3 + k] for k in range(3) for i in range(3) for j in range(3)]
            row.append([sum(px[k * 9 : k * 9 + 9]) / 9 for k in range(3)])
        out.append((int(os.path.basename(f)[:-4]), row))
    return out


# How far apart the outermost and the innermost sharp edge lie left of the pointer (glass and picture not the same
# size show two), over the desktop as it is with the card at rest. Averaged over rows: the wallpaper's lines go.
def rings(case, rest):
    worst = (0, 0)
    fs = sorted(glob.glob(f"{root}/{case}/*.rgb"))
    line = lambda b: [sum(b[(y * w + x) * 3] + b[(y * w + x) * 3 + 1] + b[(y * w + x) * 3 + 2] for y in range(165, 195)) / 90 for x in range(6, 124)]  # (short of the card at rest)
    ref = line(open(rest, "rb").read())
    for f in fs:
        d = [a - b for a, b in zip(line(open(f, "rb").read()), ref)]
        at = [x for x in range(len(d) - 2) if abs(d[x + 2] - d[x]) > 9]
        if at:
            worst = max(worst, (at[-1] - at[0], int(os.path.basename(f)[:-4]) - int(os.path.basename(fs[0])[:-4])))
    return worst


all_ = {c: frames(c) for c in ("held", "quick", "again")}
held = all_["held"]
window = held[0][1]
# The card: where it stood still longest (nothing drawn while it is held).
gap = max(range(1, len(held)), key=lambda i: held[i][0] - held[i - 1][0])
card = held[gap - 1][1]
rest = f"{root}/held/{sorted(os.listdir(f'{root}/held'))[gap - 1]}"
print("INFO window", [round(v) for v in window[0]], "card", [round(v) for v in card[0]])
for case, fs in all_.items():
    if len(fs) < 40:
        print(f"FAIL {case}: only {len(fs)} frames")
        continue
    past = (0, 0)
    step = (0, 0)
    for n, (t, row) in enumerate(fs):
        for p in range(len(POINTS)):
            for k in range(3):
                lo, hi = sorted((window[p][k], card[p][k]))
                v = row[p][k]
                past = max(past, (max(lo - v, v - hi), t - fs[0][0]))
                if n:
                    # (a frame that took longer may go further; one after a rest may not)
                    late = min(3, max(1, (t - fs[n - 1][0]) / 16.7)) if t - fs[n - 1][0] < 100 else 1
                    step = max(step, (abs(v - fs[n - 1][1][p][k]) / late / max(60, hi - lo), t - fs[0][0]))
    end = max(abs(a - b) for p in range(len(POINTS)) for a, b in zip(fs[-1][1][p], window[p]))
    say = lambda ok, what: print("PASS" if ok else "FAIL", f"{case}: {what}")
    say(past[0] <= PAST, f"no flash: {past[0]:.0f} past the window's and the card's colours at most (at {past[1]} ms)")
    say(step[0] <= STEP, f"even: {100 * step[0]:.0f} % of the way in one frame at most (at {step[1]} ms)")
    ring = rings(case, rest)
    say(ring[0] <= RING, f"glass and picture are one: edges {ring[0]} apart at most (at {ring[1]} ms)")
    say(end <= 3, f"the window as it was in the end ({end:.0f} off)")
