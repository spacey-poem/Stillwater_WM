# Writing apps for Stillwater

This guide is for people who build apps for Stillwater without the Stillwater source. You need the
app SDK (this folder) and a computer running Stillwater to try your app on.

An app is a **package**: a `manifest.json` that says what it is and what it asks for, plus an
`app.wasm` (a WebAssembly component) that holds its code. People install it from one file, an
`.swapp` image. Their windows look and behave like the system's own, because the system draws
them: your code says what goes where, and the system renders it with its own controls, fonts,
theme and glass.

Contents: 1. What you need · 2. Your first app · 3. Trying it on a running Stillwater · 4. The
package · 5. manifest.json · 6. Versions and updates · 7. How an app works · 8. The API ·
9. Files, network, playback, clipboard · 10. What an app can't do · 11. Debugging ·
12. Compatibility · 13. Examples

## 1. What you need

| What | Why | How |
|---|---|---|
| Stillwater installed and running | to install and run your app | it brings `stillwater-app` (runs apps, installs images) and `stillwater-pkg` (packs images) |
| This SDK | the ABI (`wit/`), this guide, the build script, examples | the `stillwater-app-sdk` tarball, or `/usr/local/share/stillwater-sdk` on a machine where Stillwater is installed |
| Rust with the wasm32 target | to compile | `rustup target add wasm32-unknown-unknown` (Fedora packages: `rust-std-static-wasm32-unknown-unknown lld`) |
| `wasm-tools` | turns the compiled module into a component | `cargo install --locked wasm-tools` |
| `python3` | the build script reads the manifest | any 3.x |

