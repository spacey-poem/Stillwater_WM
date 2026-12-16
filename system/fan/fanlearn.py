#!/usr/bin/python3
#
# Fan model learner. Reads myshell-fand's sample log (read-only, runs as
# the user) and fits, separately for AC and battery:
#
#   fan map    duty -> RPM, from learn/manual/custom samples (stall share per duty)
#   thermal    two nodes: the die follows power at once, the heatsink lags
#                T_pkg  = T_sink + Rc * P
#                C * dT_sink/dt = P - G(rpm) * (T_sink - T_room)
#                G(rpm) = g0 + g1 * (rpm / 1000) ** n        [W/K]
#              g0 is what the heatsink sheds with the fan stopped.
#   usage      the spread of 60 s mean package power
#
# and from those, per fan speed: the highest sustained power that stays
# under a temperature limit, and the share of logged time that fits.
#
# The fit simulates 3-minute windows from their first samples rather than
# predicting one second ahead, so it is scored the way it will be used.
# Every fifth window is held out for the score.
#
import argparse
import json
import os
import sqlite3
import sys
import time

import numpy as np
from scipy.optimize import least_squares

DB = "/var/lib/myshell-fan/samples.sqlite"
OUT = os.path.expanduser("~/.local/state/myshell/fan/model.json")

GAP = 3.0             # seconds; a longer gap splits segments
WINDOW = 180          # samples per fit window
STRIDE = 60
SETTLE = 15           # seconds after a duty change before the fan map trusts RPM
HORIZON = 60          # prediction horizon for the score
RPM_BINS = [(0, 0), (1, 1200), (1201, 2500), (2501, 4000), (4001, 6000), (6001, 99999)]
TABLE_RPM = [0, 600, 1200, 2000, 3000, 4500, 6000, 8000]
LIMITS = [70.0, 75.0]
MIN_FIT_WINDOWS = 5
# A speed bin needs this much data before its limits are shown. With the
# fan at one speed the fit cannot tell fan cooling from fanless cooling
# (it hands all of it to g0), so unvisited speeds get no numbers at all.
MIN_BIN_SECONDS = 600

# name, start, low, high
PARAMS = [
    ("C", 60.0, 5.0, 3000.0),       # J/K, heatsink heat capacity
    ("Rc", 1.0, 0.0, 5.0),          # K/W, die above heatsink
    ("g0", 0.15, 0.01, 3.0),        # W/K, fan stopped
    ("g1", 0.3, 0.0, 5.0),          # W/K per (krpm)^n
    ("n", 0.8, 0.3, 2.0),
    ("T_room", 28.0, 5.0, 45.0),    # °C
]
# Weak pulls that only matter where the data can't tell (e.g. one fan speed).
PRIORS = {"n": (0.8, 0.5)}


def G(p, rpm):
    return p["g0"] + p["g1"] * np.power(np.maximum(rpm, 0) / 1000.0, p["n"])


def load(db_path, ac):
    db = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    rows = db.execute(
        "SELECT t, mode, duty, rpm, power_w, t_pkg FROM samples WHERE ac = ? ORDER BY t",
        (ac,)).fetchall()
    breaks = [r[0] for r in db.execute(
        "SELECT t FROM events WHERE kind IN ('suspend', 'resume', 'start', 'stop')")]
    # Duty labels are trusted only from daemon v3 on ("start" detail ends in
    # v3): before that, thermald and the old my-fan-control.sh script (fanduty
    # every 2 s) overrode our duty within seconds, so those labels lie.
    starts = db.execute("SELECT t, detail FROM events WHERE kind = 'start' ORDER BY t").fetchall()
    db.close()
    if not rows:
        return None
    t = np.array([r[0] for r in rows])
    trusted = np.zeros(len(t), bool)
    for (t0, detail), nxt in zip(starts, starts[1:] + [(np.inf, None)]):
        if detail and detail.split()[-1] >= "v3":
            trusted |= (t >= t0) & (t < nxt[0])
    mode = np.array([r[1] for r in rows])
    d = {
        "t": t,
        # duty held steady by us: learning levels and manual duty
        "learn": np.isin(mode, ("learn", "manual")) & trusted,
        # any duty we set, including the custom steps' closed loop
        "forced": np.isin(mode, ("learn", "manual", "custom")) & trusted,
        "duty": np.array([r[2] if r[2] is not None else -1 for r in rows], float),
        "rpm": np.array([r[3] if r[3] is not None else np.nan for r in rows], float),
        "P": np.array([r[4] if r[4] is not None else np.nan for r in rows], float),
        "T": np.array([r[5] if r[5] is not None else np.nan for r in rows], float),
    }
    seg = np.zeros(len(t), int)
    seg[1:] = np.cumsum(np.diff(t) > GAP)
    for b in breaks:  # a suspend/restart inside a short gap still splits
        i = np.searchsorted(t, b)
        if 0 < i < len(t):
            seg[i:] += 1
    d["seg"] = seg
    clean_rpm(d)
    return d


