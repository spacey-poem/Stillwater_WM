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
  "icon": "rocket_launch",
  "preview": [
    { "box": [0, 0, 100, 100], "fill": ["primaryContainer", "surfaceContainerHigh"] },
    { "box": [12, 18, 76, 64], "fill": "surface" },
    { "icon": "rocket_launch", "at": [50, 50, 32], "fill": "primary" }
  ],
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
| `icon` | A Material Symbols name, or `assets/<file>`. Without it: your first app's icon |
| `preview` | Your square picture in Settings and the installer, as shapes in the person's own theme colours and roundness, on a square of 100 by 100: `box` [x, y, w, h], `circle` [x, y, r], `path` (SVG path data) or `icon` with `at` [x, y, size]. `fill`: a role (`primary`, `tertiaryContainer`, `surface`, `onSurface`, `outline`...) or two for a gradient; `opacity`; `stroke` (a line's width); a box's `round`: 1 the theme's corners for its size, 0 to 3, or `"full"`. At most 48, drawn in order. Without it: your icon on a square |
| `version` | Dotted numbers. Raise it for every build you hand out (6) |
| `sdk` | The ABI major version you built against: `"1"` |
| `parts.app` | The app part's file (`app.wasm`) |
| `permissions` | What it asks for, shown before it is turned on: `notify`, `launch`, `files`, `net`, `sockets`, `media`, `background` (and, for shell parts only, `desktop.read`, `wm.manage`, `wm.rules`). `desktop.read` can't be combined with an app part or any of the first six: a package sees the desktop or has a way out, never both. `feeds.read` (other plugins' feeds) is the same |
| `publishes` | The feed kinds it publishes (`["weather"]`): see "Feeds" |
| `background` | With `background`: `{"run": "interval", "everyMinutes": 30}` or `{"run": "always"}`: see "Running in the background" |
| `folders` | With `files`: the folders it asks the person to pick. `id`, `title` (the purpose, in words), `access` (`read` or `read-write`), `suggest` (an XDG folder the picker opens on: `PICTURES`, `MUSIC`, `DOCUMENTS`...). Never a path |
| `net` | With `net`: the hosts it may reach (9) |
| `endpoints` | With `sockets`: the servers it talks to in a protocol of its own: see "Talking to a server in its own protocol" |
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
  - `"split": true`: the left pane goes up to the window's top with a header of its own, and the bar is over the
    content alone (Files, Settings and Music look like that). Without it the bar runs over the pane.
  - `"opaque": true` on `left` or `right`: a solid pane instead of glass (an editor's tools and
    inspector). The top bar stays glass.
- The left pane's folded state and page are remembered per window.
- The window buttons are at the left or the right end, as the person chose for all windows. Draw your own
  controls in the `header` area and never count on where the buttons are.

