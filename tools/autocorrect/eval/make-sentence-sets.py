#!/usr/bin/env python3
"""Builds the sentence-level evaluation sets sentence-eval replays:

  data/sentences-everyday-{dev,test}.tsv   Tatoeba English sentences
  data/sentences-clinical-{dev,test}.tsv   sentences from the surgical
                                           PubMed abstracts

Each line: clean sentence <TAB> sentence as typed <TAB> one label per word
("-" untouched, "r" real misspelling, "k" keyboard slip, "w" the typo
happens to be another real word). Words are [A-Za-z']+ runs — the same
tokens the daemon sees — and typos never merge or split them, so the two
sentences line up word for word.

Typos come from two sources, kept independent of the corrector's own cost
model so it isn't graded against itself:
  * real: misspellings people actually made, from Birkbeck's missp,
    aspell and holbrook collections (never the Norvig/Wikipedia sets the
    corrector was tuned on; pairs appearing there are dropped);
  * keyboard: one slip — neighbouring key, dropped, extra or swapped
    letter — with first letters rarely hit, as in typing studies.

Per sentence: no typo 15%, one 65%, two 20% — the untouched sentences and
words measure false changes. Deterministic (fixed seed).

With --runon it builds a separate pair of sets instead,

  data/sentences-runon-{everyday,clinical}-{dev,test}.tsv

each sentence with at most one missed space: two neighbouring words typed
as one, or with a key under the space bar hit in its place ("thebdog").
These do change the word count, so labels stay one per clean word: "s"
on the first word of the joined pair and "S" on the second ("j"/"J" when
the joined form is itself a real word, "anyway", out of reach).
"""
import bz2, os, random, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, 'data')
WORD = re.compile(r"[A-Za-z']+")
SEED = 20261001
SIZES = {'everyday': 3000, 'clinical': 2000}  # split half dev, half test

ROWS = ['qwertyuiop', 'asdfghjkl', 'zxcvbnm']
OFFSETS = [0.0, 0.25, 0.75]
POS = {c: (OFFSETS[r] + i, r) for r, row in enumerate(ROWS) for i, c in enumerate(row)}
NEIGHBOURS = {a: [b for b in POS if b != a and (POS[a][0] - POS[b][0]) ** 2 + (POS[a][1] - POS[b][1]) ** 2 < 1.3 ** 2]
              for a in POS}


def birkbeck(name):
    """{correct: [misspellings]} from a Birkbeck "$word" file."""
    out, right = {}, None
    with open(os.path.join(DATA, name), encoding='latin-1') as f:
        for line in f:
            line = line.strip()
            if line.startswith('$'):
                right = line[1:] if line != '$?' else None
            elif right and line:
                out.setdefault(right, []).append(line.split()[0])
    return out


def tuning_pairs():
    """Typo pairs the corrector was tuned on — excluded from injection."""
    pairs = set()
    with open(os.path.join(DATA, 'spell-testset1.txt')) as f:
        for line in f:
            if ':' in line:
                right, typos = line.split(':', 1)
                pairs.update((right.strip(), t) for t in typos.split())
    for right, typos in birkbeck('wikipedia.dat').items():
        pairs.update((right, t) for t in typos)
    return pairs


def real_misspellings():
    excluded = tuning_pairs()
    table = {}
    for name in ('missp.dat', 'aspell.dat', 'holbrook-missp.dat'):
        for right, typos in birkbeck(name).items():
            for t in typos:
                if (right, t) in excluded or t == right or not WORD.fullmatch(t) or not WORD.fullmatch(right):
                    continue
                table.setdefault(right.lower(), set()).add(t.lower())
    return {k: sorted(v) for k, v in table.items()}