def clean_rpm(d):
    """Isolated tach zeros -> previous reading. A zero is believed when the
    fan was told 0, or when zeros last STALL_RUN samples (a stall)."""
    STALL_RUN = 5
    rpm, duty, seg = d["rpm"], d["duty"], d["seg"]
    zero = (rpm == 0) & (duty != 0)
    run = np.zeros(len(rpm), int)
    for i in range(len(rpm)):
        run[i] = run[i - 1] + 1 if zero[i] and i and seg[i] == seg[i - 1] else int(zero[i])
    # mark whole runs that reached STALL_RUN as real
    real = np.zeros(len(rpm), bool)
    i = len(rpm) - 1
    while i >= 0:
        if run[i] >= STALL_RUN:
            real[i - run[i] + 1:i + 1] = True
            i -= run[i]
        else:
            i -= 1
    glitch = zero & ~real
    out = rpm.copy()
    for i in np.flatnonzero(glitch):
        out[i] = out[i - 1] if i and seg[i] == seg[i - 1] else np.nan
    d["rpm_raw"], d["rpm"] = rpm, out
    d["glitches"] = int(glitch.sum())
    d["stall_seconds"] = int(real.sum())


def fan_map(d):
    out = {}
    if not d["forced"].any():
        return out
    duty, seg = d["duty"], d["seg"]
    since = np.zeros(len(duty))
    for i in range(1, len(duty)):
        same = duty[i] == duty[i - 1] and seg[i] == seg[i - 1]
        since[i] = since[i - 1] + (d["t"][i] - d["t"][i - 1]) if same else 0
    ok = d["forced"] & (since >= SETTLE) & ~np.isnan(d["rpm"])
    for u in np.unique(duty[ok]):
        r = d["rpm"][ok & (duty == u)]
        raw = d["rpm_raw"][ok & (duty == u)]
        out[int(u)] = {
            "rpm": float(np.median(r)),
            "p10": float(np.percentile(r, 10)),
            "p90": float(np.percentile(r, 90)),
            "seconds": int(len(r)),
            "zero_share": float(np.mean(raw == 0)),
        }
    return out


def windows(d):
    """Start indices of contiguous, complete WINDOW-sample stretches."""
    good = ~(np.isnan(d["P"]) | np.isnan(d["T"]) | np.isnan(d["rpm"]))
    starts = []
    i, n = 0, len(good)
    while i + WINDOW <= n:
        sl = slice(i, i + WINDOW)
        if good[sl].all() and d["seg"][i] == d["seg"][i + WINDOW - 1]:
            starts.append(i)
            i += STRIDE
        else:
            i += 1
    return np.array(starts, int)