Apps are written in Rust today: the examples and the build script are Rust. The ABI is
[WIT](https://component-model.bytecodealliance.org/design/wit.html), so other languages that
`wit-bindgen` supports (C, C++, Go via TinyGo, Zig...) can target it, but no template is provided
for them yet.

Build against the SDK that came with the Stillwater you test on (`/usr/local/share/stillwater-sdk`
there): its `wit/` matches that system exactly. See 12.

## 2. Your first app

```bash
cp -r $SDK/examples/app-starter ~/src/my-app
cd ~/src/my-app
```

1. **Name it.** In `manifest.json` set `id` (reverse DNS that you own: `com.example.myapp`),
   `name`, `author` and `description`. Keep `version` at `1.0.0` for now.
2. **Point the build at the SDK.** `build.sh` runs `../../scripts/build-app.sh`, which only
   exists inside the SDK. In your copy, change that line to the SDK's script:
   ```bash
   exec /usr/local/share/stillwater-sdk/scripts/build-app.sh "$here" "${1:-$here/out}"
   ```
3. **Build.** `./build.sh` gives `out/<id>/` (the package folder) and `out/<Name>.swapp` (the image).
4. **Install.** `stillwater-app --install out/<Name>.swapp`, or open the `.swapp` in Files. The
   installer shows what the app asks for; Install turns it on.
5. **Run.** It is in the app list (the start panel, the palette) under its `name`. Or from a
   terminal: `stillwater-app <id> <app id>` (here `stillwater-app com.example.myapp starter`).

The starter has one framed window: the title bar, an opaque tool strip with four pages (icons
with tooltips), a counter kept in storage, a sketch pad with a crosshair cursor, a note sent as a
notification, and an inbox: text files in the app's own storage, shown in Files as a stack that
people can add to (section 9, "Stacks in Files"; it needs the app installed, for its storage).
`src/lib.rs` is about 300 lines and `src/inbox.rs` about 140, both commented.

## 3. Trying it on a running Stillwater

Two ways to put a build in place:

- **The development folder (fastest).** Copy the package folder to
  `~/.local/share/stillwater/plugins/<id>/` (`cp -r out/<id> ~/.local/share/stillwater/plugins/`).
  A package there wins over any installed image of the same id. The first time, turn it on in
  Settings > Plugins (it starts off and asks for its permissions there). After that, rebuild,
  copy, and start the app again: each start loads the `app.wasm` that is there. With a signing key
  (6), `build-app.sh` signs this folder too. Copy all of it: changed after signing, it doesn't run.
- **The image, as people get it.** `stillwater-app --install out/<Name>.swapp` (shows "Reinstall"
  when the version is the same) or `stillwater-pkg install out/<Name>.swapp`. To test the update
  that people will see, raise `version` and open the new image in Files (6).

Your app runs in its own process (`stillwater-app`). **One process per app**: starting it again
while it runs hands the new arguments to the running one (your `activate` is called again). So
close all its windows before starting a new build. A running app keeps the code it started with.

Remove it in Settings > Plugins > Remove, or delete the folder (development) or the image
(`~/Applications/<Name>.swapp`). `stillwater-pkg list` shows every package, its version, whether it
is on and where it comes from.

## 4. The package

```
my-app/                 your project (what build-app.sh reads)
  Cargo.toml            crate-type = ["cdylib"], wit-bindgen = "0.64"
  manifest.json
  src/lib.rs            wit_bindgen::generate!({ path: "wit", world: "standalone" })
  assets/               optional: SVG icons, pictures, fonts; read with draw.asset("name")
  wit -> $SDK/wit       made by build-app.sh
out/<id>/               the package folder: manifest.json, app.wasm, assets/
out/<Name>.swapp        the image: a ZIP with every file stored (not compressed), 4 KiB aligned
```

`scripts/build-app.sh CRATE_DIR [OUT_DIR]` runs `cargo build --release --target
wasm32-unknown-unknown`, `wasm-tools component new` and `validate`, copies the manifest and assets,
and packs the image with `stillwater-pkg pack`. It warns when the version you built is the one
installed. Make an image by hand with `stillwater-pkg pack <folder> Name.swapp`; check one with
`stillwater-pkg info Name.swapp`.

Images are refused when a file is compressed or encrypted, is a symlink, has a name that leaves
the package (absolute, `..`, backslashes), or when there are more than 4096 files or 512 MiB.
An `.swapp` must have an app part.

## 5. manifest.json

```json
{
  "id": "com.example.myapp",
  "name": "My App",
  "version": "1.0.0",
  "sdk": "1",
  "author": "You",
  "description": "One line people see in the installer and in Settings.",
  "parts": { "app": "app.wasm" },
  "permissions": ["notify", "files"],
  "folders": [ { "id": "exports", "title": "Where your exports go", "access": "read-write", "suggest": "PICTURES" } ],
  "net": ["api.example.com"],
  "contributes": {
    "apps": [
      { "id": "main", "title": "My App", "icon": "rocket_launch",
        "windows": [ { "id": "main", "title": "My App", "kind": "window",
                       "size": [900, 600], "minSize": [480, 320], "frame": "titlebar" } ] }
    ],
    "barWidgets": [ { "id": "open", "title": "My App", "icon": "rocket_launch", "opens": "main", "slot": "shortcut" } ],
    "fileActions": [ { "id": "open", "title": "Open in My App", "app": "main", "types": ["image/*"], "multiple": true, "max": 32 } ]
  },
  "limits": { "memoryMiB": 256 }
}
```

**Top level**

| Key | Meaning |
|---|---|
| `id` | Reverse DNS, unique, never changes: it ties updates, permissions and storage together |
| `name`, `author`, `description` | Shown in the installer, Settings and the app list |
| `version` | Dotted numbers. Raise it for every build you hand out (6) |
| `sdk` | The ABI major version you built against: `"1"` |
| `parts.app` | The app part's file (`app.wasm`) |
| `permissions` | What it asks for, shown before it is turned on: `notify`, `launch`, `files`, `net`, `media` (and, for shell parts only, `wm.read`, `wm.manage`, `wm.rules`) |
| `folders` | With `files`: the folders it asks the person to pick. `id`, `title` (the purpose, in words), `access` (`read` or `read-write`), `suggest` (an XDG folder the picker opens on: `PICTURES`, `MUSIC`, `DOCUMENTS`...). Never a path |
| `net` | With `net`: the hosts it may reach (9) |
| `settings` | Values Settings draws a page for and `settings::get` reads: an **array** of `{ "key", "type" (`text`, `bool`, `int`, `choice`...), "title", "default", "choices" }`. An object keyed by name is not read: the app gets no settings at all |
| `limits` | `memoryMiB` (up to 4096), `callMs` (how long one call may run: 1000 to 10000, default 1000) |

**`contributes.apps[]`**: `id`, `title`, `icon` (a Material Symbols name such as `edit`, or
`assets/icon.svg`), `windows[]`. The app starts with the first window open.

**`windows[]`**

| Key | Meaning |
|---|---|
| `id`, `title` | The window's id (`app_host.open-window(id)`) and its first title |
| `kind` | `"window"`: an ordinary window. `"popout"`: floats beside the bar button that opened it, moved by its header |
| `size`, `minSize`, `resizable` | Logical px; resizable by default |
| `layer` | (first window) `"normal"` or `"pip"`: the picture-in-picture layer, on every workspace, above the windows |
| `place` | (first window) `"opener"` (beside the button that opened it, else centred) or `"last"` (where it was last closed) |
| `frame` | The frame the system draws for you (below). Leave it out and your app draws the whole window |

**`frame`**: up to four pieces round your content. The system draws them, with the title, the
window buttons (minimize, maximize, close) and the left pane's pages, so your app looks like the
others and moves, resizes and maximizes like them.

- Shorthands: `"titlebar"` (a top bar), `"sidebar"` (top bar and left pane), `"sidebar-bottom"`,
  `"sheet"` (all of it glass).
- Or an object: `{ "top": true, "left": {...}, "right": {...}, "bottom": { "height": 88 } }`.
  - `left`: `width` (160–360), `folded` (start folded to a rail), `pages: [{ "id", "title", "icon" }]`
    (the system draws them and tells you which one is shown), `"fold": false` for a tool strip
    that never folds (48–360 px wide; its pages are icons with tooltips).
  - `right`: `width`. It hides first when the window gets narrow.
  - `"opaque": true` on `left` or `right`: a solid pane instead of glass (an editor's tools and
    inspector). The top bar stays glass.
- The left pane's folded state and page are remembered per window.

**`barWidgets[]`** with `opens`: a bar button (or, with `"slot": "shortcut"`, a shortcut tile in
the control centre that people can pin) that starts the app, raises it, or closes it.

**`fileActions[]`**: an entry in Files' menu for files of these `types` (MIME, `image/*`
allowed). `title`, `titleMany` (`"Edit {n} pictures"`), `icon`, `app`, `multiple`, `max` (up to
256). It runs your app with `--files` (9). The installer lists the entries; Settings has a switch
for each one.

