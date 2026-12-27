# Stillwater app SDK

Build apps for Stillwater (WebAssembly packages, installed from one `.swapp` file) without the
Stillwater source. Test them on a computer running Stillwater.

- `docs/apps.md`: the guide (start here)
- `wit/`: the ABI, with a comment on every function
- `scripts/build-app.sh`: builds a Rust app into a package folder and an `.swapp`
- `examples/app-starter`: the template to copy
- `examples/app-frames`, `examples/wasm-hello`: more examples
- `rust/stillwater-egui`, `examples/egui-popout`: egui in a plugin (docs/apps.md "egui")
- `examples/bar-starter`, `examples/tidebar`: a bar of your own, small and in full
- `examples/backlit`: a lock screen of your own (docs/apps.md "Lock screens")
- `skills/stillwater-bar/SKILL.md`: how to make a bar with popouts and animations, for people and for coding
  agents (Claude Code: `ln -s "$PWD/skills/stillwater-bar" ~/.claude/skills/`)
- `VERSION`: the ABI version and when this SDK was made

```bash
cd examples/app-starter && ./build.sh          # out/dev.example.starter/ and out/Starter.swapp
stillwater-app --install out/Starter.swapp     # on the running Stillwater: review, Install
stillwater-app dev.example.starter starter     # or find "Starter" in the app list
```