def simulate(p, d, starts):
    idx = starts[:, None] + np.arange(WINDOW)[None, :]
    P, T, R = d["P"][idx], d["T"][idx], d["rpm"][idx]
    dt = np.diff(d["t"][idx], axis=1)
    sink = np.empty_like(T)
    sink[:, 0] = np.mean(T[:, :5] - p["Rc"] * P[:, :5], axis=1)
    g = G(p, R)
    for k in range(WINDOW - 1):
        sink[:, k + 1] = sink[:, k] + dt[:, k] / p["C"] * (P[:, k] - g[:, k] * (sink[:, k] - p["T_room"]))
    return sink + p["Rc"] * P, T


def as_dict(x):
    return {name: float(v) for (name, *_), v in zip(PARAMS, x)}


def fit_thermal(d):
    starts = windows(d)
    if len(starts) < MIN_FIT_WINDOWS:
        return None, f"only {len(starts)} complete {WINDOW}s windows (need {MIN_FIT_WINDOWS})"
    held = np.arange(len(starts)) % 5 == 4
    train, test = starts[~held], starts[held] if held.any() else starts[-1:]

    names = [n for n, *_ in PARAMS]

    def resid(x):
        p = as_dict(x)
        pred, T = simulate(p, d, train)
        r = (pred - T)[:, 5:].ravel()
        pri = [(x[names.index(k)] - mu) / sd * np.sqrt(len(r)) * 0.05 for k, (mu, sd) in PRIORS.items()]
        return np.concatenate([r, pri])

    x0 = [s for _, s, _, _ in PARAMS]
    lo = [l for *_, l, _ in PARAMS]
    hi = [h for *_, h in PARAMS]
    res = least_squares(resid, x0, bounds=(lo, hi), x_scale="jac", max_nfev=400)
    p = as_dict(res.x)

    pred, T = simulate(p, d, test)
    err = pred - T
    score = {
        "rmse": float(np.sqrt(np.mean(err[:, 5:] ** 2))),
        "rmse_at_60s": float(np.sqrt(np.mean(err[:, HORIZON] ** 2))),
        "train_windows": int(len(train)),
        "test_windows": int(len(test)),
    }
    # Smoothing the die's one-second jumps: what the slow part alone explains.
    k = 30
    if pred.shape[1] > k:
        kern = np.ones(k) / k
        sm = lambda a: np.apply_along_axis(lambda r: np.convolve(r, kern, "valid"), 1, a)
        score["rmse_30s_mean"] = float(np.sqrt(np.mean((sm(pred) - sm(T)) ** 2)))
    return {"params": p, "score": score}, None


def coverage(d):
    rpm = d["rpm"]
    out = []
    for lo, hi in RPM_BINS:
        m = (rpm >= lo) & (rpm <= hi)
        out.append({"rpm": [lo, hi], "seconds": int(m.sum()),
                    "power_p50": float(np.nanmedian(d["P"][m])) if m.any() else None})
    return out


def usage(d):
    P = d["P"]
    ok = ~np.isnan(P)
    if ok.sum() < 60:
        return None
    # 60 s means within segments
    means = []
    for s in np.unique(d["seg"]):
        x = P[(d["seg"] == s) & ok]
        if len(x) >= 60:
            c = np.cumsum(np.insert(x, 0, 0))
            means.append((c[60:] - c[:-60]) / 60)
    if not means:
        return None
    m = np.concatenate(means)
    return {"p50": float(np.percentile(m, 50)), "p90": float(np.percentile(m, 90)),
            "p99": float(np.percentile(m, 99)), "max": float(m.max()), "_means": m}


def table(model, use, cov):
    p = model["params"]
    seen = {tuple(c["rpm"]): c["seconds"] for c in cov}
    rows = []
    for r in TABLE_RPM:
        b = next(tuple(x) for x in RPM_BINS if x[0] <= r <= x[1])
        row = {"rpm": r, "G": float(G(p, r)), "data_seconds": seen.get(b, 0), "limits": {}}
        if row["data_seconds"] < MIN_BIN_SECONDS:
            rows.append(row)
            continue
        for lim in LIMITS:
            pmax = (lim - p["T_room"]) / (1 / G(p, r) + p["Rc"])
            share = float(np.mean(use["_means"] <= pmax)) if use else None
            row["limits"][str(int(lim))] = {"max_power_w": float(pmax), "time_share": share}
        rows.append(row)
    return rows


