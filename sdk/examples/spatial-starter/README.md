# Sound engine starter

What an app plays, made to come from where its window is. `./build.sh` makes `out/`; copy `out/org.example.spatial-starter` to
`~/.local/share/stillwater/plugins/` (or open the `.swapp`), then Settings > Sound > Sound engine > Use.

One instance runs for each app that plays. `process` gets its samples and the window's place on the screen, and gives as many
back. It is on the sound thread: no waiting, no allocation you can avoid, a few hundredths of the time the samples last.
Everything it may do, and what happens when it fails: docs/plugins.md, "Spatial sound engines".

- `src/lib.rs` is all of it: two gains a side, a tilt by height, dB for being out of sight or minimized, all of them gliding.
- The settings in the manifest are drawn by Settings. To draw them yourself add a `settings` part and
  `"contributes": { "spatial": { "settingsPage": "ID" } }`, as the built-in engine does.
- The built-in engine is a package like this one, and the place to look for more: measured ears on headphones (`ears.at`),
  a room, notches by height. In the SDK it is `examples/spatial`.

Try it without a session:

```bash
stillwater-spatial --check out/org.example.spatial-starter
stillwater-spatial --render out/org.example.spatial-starter speakers in.wav out.wav -1 0 1 0
```
