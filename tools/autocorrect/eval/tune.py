#!/usr/bin/env python3
"""Grid-searches CorrectorParams with ac-eval --summary.

Dev = spell-testset1 + wikipedia; spell-testset2 is held out and only
reported. Each config is scored by expected net effect per 10k typed words,
assuming ~300 of them are typos and that a wrong change (to a typo or to a
correct word) costs twice what a fix is worth:

    300 * (fixed - 2 * wrong) - 2 * false_positives

false_positives is the mean of the general (big.txt) and surgical
(pubmed-surgery.txt) rates.

  tune.py AC_EVAL_BINARY [--top N]
"""
import itertools, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

GRID = {
    'channelWeight': [5.0, 6.5, 7.25, 8.0],
    'margin': [2.0, 3.0, 4.0],
    'maxCostLong': [1.6, 2.0, 2.5],
    'maxCostMedium': [1.0, 1.3],
    'firstLetterCost': [0.3, 0.6],
}

def run(binary, params):
    args = [binary, '--summary']
    for k, v in params.items():
        args += ['--set', '%s=%s' % (k, v)]
    out = subprocess.run(args, capture_output=True, text=True, check=True).stdout.split()
    f1, w1, f2, w2, fw, ww, fpGeneral, fpMedical = map(float, out)
    fp = (fpGeneral + fpMedical) / 2
    # Dev: pairs-weighted mix of testset1 (270) and wikipedia (2438) would let
    # wikipedia's proper nouns dominate — average the two rates instead.
    fixed, wrong = (f1 + fw) / 2 / 100, (w1 + ww) / 2 / 100
    score = 300 * (fixed - 2 * wrong) - 2 * fp
    return score, params, (f1, w1, fw, ww, f2, w2, fpGeneral, fpMedical)

def main():
    binary = sys.argv[1]
    top = int(sys.argv[sys.argv.index('--top') + 1]) if '--top' in sys.argv else 10
    keys = list(GRID)
    configs = [dict(zip(keys, vals)) for vals in itertools.product(*GRID.values())]
    print('%d configs' % len(configs), file=sys.stderr)
    with ThreadPoolExecutor(8) as ex:
        results = list(ex.map(lambda p: run(binary, p), configs))
    results.sort(key=lambda r: -r[0])
    print('score   set1 fix/wrong   wiki fix/wrong   [set2 fix/wrong]   FP/10k gen/med   params')
    for score, params, m in results[:top]:
        print('%6.1f   %5.1f/%4.1f       %5.1f/%4.1f       [%5.1f/%4.1f]      %5.1f/%5.1f    %s' %
              ((score,) + m + (' '.join('%s=%s' % kv for kv in params.items()),)))

if __name__ == '__main__':
    main()