def keyboard_slip(word, rng):
    for _ in range(20):
        w = list(word.lower())
        # First letters are rarely mistyped; otherwise uniform.
        i = 0 if rng.random() < 0.08 else rng.randrange(1, len(w))
        op = rng.choices(['neighbour', 'drop', 'extra', 'swap'], [0.35, 0.25, 0.15, 0.25])[0]
        if op == 'neighbour' and w[i] in NEIGHBOURS:
            w[i] = rng.choice(NEIGHBOURS[w[i]])
        elif op == 'drop' and len(w) > 3:
            del w[i]
        elif op == 'extra':
            c = w[i] if rng.random() < 0.4 else rng.choice(NEIGHBOURS.get(w[i], [w[i]]))
            w.insert(i, c)
        elif op == 'swap' and i + 1 < len(w) and w[i] != w[i + 1]:
            w[i], w[i + 1] = w[i + 1], w[i]
        else:
            continue
        typo = ''.join(w)
        if typo != word.lower() and WORD.fullmatch(typo):
            return typo
    return None


def match_case(typo, original):
    if original.isupper() and len(original) > 1:
        return typo.upper()
    if original[0].isupper():
        return typo[0].upper() + typo[1:]
    return typo


def clean_ok(s, lo, hi):
    if not s or not s.isascii() or not s[0].isupper() or s[-1] not in '.?!':
        return False
    n = len(WORD.findall(s))
    return lo <= n <= hi


def everyday_sentences():
    out = []
    with bz2.open(os.path.join(DATA, 'eng_sentences.tsv.bz2'), 'rt', encoding='utf-8') as f:
        for line in f:
            parts = line.rstrip('\n').split('\t')
            if len(parts) == 3 and clean_ok(parts[2], 5, 25):
                out.append(parts[2])
    return out


def clinical_sentences():
    out = []
    with open(os.path.join(DATA, 'pubmed-surgery.txt')) as f:
        for para in f:
            for s in re.split(r'(?<=[.!?])\s+(?=[A-Z])', para.strip()):
                if clean_ok(s, 6, 35):
                    out.append(s)
    return out


def corrupt(sentence, rng, real):
    tokens = list(WORD.finditer(sentence))
    candidates = [i for i, m in enumerate(tokens) if len(m.group()) >= 3]
    n = rng.choices([0, 1, 2], [0.15, 0.65, 0.20])[0]
    chosen = set(rng.sample(candidates, min(n, len(candidates))))
    labels, pieces, last = [], [], 0
    for i, m in enumerate(tokens):
        word, typo, label = m.group(), None, '-'
        if i in chosen:
            options = real.get(word.lower())
            if options and rng.random() < 0.5:
                typo, label = rng.choice(options), 'r'
            else:
                typo, label = keyboard_slip(word, rng), 'k'
            if typo is None:
                label = '-'
            else:
                typo = match_case(typo, word)
        pieces.append(sentence[last:m.start()])
        pieces.append(typo if typo else word)
        last = m.end()
        labels.append(label)
    pieces.append(sentence[last:])
    return ''.join(pieces), labels


# Keys just above the space bar that a thumb catches instead of it; b and n
# sit right over its middle.
SPACE_NEIGHBOURS = 'xcvbnm'
SPACE_WEIGHTS = [1, 2, 3, 4, 4, 2]


def corrupt_runon(sentence, rng):
    """At most one missed space; labels per clean word (see the docstring)."""
    tokens = list(WORD.finditer(sentence))
    labels = ['-'] * len(tokens)
    # Pairs split by exactly one space, the second word plain lowercase
    # (a capital inside a word reads as deliberate: "inParis").
    pairs = [i for i in range(len(tokens) - 1)
             if sentence[tokens[i].end():tokens[i + 1].start()] == ' '
             and tokens[i + 1].group().islower()
             and "'" not in tokens[i].group()[-1:] + tokens[i + 1].group()[:1]]
    if not pairs or rng.random() < 0.15:
        return sentence, labels, None
    i = rng.choice(pairs)
    glue = '' if rng.random() < 0.8 else rng.choices(SPACE_NEIGHBOURS, SPACE_WEIGHTS)[0]
    typed = sentence[:tokens[i].end()] + glue + sentence[tokens[i + 1].start():]
    labels[i], labels[i + 1] = 's', 'S'
    return typed, labels, tokens[i].group() + glue + tokens[i + 1].group()