## 6. Versions and updates

The `id` says which package an image is; `version` says whether it is newer. Versions are
compared number by number (`1.10.0` is newer than `1.9.0`).

| Opened in Files | What happens |
|---|---|
| Not installed | The installer: what it asks for, then Install |
| A higher version, signed by you as the installed one is | Replaced at once, no question ("Updated “My App” 1.1.0") |
| A higher or lower version, the installed one not signed | The installer, with a warning: nothing says it comes from the same author |
| Signed by someone else, or not signed when the installed one is | Refused |
| The installed version | **Nothing is replaced**, even if the code changed: "“My App” 1.0.0 is installed already" (and the app starts) |
| A lower version | Asks first: "The installed version is newer" |

**Raise `version` for every build you give anyone.** `build-app.sh` warns when you build the
installed version. During development, `stillwater-app --install` ("Reinstall") or
`stillwater-pkg install` replaces an image of the same version.

**Sign what you give out.** Run `stillwater-pkg keygen` once: it makes your signing key
(`~/.config/stillwater/signing.key`). From then on `stillwater-pkg pack`, and so `build-app.sh`, signs
each image. The first signed image a person installs ties the id to your key: your updates go in
without a question, and nobody else can ship one, or open your app's storage. Keep a private copy of
the key: without it you can't update the app, and whoever has it can. `stillwater-pkg info Name.swapp`
shows the signature.

An update keeps everything that belongs to the id: the permissions granted, the folders picked,
the Files entries switched on or off and the app's own storage. A host added to `net` in an update
waits until the person approves it (the app is turned on again in Settings).

## 7. How an app works

**Exports and imports.** Your component exports two interfaces and imports the rest (`wit/worlds.wit`,
world `standalone`):

- `plugin`: `init(stash)` once at start, `timer(id)`, `setting-changed(key, value)` (also how
  asynchronous answers arrive: `http:<id>`, `media:...`), `run-command`, `stash`.
- `app`: `activate(app-id, args)` at start and on every later start, and a `window` resource, one
  per open window: `new(window-id, surface)`, `frame(now-ms)`, `paint(canvas)`, `pointer(event)`,
  `key(event)`, `control(id, value)`, `close-requested() -> bool`.

Open windows with `app_host::open_window("main")`; the system creates the `window` resource right
after. The process ends when the last window closes or you call `app_host::quit()`.

**Drawing is immediate.** The system calls `paint(canvas)` and records what you draw; it replays
that until you say something changed:

- `surface.invalidate()` after your state changes: one new `paint`.
- `surface.request-frame()` while animating: `frame(now-ms)` then `paint`, once per display frame,
  for as long as you keep asking.

Only what changed on screen is redrawn and sent to the compositor; you don't manage damage.
Coordinates are logical pixels with the window's top-left at 0,0. With a frame, ask
`frame::area(surface, "content" | "header" | "left" | "right" | "bottom")` **in each paint** (the
areas move when the window resizes or a pane folds) and draw inside them. `frame::page(surface)`
is the left pane's page shown.

**Controls are native.** `controls::button(canvas, "save", rect, "Save", Some("save"), Emphasis::Filled)`
draws the system's button. The system tracks hover, press and keyboard focus by the id and calls
your `control("save", Clicked)`. Values come back as `clicked`, `toggled(bool)`, `changed(f32)`,
`edited(text)`, `submitted(text)`. Draw the control again in every paint with the current value.
The frame's own events use the same path: `control("frame.page", edited(page))`.

**Text, icons, theme.** `canvas.text(s, at, style)`: `at` is the top-left of the text's box; with
`max-width` set, `align` centres or right-aligns inside it. `draw::measure-text` measures.
`canvas.icon(name, rect, color)` takes a Material Symbols name, `app:<desktop id>`, or an
`assets/` SVG. Take colours from `theme::current_palette()` (background, surface, surface-variant,
on-surface, on-surface-variant, primary, on-primary, accent, outline, error) and radii from
`theme::current-metrics()`, so your app follows light and dark and the person's accent; you get
`setting-changed` when the theme changes.

The palette you are given is a fixed reference palette, not the person's: their colours (from their
wallpaper and choices) could tell one person from another, so no app is told them. Use the palette's
colours as they are, changing only their alpha: on your window the system draws each one as the
person's own colour (keeping your alpha), so your app still looks like the rest of the desktop. A
colour you mix from them (a lighter primary, a blend) isn't one of them, and stays the reference's.
Inside a `raster` the reference colours are kept: what you read back is what you drew.
`window-radius` is a fixed 18. `is-dark` is the person's.

**Input.** `pointer` gets enter, motion, leave, press, release and scroll, in window coordinates;
return true when you used it. `key` gets XKB keysyms with modifiers and the text produced, and
key releases too (`pressed: false`), so you can tell what is held (Space to pan, Shift).
Pointer events carry no modifiers: track Shift, Ctrl and Alt from `key`.

**Cursor and tooltips.** `frame::set_cursor(surface, Cursor::Crosshair)` sets the pointer's shape
over what you draw (CSS names: `pointer`, `text`, `crosshair`, `move`, `grab`, `grabbing`,
`zoom-in`, `nwse-resize`...). It stays until you change it: set it from `pointer` as the pointer
crosses into and out of things. The system's controls and the window edges keep their own.
`controls::tip(canvas, id, "Title\nWhat it does", TipSide::Right)` after drawing a control gives it
a tooltip (shown after half a second; the first line is the title, the rest wrap at 320 px).

**Typing.** `controls::text_field` and `text_area` are the system's editors: selection, undo, input
methods (preedit, candidates), cut, copy and paste. `controls::focus(id)` gives one the keyboard.
Keys a field doesn't use go on to your `key`.

**Dragging text.** Fields and text areas take text dropped on them, and a text area's selection can be
dragged out, with nothing to do on your side. For your own drawing there are two regions (draw what
they look like yourself):

```rust
// Drag this row out, into any app. A plain click on it still arrives as Clicked.
controls::drag_text(c, "quote:7", row, &quote);
// Take drops here: true while a drag is over it, so you can light it up.
if controls::drop_text(c, "inbox", zone) { /* draw a highlight */ }
// in control(): ("inbox", ControlValue::Edited(text)) is what was dropped
```

Drops are copies of plain text (UTF-8; files arrive as their paths, one a line), up to 4 MiB; what you
drag out, up to 1 MiB. Your app learns nothing about a drag until it is dropped on it.

**Content controls.** For apps that show a catalogue (films, music, photos, books), `controls` also
draws the larger pieces, in the system's look and motion, so you lay them out and the system paints,
animates and hit-tests them:

| Call | Draws | Reports (`on-control`) |
|---|---|---|
| `art(c, r, image, placeholder-icon, radius, round)` | a picture cropped to fill, faded in once it loads; an icon on a tint while it doesn't | — |
| `media-tile(c, id, r, image, tile-spec)` / `media-tile-height` | a poster or square tile: art, title, subtitle, corner badges, a progress line; hover lifts it and shows a menu button | `clicked`; right-click or the menu button: `edited("menu")` |
| `shelf-header(c, id, r, shelf-spec)` | a section title with an optional action link and back/forward pills | `edited("action" \| "back" \| "forward")` |
| `hero-banner(c, id, r, image, hero-spec)` | a wide banner: picture, scrim, kicker, title, meta, text and buttons | `clicked`; a button: `edited(its value)` |
| `backdrop(c, r, image, opacity)` | a page's header picture fading into the background | — |
| `rating(c, id, r, value, editable)` | five stars for a 0..10 value, half steps, and the number; hover previews | `changed(1..10)` |
| `progress-bar(c, r, value)` | a thin determinate bar | — |
| `media-row(c, id, r, image, row-spec)` / `media-row-height` | a list row: thumbnail, title, meta, wrapped text, trailing actions | `clicked`; an action: `edited(its value)` |
| `disclosure(c, id, r, disclosure-spec)` | a header that opens and closes (chevron turns), with a trailing action | `clicked`; the action: `edited(its value)` |
| `page-state(c, id, r, page-state-spec)` | loading, empty and error pages: icon, title, text, a button | `edited("action")` |
| `skeleton(c, r, radius)`, `card(c, r)` | a shimmering placeholder; a raised panel | — |
| `styled-icon-button(c, id, r, icon, kind, selected, tip)` | an icon button in any emphasis (a filled back button over a picture) | `clicked` |
| `chip-width(c, label, icon, selected)`, `segmented-width(c, options)` | the width those controls want, to lay them out before drawing | — |
| `ease(c, key, target, curve)` | a value that eases toward `target` across frames (scrolling a shelf, a header shrinking); `snap` jumps | — |

Controls see only what lies inside the canvas's clip, so a list you clip under a header can't be
clicked through it. `examples/app-starter` keeps to the basic controls; a full catalogue app built
with these is Watchlist (`dev.stillwater.watchlist`).

**Pictures.** `draw::Image::decode(bytes)` decodes at once, on your app's one thread: fine for
`assets/` at start, not for what arrives while the app is on screen. A JPEG takes milliseconds, so
decoding the posters of a scrolling list in `paint` (or in the `setting-changed` that brings a
download) drops frames. `Image::decode_later(bytes, max_side)` hands the bytes to the system's
worker threads and returns a ticket at once. When it is done, your `setting-changed` gets
`("image:<ticket>", boolean ok)`; `Image::take_decoded(ticket)` then gives the image, once.
`max_side` > 0 scales a larger picture down to that many px on its long side (thumbnails from
photos). Keep a picture's state (wanted, decoding, ready, failed) so `paint` only looks up what is
ready, and drop what you haven't drawn for a while: an app holds at most 4096 images.

**Timers and time.** `host::timer_start(ms, repeat) -> id` calls your `timer(id)` (64 at most at once);
`host::now_ms()`, `host::wall_clock()`.

**State.** Your code runs on one thread; keep state in a `thread_local!` `RefCell` (the
examples do). A call that runs longer than `callMs` (default and least 1 s, at most 10 s) or traps stops the app:
its windows show "stopped". Split long work into steps run from a timer.

## 8. The API

The WIT files are the reference: each function has a comment. By area:

| File | Interface | For |
|---|---|---|
| `app.wit` | `app` (export), `app-host` | windows, `open-window`, `quit` |
| `frame.wit` | `frame` | areas, pages, title, cursor |
| `ui.wit` | `draw` | the canvas: rects, ovals, lines, paths, text, icons, images (decode, pixels, encode), shadows, glass, clips, layers, offscreen canvases |
| `ui.wit` | `controls` | buttons, icon buttons, toggles, sliders, text fields and areas, list and nav rows, tooltips, focus |
| `ui.wit` | `controls` (content) | covers (`art`), poster tiles, shelf headers, hero banners, backdrops, star ratings, progress bars, media rows, disclosures, page states, skeletons, cards; `chip-width`, `segmented-width`; `ease` |
| `ui.wit` | `theme`, `surface`, `input-types` | palette and metrics; invalidate, request-frame, begin-move; events |
| `host.wit` | `host`, `storage`, `clipboard` | log, clock, timers, open a URL; a key-value store; the clipboard |
| `files.wit` | `files` | the app's own storage, picked folders, opened files, the file picker |
| `stacks.wit` | `stacks` | stacks of your own files shown in the Files app; files people add to them |
| `http.wit` | `http` | requests to listed hosts |
| `media.wit` | `media` | audio playback with a queue, MPRIS, scans of a music folder |
| `video.wit` | `video` | streams in the system's video player (picture-in-picture or full screen), MPRIS |
| `notify.wit` | `notify`, `launch` | notifications and OSD; start a desktop app |
| `settings.wit` | `settings` | values declared in the manifest's `settings` (Settings draws the page) |
| `types.wit` | `types` | rect, point, color (`0xAARRGGBB`), value, severity |

