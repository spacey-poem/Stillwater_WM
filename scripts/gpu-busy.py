#!/usr/bin/env python3
"""GPU busy time per process, from the kernel's DRM fdinfo (i915/xe/amdgpu).

    scripts/gpu-busy.py [SECONDS]      # default 5

Samples every process's drm-engine-* counters twice, SECONDS apart, and prints
each engine's busy share per process (100 % = that engine busy the whole time),
busiest first. No root needed for your own processes. Compare a run with a
popout closed against one with it open.
"""
import os
import sys
import time


def sample():
    out = {}  # (pid, client-id) -> {engine: ns}, plus names
    names = {}
    for pid in os.listdir('/proc'):
        if not pid.isdigit():
            continue
        fddir = f'/proc/{pid}/fdinfo'
        try:
            fds = os.listdir(fddir)
        except OSError:
            continue
        for fd in fds:
            try:
                with open(f'{fddir}/{fd}') as f:
                    text = f.read()
            except OSError:
                continue
            if 'drm-client-id' not in text:
                continue
            client, eng = None, {}
            for line in text.splitlines():
                k, _, v = line.partition(':')
                v = v.strip()
                if k == 'drm-client-id':
                    client = v
                elif k.startswith('drm-engine-') and not k.startswith('drm-engine-capacity'):
                    try:
                        eng[k[len('drm-engine-'):]] = int(v.split()[0])
                    except ValueError:
                        pass
            if client is None:
                continue
            out[(pid, client)] = eng  # the same client on several fds: one entry
            if pid not in names:
                try:
                    with open(f'/proc/{pid}/comm') as f:
                        names[pid] = f.read().strip()
                except OSError:
                    names[pid] = '?'
    return out, names


def main():
    secs = float(sys.argv[1]) if len(sys.argv) > 1 else 5.0
    a, _ = sample()
    t0 = time.monotonic()
    time.sleep(secs)
    b, names = sample()
    dt = (time.monotonic() - t0) * 1e9
    per_pid = {}
    for key, eng in b.items():
        before = a.get(key, {})
        for e, ns in eng.items():
            d = ns - before.get(e, 0)
            if d > 0:
                per_pid.setdefault(key[0], {}).setdefault(e, 0)
                per_pid[key[0]][e] += d
    rows = sorted(per_pid.items(), key=lambda kv: -sum(kv[1].values()))
    engines = sorted({e for _, eng in rows for e in eng})
    print(f'over {secs:g} s; % of each engine busy')
    print(f'{"pid":>8}  {"process":<20}' + ''.join(f'{e:>10}' for e in engines))
    for pid, eng in rows:
        print(f'{pid:>8}  {names.get(pid, "?"):<20}' + ''.join(f'{100 * eng.get(e, 0) / dt:>9.1f}%' for e in engines))
    if not rows:
        print('(no GPU time: nothing drew, or the driver has no fdinfo counters)')


if __name__ == '__main__':
    main()
