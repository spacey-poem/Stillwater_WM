#!/usr/bin/env bash
# What the core and the interface layer would send each other as two processes (docs/split-plan.md,
# stage 0): other probes, run with the counter (plugin/split/count.cpp) between the two. The probes
# are what's timed, so it takes as long as the longest of them, about a minute and a half. Prints each
# one's busiest frame and callbacks, then all of them added up; the tables stay in /tmp/split-count/.
#   [PROBES="tile_lanes osd ..."] scripts/probe/split_count.sh [PLUGIN.so]
set -uo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"; cd "$root"
plugin="$(realpath "${1:-build/plugin/stillwater/libstillwater-interface.so}")"
probes="${PROBES:-tile_lanes output_previews plugin_maclike palette_controls plugin_tidebar_popouts osd plugin_tidebar_motion split_swipe}"
cmake -S plugin/split -B build/split >/dev/null && cmake --build build/split >/dev/null 2>&1 || { echo "build/split doesn't build" >&2; exit 1; }
scripts/probe/build.sh >/dev/null 2>&1
out=/tmp/split-count; rm -rf $out; mkdir -p $out
for p in $probes; do
    mkdir $out/$p
    ONLY="$([ $p = plugin_maclike ] && echo flight)" STILLWATER_COUNT_PLUGIN="$plugin" STILLWATER_COUNT_OUT=$out/$p \
        scripts/probe/$p.sh build/split/libcount.so >$out/$p.log 2>&1 &
    sleep 1
done
wait
python3 - $out $probes <<'PY'
import glob, re, sys, collections
out, probes = sys.argv[1], sys.argv[2:]
total = collections.defaultdict(lambda: [0, 0., 0., 0.])
seconds = 0
for p in probes:
    log = open(f'{out}/{p}.log', errors='replace').read()
    print(f"\n== {p}: {len(re.findall(r'^(\[\w+\] )?PASS', log, re.M))} PASS, {len(re.findall(r'^(\[\w+\] )?FAIL', log, re.M))} FAIL")
    best = None
    held = collections.defaultdict(float)
    for f in glob.glob(f'{out}/{p}/*.txt'):
        t = open(f).read()
        seconds += float(re.search(r'seconds ([\d.]+)', t)[1])
        b = re.search(r'busiest frame: (\d+)', t)
        if best is None or int(b[1]) > best[0]: best = (int(b[1]), t)
        for kind, name, way, n, _, by, mean, mx in re.findall(r'^(host|cb)\s+(\w+)\s+(\w+)\s+(\d+)\s+([\d.]+)\s+(\d+)\s+([\d.]+)\s+(\d+)$', t, re.M):
            r = total[kind, name, way]
            r[0] += int(n); r[1] += int(n) * int(by); r[2] += int(n) * float(mean); r[3] = max(r[3], float(mx))
            if kind == 'cb': held[name] = max(held[name], float(mx) / 1000)
    if not best: print('no counts: see', f'{out}/{p}.log'); continue
    for l in best[1].split('\n'):
        if l.startswith(('frames with', 'busiest')): print('  ' + l)
    print('  longest callbacks, ms: ' + ', '.join(f'{n} {v:.0f}' for n, v in sorted(held.items(), key=lambda x: -x[1])[:6]))
print(f'\n== all, {seconds:.0f} s of sessions')
print(f"{'':5}{'name':24}{'way':8}{'calls':>9}{'a second':>10}{'bytes':>8}{'max ms':>8}")
for (k, n, w), r in sorted(total.items(), key=lambda x: -x[1][0])[:40]:
    print(f'{k:5}{n:24}{w:8}{r[0]:9}{r[0] / seconds:10.1f}{r[1] / r[0]:8.0f}{r[3] / 1000:8.1f}')
ways = collections.Counter()
for (k, n, w), r in total.items(): ways[w] += r[0]
print('by way: ' + ', '.join(f'{w} {n}' for w, n in ways.most_common()))
PY
