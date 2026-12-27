# Language pack with its own corrector (`.swlang`)

German, corrected by the pack's own code instead of the system's engine:
- `src/lib.rs`: `check(request) -> verdict` (`world corrector`, `sdk/wit/corrector.wit`). Compound words the word list
  hasn't got ("Haustur" is "Haustür"), and *das* or *dass* by the sentence so far. For everything else it takes what the
  system's engine says (`lexicon.standard`).
- `assets/`: word counts (`de.freq`, a tiny sample list), QWERTZ key adjacency (`keyboard.json`) and the
  language's rules (`rules.json`)
- `manifest.json`: `parts.corrector`, and the input's `autocorrect.kind` `"wasm"`. `"context": true` asks to be told the
  sentence, which the installer says to whoever installs it; leave it out if you don't need it.

What it decides is a suggestion with a confidence: the system changes the text only when that is high enough, and handles
Backspace's undo, the popup and the person's own words. A corrector has no storage, network or files but its own, and
100 ms for an answer.

A pack with a full word list and dictionary of its own: `sdk/rust/stillwater-corrector`.

## Build & install
```bash
./build.sh
stillwater-app --install out/GermanCorrectorStarter.swlang
```
