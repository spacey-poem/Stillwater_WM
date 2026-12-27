#!/usr/bin/env bash
# Makes a language pack's data again from its sources: lang-data.sh fr|de [WORK_DIR]
#   data/words.freq   FrequencyWords (OpenSubtitles 2018), the words the dictionary accepts, with data/extra-words.txt
#   data/fixes.txt    LibreOffice's autocorrect list, with data/fixes-extra.txt
#   dict/             the dictionary, in UTF-8, and its licence (German's is a download of its pack's: WORK_DIR/dict)
# THIRD_PARTY.md says whose each is. With SENTENCES=1 it also fetches what the corrector is measured with (Tatoeba's
# sentences: WORK_DIR/sentences) and measures it (sdk/rust/stillwater-corrector/examples/eval.rs); NO_DICTIONARY=1 as before a pack's dictionary is downloaded.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
lang="${1:?usage: lang-data.sh fr|de [WORK_DIR]}"
work="${2:-$(mktemp -d)}"
mkdir -p "$work"
get() { [ -s "$work/$1" ] || curl -fL --retry 2 -sS -o "$work/$1" "$2"; }
lo=https://raw.githubusercontent.com/LibreOffice
case "$lang" in
fr)
    pack="$root/packages/lang-fr-fr" three=fra
    dict="$pack/dict"
    get dict.zip https://grammalecte.net/dic/hunspell-french-dictionaries-v7.7.zip
    mkdir -p "$work/zip"
    # Every spelling, that before and that since 1990: both are right.
    python3 -Ic 'import sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
for n in ("fr-toutesvariantes.aff", "fr-toutesvariantes.dic", "README_dict_fr.txt"): open(sys.argv[2] + "/" + n, "wb").write(z.read(n))' "$work/dict.zip" "$work/zip"
    cp "$work/zip/fr-toutesvariantes.aff" "$dict/words.aff"
    cp "$work/zip/fr-toutesvariantes.dic" "$dict/words.dic"
    cp "$work/zip/README_dict_fr.txt" "$dict/LICENSE"
    ;;
de)
    pack="$root/packages/lang-de-de" three=deu
    # (Not the pack's: the person downloads it. It is as its authors publish it, in ISO-8859-1.)
    "$root/packages/fetch-downloads.sh" "$pack" "$work"
    dict="$work/dict"
    mkdir -p "$dict"
    from="$work/dev.stillwater.lang.de-de/dictionary"
    iconv -f ISO-8859-1 -t UTF-8 "$from/words.aff" | sed 's/^SET ISO8859-1/SET UTF-8/' >"$dict/words.aff"
    iconv -f ISO-8859-1 -t UTF-8 "$from/words.dic" >"$dict/words.dic"
    ;;
*) echo "no sources for '$lang' here" >&2; exit 1 ;;
esac
get freq.txt "https://raw.githubusercontent.com/hermitdave/FrequencyWords/master/content/2018/$lang/${lang}_full.txt"
get autocorr.xml "$lo/core/master/extras/source/autocorr/lang/$lang/DocumentList.xml"
python3 -I - "$work" <<'PY'
import html, re, sys
text = open(sys.argv[1] + "/autocorr.xml", encoding="utf-8").read()
plain = lambda s: html.unescape(s).replace("’", "'")
pairs = {plain(a): plain(b) for a, b in re.findall(r'block-list:abbreviated-name="([^"]*)" block-list:name="([^"]*)"', text)}
with open(sys.argv[1] + "/pairs.txt", "w", encoding="utf-8") as f:
    for a, b in sorted(pairs.items()):
        if a != b and re.fullmatch(r"[^\W\d_]{2,}", a) and re.fullmatch(r"[^\W\d_][^\W\d_' ]*", b): f.write(f"{a} {b}\n")
PY
cd "$root/sdk/rust/stillwater-corrector"
run() { cargo run --release -q --example "$1" --target-dir "${CARGO_TARGET_DIR:-$root/build/corrector-tools}" -- "${@:2}"; }
run make_data words "$work/freq.txt" "$dict"/words.{aff,dic} "$pack/data/extra-words.txt" 10 >"$work/words.freq"
run make_data fixes "$work/pairs.txt" "$dict"/words.{aff,dic} "$pack/data/fixes-extra.txt" >"$work/fixes.txt"
mv "$work/words.freq" "$work/fixes.txt" "$pack/data/"
wc -l "$pack"/data/{words.freq,fixes.txt}
if [ -n "${SENTENCES:-}" ]; then
    get sentences.bz2 "https://downloads.tatoeba.org/exports/per_language/$three/${three}_sentences.tsv.bz2"
    # The first part is what the rules were tuned with; measure with the second (PART=2, the default).
    bzcat "$work/sentences.bz2" | cut -f3 | shuf --random-source=<(yes) | tail -n +$((1 + (${PART:-2} - 1) * 12000)) | head -n 12000 >"$work/sentences" || true
    mkdir -p "$work/pack"
    rm -f "$work"/pack/*
    cp "$pack"/data/* "$work/pack/"
    [ -n "${NO_DICTIONARY:-}" ] || cp "$dict"/* "$work/pack/"
    run eval "$work/pack" "$work/sentences" /dev/null "${SHOW:-0}"
fi