`plugin.wit`, `wm.wit`, `widgets.wit`, `bar.wit`, `settings-page.wit` are for the other kind of
package, a shell plugin (bar widgets, window rules), shown by `examples/wasm-hello`.

## 9. Files, network, playback, clipboard

The system is the only broker: your app never gets a path or a socket, only calls that the system
checks. People grant access in windows your app can't draw, and Settings lists every grant with a
way to take it back.

- **Your own storage**, folder id `"app"` in `files`: encrypted, opened when the person signs in,
  reachable by your app alone, kept across updates, removed with the app. No permission needed.
  `files::write("app", "library.json", 0, bytes, true)`, `read`, `list`, `stat`, `remove`,
  `make-dir`, `rename`. `files::granted("app")` is none while it is locked. The key-value
  `storage` interface is there too, for small values.
- **Picked folders** (permission `files`, manifest `folders`): `files::granted(id)` says whether the
  person has picked one (some(true) read-write, some(false) read-only). `files::request(id)` opens the
  system's folder picker; the answer comes as `setting-changed("folder:<id>", boolean)`. Paths are relative to the folder and can't
  leave it (`..` and symlinks are refused). Reads are capped per call: read large files in pieces.
- **Opened files** (`fileActions`, or the picker): your app is started with `--files <id>...`
  (`activate`'s args), one id per file, no permission needed. `files::name(id)` is its name;
  `read(id, "", ...)` reads it. You may **create new files beside it** (`write(id, "photo
  (edited).jpg", ...)`, a new name without `/`) and change only files you created. The original
  and the rest of its folder can't be written or read. `files::pick(title, types, multiple)` opens
  the file picker; the files arrive as `control("files.picked", edited("<id>\n<id>..."))`.
- **Network** (permission `net`, manifest `net`): `http::send(request) -> id`; the answer is
  announced as `setting-changed("http:<id>", ...)` and collected with `http::take(id)`. HTTPS only
  (plain HTTP for hosts on the local network). Each redirect is checked against the list. List
  entries: `api.example.com`, `*.cdn.example.com`, `localhost`, `nas.local`, `lan:name` (a public
  name that may resolve to the local network). An internet name can't reach the local network
  unless listed with `lan:`. Limits: 8 at a time, 4 MiB request, 16 MiB answer, 30 s.
- **Playback** (permission `media`): the system plays files from a granted folder (libmpv), keeps
  the queue, and shows the player in the bar and over MPRIS; the samples never pass through your
  app. The process stays while it plays. Your player shows in the bar only while its queue has
  something in it.
- **Video** (permission `media`, `video` interface): `video::play(spec)` streams an http(s) URL in
  the system's video player, with its own controls; `set-info` adds the heading, picture,
  storyboards, subtitles and your action buttons. The system's media controls (the bar, media keys,
  MPRIS as `org.mpris.MediaPlayer2.stillwater_video`) show the stream under your app's name with the
  spec's `title`, `subtitle` and `art-url` (or `set-info`'s), and can pause, seek, change the volume
  and stop it. A stop from there comes to you as `setting-changed("video:closed", "user")`, as from
  the player's own close button.