**`barWidgets[]`** with `opens`: a bar button (or, with `"slot": "shortcut"`, a shortcut tile in
the control centre that people can pin) that starts the app, raises it, or closes it. `"motion"` says how its window, or a
widget's popout, comes out of the button: `"bar"` (default: the bar in force's animation if it has one, else the system's),
`"host"` (always the system's) or `"none"` (no animation: animate your own content).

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
  for as long as you keep asking. Each one draws your whole window again, up to 165 times a second: ask only while
  something moves, and for what goes on and on (a level meter) use a timer of 40 ms or more with `invalidate()`.
  Frames that change nothing on screen come slower after a moment (10 a second), and a hidden window gets none.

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
Keys a field doesn't use go on to your `key`. In a popout the on-screen keyboard comes for them by itself. For a field
you draw yourself there, call `controls::text_input(c, rect, secret)` in each paint while it has the keyboard (egui
fields through `stillwater-egui` need nothing).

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

**Keyboard and screen readers.** In every app window Tab goes from control to control, F6 from part to part (title bar, side
pane, content...), the arrows move inside a list or toolbar, Enter and Space press, Menu is a right click, and a
screen reader hears all of it. The system's controls are in that without a line of yours. What you draw and
hit-test yourself is not, until you say what it is, in the same `paint` and at the same place:

```rust
controls::begin_group(c, "songs", GroupKind::List, "Songs");         // one stop of Tab, the arrows inside
for i in visible_rows {
    draw_row(c, r, &song);
    controls::region(c, &format!("song/{i}"), r, &RegionSpec {       // i: in the whole list, not on the screen
        kind: RegionKind::Row, name: song.title, description: song.artist,
        selected: playing, enabled: true, opens_menu: false, has_menu: true,
    });
}
controls::end_group(c);
controls::name_control(c, "seek", "Position", "0:42 of 3:10");       // a slider or an icon nothing drawn names
```

- A press on a region reaches your `pointer` as a press and a release in the middle of what shows of it (Menu: with
  the right button), so your own hit test answers it and there is no second way to write.
- A menu or a dialog you draw over the window is a group of kind `Menu` or `Dialog`: while it is drawn the
  keyboard stays in it, and goes back to what opened it afterwards. Escape comes to your `key`, as before.
- A list may draw only the rows that show. At its last row the system sends your `pointer` a scroll there, paints
  again and goes on, so rows need ids that stay theirs while they scroll.
- Tab and F6 come to your `key` first while no control has the keyboard: return true to keep them. While one has, Enter,
  Space and the arrows are its; everything else is yours as ever. In a text area Tab is typed and Ctrl+Tab leaves it.
- It draws nothing, and does next to nothing while nobody uses it. These calls need the Stillwater they came with (12).

`packages/music` (in the SDK's repository) does all of this. Try yours without a mouse once.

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
| `sockets.wit` | `sockets` | connections in your own protocol, to servers the manifest names or the person gives |
| `media.wit` | `media` | audio playback with a queue, MPRIS, scans of a music folder |
| `video.wit` | `video` | streams in the system's video player (picture-in-picture or full screen), MPRIS |
| `montage.wit` | `montage` | editing video and sound: stills, waveforms, a timeline with crops, effects and blends, its preview, saving it (permission `media`) |
| `notify.wit` | `notify`, `launch` | notifications and OSD; start a desktop app |
| `settings.wit` | `settings` | values declared in the manifest's `settings` (Settings draws the page) |
| `types.wit` | `types` | rect, point, color (`0xAARRGGBB`), value, severity |

`plugin.wit`, `wm.wit`, `widgets.wit`, `bar.wit`, `settings-page.wit`, `bar-settings.wit` are for the other kind of
package, a shell plugin (bar widgets, window rules), shown by `examples/wasm-hello`.

## 9. Files, network, playback, clipboard

The system is the only broker: your app never gets a path or a network socket itself, only calls that the system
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
  An opened id is good for this run only: `files::keep(id)` gives a name to store in a project, `files::recall(name)` opens
  the file again later (read-only), `files::forget(name)` when nothing uses it.
- **Network** (permission `net`, manifest `net`): `http::send(request) -> id`; the answer is
  announced as `setting-changed("http:<id>", ...)` and collected with `http::take(id)`. HTTPS only
  (plain HTTP for hosts on the local network). Each redirect is checked against the list. List
  entries: `api.example.com`, `*.cdn.example.com`, `localhost`, `nas.local`, `lan:name` (a public
  name that may resolve to the local network). An internet name can't reach the local network
  unless listed with `lan:`. The list holds for streams you hand to playback too, with everything they
  lead to: list the hosts a playlist's segments come from (a refused one is named in the app's log:
  `stream refused: cdn.example.com:443`). For anything but HTTP, or a server only the person knows: `sockets`, below. There is no device discovery (mDNS, SSDP) and no UDP.
  Limits: 8 at a time, 4 MiB request, 16 MiB answer, 30 s.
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
  stack lasts as long as your app runs: publish at every start, and again whenever its files change. **Adding:** when
  someone drops or pastes files on your stack, or picks it in "Add to stack…", Files offers them to
  your app. `activate` gets `--offer <stack id> --files <id>...`,
  opened files as above. Read each one, copy what you take into your storage, and call
  `stacks::answer(id, true, "")`, or turn it down with `stacks::answer(id, false, "Not a picture")`.
  Answer every file within 30 s (later, it counts as turned down); you may answer from a later
  timer or frame. Files shows the person what you took, and your reasons for the rest. The
  originals are never changed. Files of a type you don't accept are turned down by Files without
  reaching you. The starter's Inbox page (`examples/app-starter/src/inbox.rs`) is a whole example.
  **Editing in another app:** `stacks::publish_library` also takes files handed over to you (`opened:<n>`) and files of
  your package's `assets/`, each with a `key` of your choice, and `editable`: Files then offers "Edit with…". The other app gets a
  copy, never your file. `setting-changed` tells you: `stacks:edit` (it is out: don't let it be changed or deleted
  meanwhile), `stacks:edited` (the changed file, as an opened file: read it, then `stacks::answer` it; turned down, it stays
  out and the person reads why), `stacks:released` (it is back). The texts are in `wit/stacks.wit`. Your process is kept
  running without a window while something is out, so work then by timers, not by frames.
- **Clipboard** (no permission): `clipboard::read()` returns text, an image (PNG) or files, but
  only while the person is pasting (within a second of a key press or click in your window).
  `write-text` and `write-image` work any time.
- **Notifications** (`notify`): `notify::send(title, body, icon)`; `osd(icon, text, level)`.
  **Launch** (`launch`): start a desktop app by its desktop id. `host::open_url` opens a link in
  the person's browser.

### Talking to a server in its own protocol

MQTT, SMB, IMAP, a printer: with the permission `sockets` your app opens connections and speaks whatever it likes over them. You bring the
protocol; the system decides only where to. Name each server in the manifest:

```json
"permissions": ["sockets"],
"endpoints": [
  { "id": "cloud", "address": "mqtt.example.com:8883", "tls": true },
  { "id": "broker", "title": "MQTT broker", "ask": true, "port": 1883, "find": "_mqtt._tcp" }
]
```

`cloud` you know beforehand: it is shown and approved when the app is installed. `broker` is the person's own, at home or anywhere:
`sockets::ask("broker")` opens a card of the system's where they type its address (`port` is used unless they give one). With `find`, the type such servers announce on the
network (`avahi-browse -a` shows them; a list of up to 4 works too), the card also lists those that are there, to pick from. Your app gets that
server and no other, and isn't told what else was found. The code after that is the same for both:

```rust
match sockets::address("broker") {
    None => sockets::ask("broker")?,          // answer: setting-changed("endpoint:broker", boolean)
    Some(_) => { let id = sockets::connect("broker")?; sockets::write(id, &hello)?; }
}
// plugin.setting-changed("socket:<id>", boolean(open)): open, bytes came, room to write again, or over.
// Read until it gives nothing, then look at sockets::status(id).
```

- **`"tls": true`**: the system encrypts and checks the server's certificate; you read and write plain bytes. Set it for anything on the
  internet. One endpoint is either: for a server at home without TLS and one on the internet with it, list two. A certificate the server made
  itself is refused; bring your own TLS (rustls) over an endpoint without `tls` if you must take those.
- `write` takes what fits (1 MiB waits at most) and says how much; go on at the next `setting-changed`. What you write while it connects waits.
- Nothing connects again by itself: use a timer, and wait longer each time.
- The person can take an address back in Settings: `setting-changed("endpoint:<id>", false)`, and its sockets close.
- **`rust/stillwater-sockets`** makes `Stream`, a non-blocking `std::io::Read` and `Write`, so a crate that works on any stream works here:
  `stillwater_sockets::stream!(crate::stillwater::plugin);`
- With `background` too, an app can stay connected with no window.

`examples/mqtt` is a whole client: its protocol in one file that knows nothing of Stillwater (and is tested on its own with `cargo test`), a
broker at home and one on the internet, connecting again, and sending.

### Feeds

A package can publish small snapshots for private plugins (bars): list the kinds in the
manifest (`"publishes": ["weather"]`) and call `feeds.publish(kind, data)`. Each call replaces the last; an empty list
withdraws it. You aren't told whether anyone reads it. What is wrong with a snapshot is in the plugin's log
(`stillwater-core msg plugin pkg log <id>`; an app part's is on its stderr). An app part's snapshot stays after the app
ends, until the session does or the package is turned off. Don't publish anything private: every reader gets it.

`weather`, all values as text:

| Field | Value |
|---|---|
| `condition` (required) | `clear`, `partly-cloudy`, `cloudy`, `fog`, `drizzle`, `rain`, `sleet`, `snow`, `thunderstorm`, `wind`, `unknown` |
| `temperature` (required) | degrees Celsius, `-100` to `70`; the reader converts |
| `feels-like`, `high`, `low` | degrees Celsius |
| `humidity`, `precipitation` | percent, `0` to `100` |
| `night` | `true` or `false` |
| `place` | up to 64 bytes |
| `observed` | seconds since the epoch |

Other kinds (`[a-z0-9-]`, 32 at most, not `system` or `media`) are passed on unchecked: agree on the fields with whoever
reads them. Reading takes the `feeds.read` permission, which a package with any way out can't have.

### System popouts

For a bar style that draws its own content, not for apps (how to make one: `skills/stillwater-bar/SKILL.md`): it may draw its popouts and menus too
(`"sealed": {"popouts": {"control": {"width": 380, "height": 560}, "calendar": {}, "media": {}, "launcher": {},
"notifications": {}, "menu": {"width": 320, "height": 520, "header": 84, "strip": 66, "row": 40}}}`; a menu is as high as
its `header`, a `strip` if it has `window` items, a `row` for each other item and 9 for a separator: leave no space between rows).
Any other popout can be made as high as what is in it: `bar-layout.fit-popout(popout, width, height)` from its paint, 160 by 120 px to
the manifest's size (a width of 0 leaves it). Reading is
`system.read(part)`; all values are text, switches `true` or `false`, and a field with nothing to say may be missing.

| Part | Permission | Items (id) and fields |
|---|---|---|
| `sound` | `system.read` | `output`, `input`: `name`, `kind`, `volume`, `muted`, `bluetooth` |
| `outputs`, `inputs` | `system.read` | `name`, `kind`, `default` |
| `streams` | `system.read` | `app`, `title`, `volume`, `muted`, `silent` |
| `network` | `system.read` | `wifi`: `on`, `connected`, `connecting`, `name`, `strength`, `failed`, `reason`, `internet`; `wired`: `name`, `primary`, `tethered`, `internet` |
| `networks` | `system.read` | `name`, `strength`, `secure`, `known`, `active` |
| `bluetooth` | `system.read` | `adapter`: `on`, `connected` (how many) |
| `devices` | `system.read` | `name`, `icon`, `connected`, `state`, `error`, `battery` |
| `battery` | `system.read` | `present`, `mode`, `percent`, `charging`, `plugged`, `full`, `held`, `watts`, `to-empty`, `to-full` (seconds) |
| `brightness` | `system.read` | `screen`, `keyboard`: `name`, `percent` |
| `tailscale` | `system.read` | `on`, `state`, `tailnet`, `online` |
| `players` | `media.read` | `title`, `artist`, `album`, `app`, `playing`, `active`, `can-toggle`, `can-next`, `can-previous`, `can-seek`, `length`, `position` (seconds, when read), `rate`, `cover` (changes when the cover does) |
| `up-next` | `media.read` | `player`, `title`, `artist` |
| `timers` | `system.read` | the settings timers running (people start them from the command palette): `name`, `icon` (a glyph), `value` (what it holds), `restore` (what comes back after), `start`, `end` (Unix seconds), `repeats` (part of a schedule) |
| `events` | `calendar.read` | `title`, `calendar`, `color`, `first-day`, `last-day` (`YYYY-MM-DD`), `from`, `to` (as the person writes the time), `all-day` |
| `apps` | `apps.read` | by name: `name`, `generic`, `comment`, `icon` (for `canvas.icon`; empty: it has none), `running`, `launches`, `slot` (0-8, one of the nine shown first), `slot-kind` (`pinned`, `auto`, `new`) |
| `menu` | `apps.control` | first `about`: `name`, `subtitle`, `icon`, `not-responding`; then the items in order: `kind` (`window`, `action`, `toggle`, `separator`), `label`, `glyph`, `enabled`, `on`, `shortcut`, `submenu`, `parent` (the submenu it is in), `confirm` (it loses work: the host asks first, on a card of its own) |
| `app-menu` | `menus.control` | the menu open under one of the titles of `bar-layout.menus`, empty when none is: first `about`: `name`, `reading` (more may come); then the items: `kind` (`action`, `toggle`, `separator`), `label`, `enabled`, `on`, `shortcut`, `submenu`, `parent` |
| `notifications` | `notifications.read` | `settings`: `do-not-disturb`; then newest first: `app`, `title`, `body`, `icon`, `time`, `day`, `unread`, `urgency` (`low`, `normal`, `critical`), `opens` (a click does something), `action-0`..., `image` (changes with the picture: `system.cover("note:<id>")`) |

`system.act(action, target, value)`, with `system.control` (`apps.control` for apps and menus) and the part's own permission, answers a press, drag, scroll or
key in your popout and nothing else. A target is an item's id; "" where there is only one.

| Action | Target, value |
|---|---|
| `volume`, `mic-volume`, `brightness`, `keyboard-light` | value: percent |
| `mute`, `mic-mute`, `wifi`, `bluetooth`, `tailscale` | value: 1 on, 0 off |
| `output`, `input` | a device |
| `stream-volume`, `stream-mute` | a stream; percent, or 1 and 0 |
| `wifi-connect`, `wifi-disconnect` | a network (one that needs a password opens Settings) |
| `device-connect`, `device-disconnect` | a device |
| `power-mode` | `power-saver`, `balanced`, `performance` |
| `play-pause`, `next`, `previous`, `show-player` | a player |
| `seek` | a player; value: seconds |
| `play-item` | an `up-next` item |
| `launch` | an app; value: 1 on a new workspace. The launcher closes |
| `menu-for` | an app: `menu` is about it from the next `system:menu` on |
| `menu` | an item of `menu`; a `toggle` leaves the menu open |
| `menu-open` | an item with `submenu`, about to be shown |
| `note-open`, `note-dismiss` | a notification |
| `note-action` | a notification; value: the action's number |
| `notes-clear`, `do-not-disturb` | value: 1 on, 0 off (the second) |
| `settings` | `sound`, `wifi`, `bluetooth`, `battery`, `display`, `time`, `calendars` |
| `timer-cancel` | a timer of `timers`: it ends now and its setting goes back |
| `app-menu`, `app-menu-open`, `app-menu-leave` | an item of `app-menu` (needs `menus.control`): pick it, or its submenu is gone into, or left |
| `power-menu` | opens the system's power menu (log out, restart, shut down: it asks, never you). Your popout closes |

### Lock screens

They are no plugins: a lock screen is a theme, one JSON file with no code (`docs/lock-themes.md`). Put yours in
`~/.local/share/stillwater/lock-themes/` and pick it in Settings > Lock screen > Look.

### egui

A plugin may bring its own UI library: whatever puts out triangles can be drawn with `canvas.draw-mesh`. For egui the SDK has the
adapter, `rust/stillwater-egui`; `examples/egui-popout` is a whole plugin with it (`./build.sh` there). In yours:

```toml
stillwater-egui = { path = "../../rust/stillwater-egui" }   # where you unpacked the SDK
```

```rust
stillwater_egui::bridge!(crate::stillwater::plugin);   // after wit_bindgen::generate!
```

That makes `EguiSurface` (`paint`, `pointer`, `key`) for a surface; call `egui_timer(id)` from `plugin.timer`. A still picture asks for
no frames. Not there: the clipboard and input methods.

### Windows on their way into your bar

A confined bar style that draws its own content may show the focused app's menu titles: `menus.read` and `bar-layout.menus` (place and draw
them as slots, `more` only when some don't fit). It gets the names only; the system draws the menus and runs them.
With `menus.control` too and `"popouts": {"app-menu": {"width": 460, "height": 860}}` it draws them itself: the popout `bar:app-menu:<title>`, `system.read("app-menu")`.
`"glide": 240` there moves the card from one title to the next in that many ms. A person may have windows shrink straight to their icon in place of a bar's `windowMotion`.

With `media.read` it may show the song that plays: a status slot `media` (a click opens the media popout), and with
`"sealed": {"mediaButtons": true}` also `media-previous`, `media-play` and `media-next`, whose clicks the system runs. Name, artist and state come from
`system.read("players")`, the picture from `system.cover`, changes as `setting-changed("system:players")`.

A confined bar style that draws its own content may also draw windows minimizing into it and coming back: `windows.animate` and
`"sealed": {"windowMotion": {"minimize": 460, "restore": 440}}` (ms, 120-900). In `bar.paint`, ask `window_motion::flying(bar)`
first: while it answers, you paint that window's flight, not the bar. Draw its picture with `draw-window` (a mesh, as
`draw-mesh`), at rest exactly at `window-rect`, and ease `progress` yourself. You can bend, tint and fade the picture, not read
it. Keep a frame under 12 ms: a slower bar gets the system's own animation.

`draw-glass` gives the shape its glass, rim and shadow: hand over its outline as points, each paint; you never see what is
behind it. `"popoutMotion": {"open": 400, "close": 340}` sends your popouts, launcher and menus the same way: `flying` answers
with an empty `app-id` then, and `draw-window` draws the card. The system's clipboard card and app windows opened from a bar
button (`barWidgets[]` with `opens`, such as the scratchpad) come out of the bar the same way.

### Running in the background

An app part can run with no window: to fetch the weather and publish it, say. Ask for the `background` permission and say
how:

```json
"permissions": ["net", "background"],
"background": { "run": "interval", "everyMinutes": 30 }
```

- `"interval"`: the app is started every `everyMinutes` (5 to 1440). `activate` gets the args `["--background",
  "interval"]`. Do the work, then call `app-host.quit`; after 2 minutes it is ended anyway.
- `"always"`: started with the session and kept running (args `["--background", "always"]`); use `host.timer-start` for what
  repeats. After a crash it is started again, a little later each time. Quitting ends it until the next session.
- There is one process: when the person opens the app meanwhile, `activate` comes again without `--background`, and closing
  the window leaves the background run going.
- From the background nothing can be shown: `open-window`, `open-url`, `launch`, pickers and the clipboard are refused while
  no window is open. A notification works, with `notify`.
- Publish only when there is something new, and keep to a slow interval: it runs on people's batteries.

Try it: `stillwater-app --service <package id>` in a terminal (the package enabled). Sample: `examples/weathervane`.

## 10. What an app can't do

There is no import for any of these, so a WebAssembly component can't do them at all: read files
outside its storage, picked folders and opened files; reach hosts or servers that aren't listed or given by the person; accept connections;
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
| `examples/bar-starter` | the template for a bar: its own drawing, two popouts, a widget, windows folding into it (`skills/stillwater-bar/SKILL.md` walks through it) |
| `examples/tidebar` | a whole bar: launcher, menus, notifications, media, a feed, its own animations |
| `examples/mqtt` | an MQTT client: `sockets`, an address the person gives, TLS, connecting again; `rust/stillwater-sockets` |
| `examples/ime-starter` | a `.swlang` WASM input method (`world ime`, `ime.wasm`) translating romaji syllables from `assets/syllables.tsv` |
| `examples/lang-starter` | a data-only `.swlang` language pack with a JSON plural-map UI catalog, AZERTY XKB layout, and UTF-8 autocorrect dictionary |
| `rust/stillwater-corrector` | the system's spell check and autocorrect as a library, for a pack that brings all of it: word counts, fixes, keyboard, rules and hunspell dictionaries |
| `examples/spatial-starter` | a sound engine (`world spatial`, `spatial.wasm`): makes what an app plays come from where its window is |
| `examples/spatial` | the built-in sound engine: measured ears, a room, height by EQ, a settings page of its own |
| `examples/corrector-starter` | a `.swlang` pack that corrects by its own code (`world corrector`, `corrector.wasm`): German compounds, and das or dass by the sentence |

A language pack that needs a file it can't ship (a dictionary under another licence) lists it under `downloads` in its manifest;
the person fetches it in Settings, and `corrector.wasm` or `ime.wasm` reads it with `ime-assets`:

```json
"downloads": [{
  "id": "dictionary", "title": "German spelling dictionary",
  "description": "Knows rarer words. Until it is here, the pack goes by its own list.",
  "source": "https://www.j3e.de/ispell/igerman98/",
  "license": { "name": "GPL 2 or 3", "url": "https://..." },
  "files": [{ "url": "https://.../de_DE_frami.dic", "sha256": "<64 hex digits>", "size": 4356903, "as": "words.dic" }]
}]
```

Its path is `downloads/dictionary/words.dic`, an error until it is there: work without it. The file is stored exactly as the server
sends it and only if its SHA-256 and size are those listed, so pin `url` to a version.

Each builds with its own `./build.sh` inside the SDK.