def learn(db_path):
    result = {"generated": time.time(), "db": db_path, "sources": {}}
    for ac, name in ((1, "ac"), (0, "battery")):
        d = load(db_path, ac)
        if d is None:
            result["sources"][name] = {"hours": 0.0, "note": "no samples"}
            continue
        src = {
            "hours": float(len(d["t"]) / 3600),
            "learn_hours": float(d["learn"].sum() / 3600),
            "rpm_glitches": d["glitches"],
            "stall_seconds": d["stall_seconds"],
            "coverage": coverage(d),
            "fan_map": fan_map(d),
        }
        use = usage(d)
        if use:
            src["usage"] = {k: v for k, v in use.items() if not k.startswith("_")}
        model, why = fit_thermal(d)
        if model:
            src["thermal"] = model
            src["table"] = table(model, use, src["coverage"])
        else:
            src["note"] = why
        result["sources"][name] = src
    return result


def report(m):
    for name, s in m["sources"].items():
        print(f"\n== {name}: {s['hours']:.2f} h logged, {s.get('learn_hours', 0):.2f} h learning")
        if "note" in s:
            print(f"   {s['note']}")
        if "coverage" in s:
            cov = ", ".join(f"{c['rpm'][0]}-{c['rpm'][1]}: {c['seconds'] // 60}m"
                            for c in s["coverage"] if c["seconds"])
            print(f"   rpm coverage  {cov}")
            print(f"   tach glitches dropped {s['rpm_glitches']}, stall seconds {s['stall_seconds']}")
        for duty, f in sorted(s.get("fan_map", {}).items()):
            print(f"   duty {duty:>3}% -> {f['rpm']:>5.0f} rpm  ({f['p10']:.0f}-{f['p90']:.0f}, "
                  f"{f['seconds']}s, zeros {f['zero_share']:.0%})")
        if "usage" in s:
            u = s["usage"]
            print(f"   60s power     p50 {u['p50']:.1f} W  p90 {u['p90']:.1f} W  "
                  f"p99 {u['p99']:.1f} W  max {u['max']:.1f} W")
        if "thermal" in s:
            p, sc = s["thermal"]["params"], s["thermal"]["score"]
            print(f"   model         C={p['C']:.0f} J/K  "
                  f"Rc={p['Rc']:.2f} K/W  g0={p['g0']:.3f}  g1={p['g1']:.3f}  n={p['n']:.2f}  "
                  f"T_room={p['T_room']:.1f}°C")
            print(f"   held-out      rmse {sc['rmse']:.2f}°C, at 60s {sc['rmse_at_60s']:.2f}°C, "
                  f"30s-mean {sc.get('rmse_30s_mean', float('nan')):.2f}°C "
                  f"({sc['train_windows']}+{sc['test_windows']} windows)")
            print("   rpm    G W/K   max W @70  time   max W @75  time   data")
            for r in s["table"]:
                if not r["limits"]:
                    print(f"   {r['rpm']:>5}  needs learning ({r['data_seconds']}s of data)")
                    continue
                l70, l75 = r["limits"]["70"], r["limits"]["75"]
                fmt = lambda x: f"{x:5.0%}" if x is not None else "   - "
                flag = f"{r['data_seconds'] // 60}m"
                print(f"   {r['rpm']:>5}  {r['G']:5.3f}   {l70['max_power_w']:6.1f}   {fmt(l70['time_share'])}"
                      f"   {l75['max_power_w']:6.1f}   {fmt(l75['time_share'])}   {flag}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--db", default=DB)
    ap.add_argument("--out", default=OUT)
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()
    m = learn(a.db)
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out + ".tmp", "w") as f:
        json.dump(m, f, indent=1)
    os.replace(a.out + ".tmp", a.out)
    if not a.quiet:
        report(m)
        print(f"\nmodel: {a.out}")


if __name__ == "__main__":
    sys.exit(main())
