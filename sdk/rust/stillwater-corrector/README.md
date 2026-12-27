# stillwater-corrector

Spell check and autocorrect for a language pack's `corrector.wasm` (`world corrector`, `sdk/wit/corrector.wit`): the
system's own engine as a Rust library, so a pack brings the whole of it and depends on nothing the system has.

- `Files`: `freq` ("word count" lines), `fixes` ("typo right" lines), `keyboard` and `rules` (JSON, as a pack for the
  built-in engine has them) and any number of hunspell dictionaries (`.aff`, `.dic`, UTF-8), read by
  [spellbook](https://github.com/helix-editor/spellbook).
- `Engine::new(&files)` in `init` (3 s are allowed; 77,000 words and a dictionary take about 0.2 s), then
  `engine.check(word, sentence_start, &others)` for each word.
- `Others`: the words that aren't the pack's: the person's own and the lists they installed. Answer from `lexicon`.

`pack/` is a whole pack's program made of it, 60 lines with no language in them. For another language, put its files in
`APP_DIR` (`manifest.json`; `assets/`: `words.freq`, `words.aff`, `words.dic`, `fixes.txt`, `keyboard.json`, `rules.json`)
and run `APP_DIR=... build-app.sh pack OUT_DIR`. `examples/make_data.rs` makes the words and fixes of a corpus' counts and a
dictionary, `examples/eval.rs` measures the result. What makes a language different is mostly keys of `rules.json`
(`src/rules.rs`: elisions, compounds, letters written as two, names); for more (the sentence before the word:
`examples/corrector-starter`), add it around `check` in a copy of `pack/`.

It has no I/O, so it runs on the host as well: `examples/dump.rs` prints its answers for a list of words, and
`tools/autocorrect/eval/engine-dump.c` prints the system's. They are to be the same: a change in one goes into the other.

A dictionary the pack can't ship: list it in the manifest's `downloads` with the id `dictionary` and the files `words.aff` and
`words.dic` (UTF-8 or ISO-8859-1, as its authors publish it; `sdk/docs/apps.md`). The person fetches it in Settings; until then the
engine goes by `words.freq`, and with `"compounds": true` takes a word made of listed ones for right. `NO_DICTIONARY=1` measures that.
