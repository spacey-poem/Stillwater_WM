# Data-Only Language Pack Template (`.swlang`)

Pure-data `.swlang` template requiring no Rust compiler or `wasm-tools`:
- `ui/fr_FR.json` — JSON plural-map catalog loaded by `sw::i18n`
- `ac/` — AZERTY physical key adjacency (`keyboard.json`), UTF-8 word counts (`fr.freq`), and `fixes.txt`
- `manifest.json` — declares `fr_FR` UI catalog and `fr-azerty` XKB/autocorrect input source

## Build & Install
```bash
./build.sh
stillwater-app --install out/FrenchStarter.swlang
# or:
stillwater-pkg install out/FrenchStarter.swlang
```

Generate a fresh template of all translatable UI keys from source with:
```bash
stillwater-pkg extract-strings /path/to/Stillwater_WM ui/template.json
```