- **Stacks in Files** (no permission, `stacks` interface): show some of your storage's files as a
  stack in the Files app (its stacks button, and a page of its own at `stack://<package>/<id>`), so
  people can see your working files without you exporting them. `stacks::publish(stack)` shows a
  stack or replaces the one with its id: `id` (1-40 of `a-z0-9-`), `title`, `items` (each a path in
  `"app"` and the name to show) and `accepts` (MIME types or patterns such as `image/*`; empty means
  people can't add to it). `stacks::withdraw(id)` removes it. At most 16 stacks of 1000 items. A
  stack stays after your app quits; publish it again whenever its files change. **Adding:** when
  someone drops or pastes files on your stack, or picks it in "Add to stack…", Files offers them to
  your app. Your app is started first if it isn't running. `activate` gets `--offer <stack id> --files <id>...`,
  opened files as above. Read each one, copy what you take into your storage, and call
  `stacks::answer(id, true, "")`, or turn it down with `stacks::answer(id, false, "Not a picture")`.
  Answer every file within 30 s (later, it counts as turned down); you may answer from a later
  timer or frame. Files shows the person what you took, and your reasons for the rest. The
  originals are never changed. Files of a type you don't accept are turned down by Files without
  reaching you. The starter's Inbox page (`examples/app-starter/src/inbox.rs`) is a whole example.
- **Clipboard** (no permission): `clipboard::read()` returns text, an image (PNG) or files, but
  only while the person is pasting (within a second of a key press or click in your window).
  `write-text` and `write-image` work any time.
- **Notifications** (`notify`): `notify::send(title, body, icon)`; `osd(icon, text, level)`.
  **Launch** (`launch`): start a desktop app by its desktop id. `host::open_url` opens a link in
  the person's browser.

## 10. What an app can't do

There is no import for any of these, so a WebAssembly component can't do them at all: read files
outside its storage, picked folders and opened files; open sockets or reach hosts not listed;
start processes; see other windows or the screen; read keys sent to other windows; read the
clipboard unless the person is pasting; touch accounts, power, monitors or the session. Window
management (moving other windows, rules) belongs to shell plugins with the `wm.*` permissions.

## 11. Debugging

- **Logs.** `host::log(severity, text)` goes to the app's stderr. Run it from a terminal to see
  it: close its windows, then `stillwater-app <id> <app id>`. `STILLWATER_APP_DEBUG=1` shows
  debug lines too. Manifest problems are logged at start as `manifest: ...` warnings.
- **It doesn't start.** `stillwater-pkg list`: is it there, is it `on`, where is it loaded from (a
  development folder wins over an image)? An app of a package that is off doesn't start: turn it
  on in Settings > Plugins. `stillwater-pkg info Name.swapp` shows an image's manifest and files.
- **It stops** ("stopped" in its windows): a trap (a Rust panic, an out-of-bounds access) or a call
  over its time. The terminal shows which. Close the windows to end the process.
- **Missing import at start**: the app uses something newer than the Stillwater it runs on (12).
- **Dropped frames**: `STILLWATER_APP_SLOW_MS=4 stillwater-app <id> <app id>` logs every call over
  4 ms (`paint took 9 ms`; 16 by default); `STILLWATER_APP_PROFILE=1` prints each frame's stages
  (`record`: your paint and the system's controls; `damage`, `replay`, `swap`: the system's
  drawing). A slow `paint` usually decodes or measures something it could keep.
- **Look and feel**: every control, the frame, tooltips and cursors come from the system, so test
  in light and dark and with blur off (Settings) rather than styling them.

## 12. Compatibility

The ABI is the WIT package `stillwater:plugin@1.x` (the first line of `VERSION`). Within 1.x it
only grows: functions and interfaces are added, never changed or removed. An app built against an
older 1.x SDK runs on every newer Stillwater. An app that calls something added later won't start
on an older Stillwater (a missing import). So build against the SDK of the oldest Stillwater you
want to support, and test on it; the SDK installed with a Stillwater (`/usr/local/share/stillwater-sdk`)
matches it exactly.

## 13. Examples

| Folder | Shows |
|---|---|
| `examples/app-starter` | the template: a framed window with an opaque tool strip and pages, controls with tooltips, a cursor, storage, a notification, a stack in Files (`src/inbox.rs`) |
| `examples/app-frames` | each frame style, and a player layout using all four pieces (header search, pages, right pane, bottom bar) |
| `examples/wasm-hello` | a shell plugin (not an app): a bar widget with a popout, a desktop widget, window rules, a command |
| `examples/ime-starter` | a `.swlang` WASM input method (`world ime`, `ime.wasm`) translating romaji syllables from `assets/syllables.tsv` |
| `examples/lang-starter` | a data-only `.swlang` language pack with a JSON plural-map UI catalog, AZERTY XKB layout, and UTF-8 autocorrect dictionary |

Each builds with its own `./build.sh` inside the SDK.
