#!/bin/sh
# Downloads the public spelling-error sets and clean text ac-eval scores
# against into eval/data/ (gitignored — none of this ships). Re-running is
# a no-op for files already present.
set -eu
cd "$(dirname "$0")"
mkdir -p data

fetch() {
    [ -s "data/$1" ] && return 0
    echo "fetching $1"
    curl -fsSL --max-time 120 -o "data/$1.tmp" "$2"
    mv "data/$1.tmp" "data/$1"
}

# Norvig's dev/test split ("right: wrong1 wrong2 ...") — testset1 is what
# thresholds get tuned on, testset2 stays held out.
fetch spell-testset1.txt https://norvig.com/spell-testset1.txt
fetch spell-testset2.txt https://norvig.com/spell-testset2.txt
# Birkbeck's list of misspellings made by Wikipedia editors ("$right" line
# followed by its misspellings, one per line).
fetch wikipedia.dat https://www.dcs.bbk.ac.uk/~ROGER/wikipedia.dat
# Clean prose for the false-positive rate: every change made here is wrong.
fetch big.txt https://norvig.com/big.txt
# Candidate unigram frequency sources for gen-freq.py.
fetch count_1w.txt https://norvig.com/ngrams/count_1w.txt
fetch en_full.txt https://raw.githubusercontent.com/hermitdave/FrequencyWords/master/content/2018/en/en_full.txt
# LibreOffice's en-US autocorrect replacement list (MPL-2.0) — the source
# of data/fixes.txt, see data/gen-fixes.py. Deliberately not Wikipedia's
# misspellings list: that's the wikipedia.dat test set.
fetch lo-en-US.xml https://raw.githubusercontent.com/LibreOffice/core/master/extras/source/autocorr/lang/en-US/DocumentList.xml
# Medical clean text (surgical PubMed abstracts) for the false-positive rate
# on clinical vocabulary.
python3 ./fetch-pubmed.py
# The GPL-3 medical word list (hunspell-en-med-glut) — not vendored; the
# harness uses it via --user-dir data/medical-user (see install-medical-dict.sh
# for the real install).
if [ ! -s data/medical-user/dicts/en_med_glut.dic ]; then
    mkdir -p data/medical-user/dicts
    fetch medical-user/dicts/en_med_glut.dic https://raw.githubusercontent.com/glutanimate/hunspell-en-med-glut/master/en_med_glut.dic
fi
# ... alongside the repo's own biomedical list, so --user-dir
# data/medical-user mirrors what install-medical-dict.sh sets up.
ln -sf ../../../../data/dicts/biomedical.dic data/medical-user/dicts/biomedical.dic
# Sentence-level evaluation (see make-sentence-sets.py): Tatoeba's English
# sentences (CC-BY 2.0 FR) as everyday clean text, and Birkbeck's other
# misspelling collections as the real-typo source — deliberately not the
# Norvig/Wikipedia sets the corrector is tuned on.
fetch eng_sentences.tsv.bz2 https://downloads.tatoeba.org/exports/per_language/eng/eng_sentences.tsv.bz2
fetch missp.dat https://www.dcs.bbk.ac.uk/~ROGER/missp.dat
fetch aspell.dat https://www.dcs.bbk.ac.uk/~ROGER/aspell.dat
fetch holbrook-missp.dat https://www.dcs.bbk.ac.uk/~ROGER/holbrook-missp.dat
# ... and the typo-injected sentence sets built from them (deterministic).
python3 ./make-sentence-sets.py
python3 ./make-sentence-sets.py --runon