def mark_real_runons(rows):
    """Relabels missed spaces whose joined form is a real word ("anyway")."""
    joined = sorted({j for _, _, _, j in rows if j})
    out = subprocess.run(['hunspell', '-d', 'en_US,en_GB', '-G'], input='\n'.join(joined) + '\n',
                         capture_output=True, text=True, check=True).stdout
    valid = set(out.split('\n'))
    result = []
    for clean, typed, labels, j in rows:
        if j and j in valid:
            labels = [{'s': 'j', 'S': 'J'}.get(l, l) for l in labels]
        result.append((clean, typed, labels))
    return result


def mark_real_words(rows):
    """Relabels typos that are themselves valid words ("form" for "from")."""
    typos = {}
    for clean, typed, labels in rows:
        for c, t, l in zip(WORD.findall(clean), WORD.findall(typed), labels):
            if l != '-':
                typos[t] = None
    out = subprocess.run(['hunspell', '-d', 'en_US,en_GB', '-G'], input='\n'.join(typos) + '\n',
                         capture_output=True, text=True, check=True).stdout
    valid = set(out.split('\n'))
    result = []
    for clean, typed, labels in rows:
        labels = ['w' if l != '-' and t in valid else l
                  for t, l in zip(WORD.findall(typed), labels)]
        result.append((clean, typed, labels))
    return result


def write_sets(prefix, name, rows, kinds):
    half = len(rows) // 2
    for split, part in (('dev', rows[:half]), ('test', rows[half:])):
        path = os.path.join(DATA, 'sentences-%s%s-%s.tsv' % (prefix, name, split))
        with open(path, 'w') as f:
            for clean, typed, labels in part:
                f.write('%s\t%s\t%s\n' % (clean, typed, ','.join(labels)))
        counts = ', '.join('%d %s' % (sum(l.count(k) for _, _, l in part), what) for k, what in kinds)
        print('%s: %d sentences, typos: %s' % (os.path.basename(path), len(part), counts), file=sys.stderr)


def main_runon():
    rng = random.Random(SEED + 1)
    sources = {'everyday': everyday_sentences(), 'clinical': clinical_sentences()}
    for name, sentences in sources.items():
        sentences = sorted(set(sentences))
        rng.shuffle(sentences)
        picked = sentences[:SIZES[name]]
        rows = mark_real_runons([(s,) + corrupt_runon(s, rng) for s in picked])
        write_sets('runon-', name, rows, (('s', 'missed spaces'), ('j', 'joined into a real word')))


def main():
    if '--runon' in sys.argv[1:]:
        return main_runon()
    rng = random.Random(SEED)
    real = real_misspellings()
    print('real misspellings for %d words' % len(real), file=sys.stderr)
    sources = {'everyday': everyday_sentences(), 'clinical': clinical_sentences()}
    for name, sentences in sources.items():
        sentences = sorted(set(sentences))
        rng.shuffle(sentences)
        picked = sentences[:SIZES[name]]
        rows = mark_real_words([(s,) + corrupt(s, rng, real) for s in picked])
        half = len(rows) // 2
        for split, part in (('dev', rows[:half]), ('test', rows[half:])):
            path = os.path.join(DATA, 'sentences-%s-%s.tsv' % (name, split))
            with open(path, 'w') as f:
                for clean, typed, labels in part:
                    f.write('%s\t%s\t%s\n' % (clean, typed, ','.join(labels)))
            counts = {k: sum(l.count(k) for _, _, l in part) for k in 'rkw'}
            print('%s: %d sentences, typos: %d real, %d keyboard, %d real-word' %
                  (os.path.basename(path), len(part), counts['r'], counts['k'], counts['w']), file=sys.stderr)


if __name__ == '__main__':
    main()
