# Plugins (third-party feature packages)

Status: phases 1 to 4 are done; phase 5 (Settings) is done except drawn pages.
- The ABI is in `sdk/wit/`. It parses with `wasm-tools` 1.264.
- The runtime is in `crates/plugin-runtime`: `libstillwater_wasm.so` with the C API in
  `include/stillwater/swr.h`. Its end-to-end test passes (`tests/run.sh`).

For app authors outside this repository, the guide is `sdk/docs/apps.md` (shipped in the app SDK:
`make -C sdk app-sdk`, and installed with the WM in `$PREFIX/share/stillwater-sdk`). This file is the
design and the host side. A user-visible change to apps (a manifest key, a WIT function, a rule) goes
in both.

## What a plugin is

A plugin is a **feature package written by someone else**: it adds to the system, it never
replaces it. One package can contribute any of:

| Contribution | Runs in | Native `.so` loader |
|---|---|---|
| Bar widget (a bar button + its popout) | interface layer | none (removed) |
| Bar style (a whole bar) | interface layer | none (removed) |
| Desktop widget | interface layer | none (removed) |
| Commands + default key bindings | interface layer | none |
| Window rules | interface layer | none (internal `WindowRule`) |
| Window-management logic (react to windows, move/focus/float them) | interface layer | none |
| Settings page (declared or drawn) | Settings | `stillwater_settings_plugin_create` |
| App (its own windows, e.g. a scratchpad opened from the bar) | its own process (`stillwater-app`) | none |
| Files provider | files-neo | `stillwater_files_plugin_create` (later phase) |

What a plugin is **not**: it is not the interface layer (`plugin.h`, `myshell-interface.so`). That
stays first-party, native, and internal. Plugins sit on top of it and see only the plugin ABI.

## Decisions

- **Plugins are WebAssembly components run by wasmtime.** One `.wasm` runs on any CPU, needs no
  matching compiler or libstdc++, can't crash or hang the compositor (traps and deadlines), and can
  reach only what the host links into it.
- **The ABI is WIT** (the component model's interface language), package `stillwater:plugin@1.x`.
  Authors get generated bindings for C, C++, Rust, Zig, Go (TinyGo) and others.
- **Additive only.** Within 1.x, interfaces and functions are only ever added. A plugin built against
  1.0 runs on every 1.x host. A breaking change is 2.0, and the host keeps loading 1.x next to it.
- **Plugins never touch Skia.** They draw through `stillwater:plugin/draw` (shapes, text, icons, images,
  glass, shadows) and `controls` (native buttons, toggles, sliders, fields). The host renders it with the
  kit, so plugins look native and follow the theme. An author with their own rasterizer can
  instead hand over RGBA pixels (`image-from-rgba`).
- **A whole bar can be a plugin** (`bar-style`). The host caches each paint as a picture and calls the
  plugin again only when its state changes, it asks to repaint, or it is animating.
- **The compositor loads no plugin `.so`.** The native bar widget, bar style and desktop widget loaders are gone:
  a file in the person's home became code in the compositor's process, past every capture and consent check.
  Files loads none either. Settings loads its own extra pages (Cooling, Power), from beside its executable and the
  root-owned `lib/stillwater/settings-plugins` folders; nothing from the home folder.
- **No environment variable adds a load path in an installed build.** `STILLWATER_WASM_LIB`, `STILLWATER_SYSTEM_PLUGINS`
  and `STILLWATER_SETTINGS_PLUGINS` are read only when configured with
  `-DMYSHELL_DEV_OVERRIDES=ON` (`cmake/DevOverrides.cmake`); install.sh always turns it off.

## What authors can expect

1. **One package per feature.** Install, enable, disable and remove it as one unit, with no session restart.
2. **Stable across releases** (see Additive only).
3. **Read the world:** windows (id, app id, title, workspace, output, state, geometry), workspaces,
   outputs, plus events: opened, closed, changed, focus, workspace switch.
4. **Basic window management:** activate, close, minimize, maximize, fullscreen, floating, move to a workspace,
   set a floating window's geometry, switch workspace, toggle the overview.
5. **Window rules:** match on app id or title (glob), then set workspace, output, floating, size or
   maximized. Declared in the manifest or added from code.
6. **Commands and key bindings:** named actions that appear in the command palette and `msg`, with
   suggested default keys that the user can rebind in Settings.
7. **UI:** bar widgets, bars, desktop widgets and settings pages, all following the system theme.
8. **Settings with no UI code:** keys declared in the manifest are rendered by Settings. The shell part
   is told when a value changes.
9. **Storage, timers, logging, notifications and OSD.**
10. **A fast development loop:** template, one-command build, hot reload on save, a headless run,
    and plain error messages.

## Deliberately not in the ABI

None of these can be reached from a plugin: raw `ms_host`, scene nodes, items and effects, the protocol
bridge, sockets, processes (spawn arbitrary commands, signal), screen or window capture, raw key
streams and input grabs, reading the clipboard, sessions, users, the lock PIN, autologin, power,
monitor configuration, quitting the compositor, and the file system outside the plugin's own
storage. Network access is not in 1.0 (see Files providers).

A plugin can't watch the screen, log keys, read other apps' content, or touch accounts or power.
Unlike a native `.so`, this is enforced: a WASM component can call nothing but its imports.

## Package

```
~/.local/share/stillwater/plugins/<id>/       (system-wide: /usr/share/stillwater/plugins/<id>/)
  manifest.json
  shell.wasm        optional: the interface layer's part (world `shell`)
  settings.wasm     optional: only for a drawn settings page (world `settings-ui`)
  assets/           icons (SVG), images
```

- `<id>` is reverse-DNS (`dev.example.focus-timer`). Everything a plugin contributes is namespaced by it:
  command `dev.example.focus-timer.start`, bar style `dev.example.focus-timer/slim`.
- The plugin's data lives apart from the package, so an update keeps it:
  `~/.local/share/stillwater/plugin-data/<id>/`. Its settings are in
  `~/.config/stillwater/plugins/<id>.json`, through the settings store.
- Which plugins are enabled is recorded in `~/.config/stillwater/plugins.json`, and every host reads it.
  **A newly installed plugin starts disabled**: Settings > Plugins shows what it asks for and turns it on.
- Distribution: a package image (below).

### Package images

To install one, open it in Files, or run `stillwater-app --install IMAGE [--move]`. That is the
system's installer: it reviews what the package asks for, then installs it, turns it on and makes its
storage (docs/storage.md, "Installing apps").

A whole package in one file that a person keeps in their home, for themselves alone, next to the
system-wide folders above (`libs/plugins/plugins/image.*`):

```
~/Applications/Player.swapp        an application package (it has an app part)
~/Plugins/Focus Timer.swplugin     any other package (shell, settings-ui parts)
```

- **The format:** a ZIP archive with every member **stored** (never compressed), the folder's files at
  its root. The central directory says where each file's bytes are, so the manifest is read in place
  and nothing is inflated. `stillwater-pkg pack` starts each file's bytes on a 4 KiB boundary (the
  zipalign extra field); `zip -0 -r` also makes a valid, unaligned one. `unzip -l` lists either.
- **Refused:** a compressed or encrypted member, a symlink, a name that leaves the package (absolute,
  `..`, backslashes), duplicate names, ZIP64, bytes running past the archive, more than 4096 files,
  more than 512 MiB. Each file's CRC-32 is checked when it is read. An `.swapp` must have an app part.
- **How hosts read it:** every host reads a package by path (its wasm, its assets), so an image is
  unpacked once into `~/.cache/stillwater/packages/<id>-<key>/`, the key from the image's device,
  inode, size and time: the interface layer, stillwater-app and Settings share it, and a replaced
  image gets a new view. Unpacking is `copy_file_range`: on btrfs or XFS, with the 4 KiB alignment,
  the blocks are shared with the image, not copied (checked: an 8 MiB asset is one shared extent).
  Views no image has any more go after a day.
- **Which one wins:** the person's own folders (`~/.local/share/stillwater/plugins/<id>`, for
  development), then their images, then the system's folders. Of two images of one id, the newer
  version.
- **It is the person's own:** it starts disabled like any of theirs, and Settings > Plugins asks for
  its permissions before it runs. Its apps join this session's app list only (`zmyshell_apps_v1`;
  no `.desktop` file is written, so GNOME and other desktops don't list them).
- **Live:** the interface layer looks at both folders each second: an image added and enabled loads,
  a replaced one reloads from its new view (stash kept), a removed one unloads. Settings refreshes
  its list the same way.
- **Installing** puts the file in its folder, nothing more:
  - Files: opening an image elsewhere asks to install it (it moves there); a newer version of an
    installed package, signed by the same publisher, updates it at once, an older one asks (who may
    replace what: "Signed packages" below). Opening an installed one starts its
    first app when it is on, else opens its page in Settings. Its menu: Install for me, Open,
    Uninstall… (to the trash).
  - `stillwater-pkg install X.swapp [--move]` (copies, or moves); an image of the same id in either
    folder is replaced. Or drop the file there by hand.
  - Settings > Plugins > Remove deletes the image (and its data, as for any package).
- **Updating is a higher `version`:** the id says which package an image is, and its manifest's
  `version` (compared part by part, `1.10.0` > `1.9.0`) says whether it is an update. Raise it for
  every build you hand out. An image of the installed version is the same package to Files: it says
  "“Name” 1.0.0 is installed already" (and starts the app) and replaces nothing, even when the wasm
  inside changed. A higher one signed by the same publisher replaces the installed image at once, with no question: the
  permissions granted, the folder grants, the Files entries turned off or on and the app's own
  storage are kept (they belong to the id). A lower one asks first ("The installed version is
  newer"). To put a rebuilt image of the same version in place while developing, use
  `stillwater-app --install X.swapp` ("Reinstall") or `stillwater-pkg install X.swapp`. A running app
  keeps the code it started with; the next start runs the new one.
- **Making one:** `stillwater-pkg pack <package folder> Name.swapp`; `stillwater-pkg info` shows what is
  in one (and whether it is aligned); `stillwater-pkg list` shows every package and where it comes
  from. `sdk/examples/app-frames/build.sh` makes `Frames.swapp`.

### Signed packages

A package's id only says what it calls itself. Its signature says that two packages come from the same
hands, so an update can be trusted with what the installed one was allowed (`libs/plugins/plugins/signature.*`).

- **Making a key:** `stillwater-pkg keygen`, once. It is an Ed25519 key in `~/.config/stillwater/signing.key`
  (0600). Keep a private copy: without it you can't update what you signed, and whoever has it can.
- **Signing:** `stillwater-pkg pack` signs whenever there is a key (`--unsigned`: not);
  `stillwater-pkg sign DIR` signs a package folder in place. `stillwater-pkg info` checks a signature.
- **What is signed:** the member `SIGNATURE` at the package's root has the public key, the signature,
  and every other file's name, size and SHA-256. A file changed, added, removed or renamed breaks it,
  and a package whose signature is broken neither installs nor runs. A hand-made ZIP of the same files
  is as good.
- **The first one is trusted on your word**, as with SSH: the installer says whether it is signed, you
  decide, and the id belongs to that key from then on (plugins.json `"publishers"`). There is no
  registry of publishers, so the key doesn't say who someone is.

| The installed one | The new image | What happens |
|---|---|---|
| signed | signed by the same key | replaces it (Files: at once, if newer) |
| signed | signed by another key, or not signed | refused, everywhere; put in the folder by hand, it doesn't run |
| not signed | any | the installer asks, with a warning: nothing says it is the same author's |
| came with the system | any | refused: the system's packages keep their names |

Turning a plugin off or trashing its image keeps the name its publisher's; Settings > Plugins >
Remove frees it, with its data. App storage has its own record, kept by root (docs/storage.md "Whose package a
space is"): an app's encrypted space opens only for code signed by the key that first opened it. The
person's own folders (`~/.local/share/stillwater/plugins/<id>`) run whoever signed them, for
development, but a signed app's storage stays shut to an unsigned one.

### Preinstalled packages

Android's split: what is part of the system and what merely comes with it.

- **System** (`$PREFIX/share/stillwater/plugins`): parts of the OS. Trusted: the real theme, the rich bar
  API, unsealed bars. Never replaced by an image (`image::claim` refuses the id), never removed.
- **Preinstalled** (`$PREFIX/share/stillwater/preinstalled`; `Package::preinstalled`): apps that come with
  the system, the scratchpad and Tidebar. Shipped root-owned, on by default when the manifest says
  `enabledByDefault` (`adoptDefaults`), never removed (only turned off), but they **run as a third party's**:
  theme blinded, a bar sealed (`!pkg.system` everywhere trust is decided).
- **Updates over a preinstalled one**: an image in ~/Plugins or ~/Applications of that id is used in its
  place only when it is signed by the key that signed the shipped folder and is newer (`addImages`; else it is
  ignored and the shipped one runs). The installer asks `claim()`, which says the same: another key, unsigned
  or not newer is refused; a shipped copy that isn't signed takes no updates at all. Settings shows
  "Preinstalled" / "Preinstalled, updated from vX" and, for an update, **Uninstall updates** (`pkg/unupdate/<id>`:
  every image of that id goes; grants, settings and data stay). Storage: a preinstalled app's space is its
  signer's (`checkedCode`), so its updates open the same one; unsigned, "system" as before.
- install.sh's `put_preinstalled` ships a folder, signed first with the project's key: `.secrets/signing.key`
  (gitignored; mode 600, or `stillwater-pkg` refuses it), or `STILLWATER_SIGNING_KEY=FILE` (also read by
  `stillwater-pkg pack|sign`). With no key it ships unsigned and says so. Updates must be signed by that key,
  and the app's storage is that key's.
- An installed folder with no manifest (left empty by an install that moved a package) is passed over, and
  install-tree.sh removes folders it empties. The interface layer rescans when any package folder appears or
  goes (`imagesStamp`), so a copy of an id that takes precedence replaces the running one at once.
- Order of discovery: the person's folder, `STILLWATER_SYSTEM_PLUGINS` / `STILLWATER_PREINSTALLED_PLUGINS`
  (dev builds), images, the installed system folders, the installed preinstalled folders.
- Tests: `plugin_package_test` (testPreinstalled), `scripts/probe/plugin_preinstalled.sh`.

### manifest.json

```json
{
  "id": "dev.example.focus-timer",
  "name": "Focus Timer",
  "version": "1.2.0",
  "sdk": "^1.0",
  "author": "Example Dev",
  "description": "Pomodoro sessions from the bar.",
  "parts": { "shell": "shell.wasm" },
  "permissions": ["wm.read", "wm.manage", "notify"],
  "events": ["windows", "focus", "workspace"],
  "contributes": {
    "barWidgets": [
      { "id": "timer", "title": "Focus timer", "icon": "assets/timer.svg",
        "popout": { "width": 360, "height": 440, "autoClose": false } }
    ],
    "desktopWidgets": [
      { "id": "today", "title": "Today's sessions", "cells": [3, 2], "minCells": [2, 2] }
    ],
    "barStyles": [
      { "id": "slim", "title": "Slim", "description": "A thin top line",
        "edge": "top", "frame": "island", "horizontalWorkspaces": true, "thickness": 24 }
    ],
    "commands": [
      { "id": "start", "title": "Start a focus session", "keys": "Super+Alt+F" }
    ],
    "windowRules": [
      { "match": { "appId": "org.gnome.Calculator" }, "floating": true, "size": [400, 600] }
    ],
    "settingsPages": [
      { "id": "main", "group": "accounts", "title": "Focus Timer", "icon": "assets/timer.svg",
        "from": "schema" }
    ]
  },
  "settings": [
    { "key": "minutes", "type": "integer", "default": 25, "min": 5, "max": 120,
      "title": "Session length", "unit": "min" },
    { "key": "sound", "type": "boolean", "default": true, "title": "Sound when done" },
    { "key": "mode", "type": "choice", "default": "work",
      "choices": [["work", "Work"], ["study", "Study"]], "title": "Mode" },
    { "key": "label", "type": "text", "default": "", "title": "Bar label" }
  ],
  "limits": { "memoryMiB": 64 }
}
```

An app with a palette group (the scratchpad, `packages/scratchpad/manifest.json`; a package can
also be only an app, with no shell.wasm):

```json
{
  "id": "dev.stillwater.scratchpad",
  "enabledByDefault": true,
  "parts": { "shell": "shell.wasm", "app": "app.wasm" },
  "contributes": {
    "apps": [
      { "id": "scratchpad", "title": "Scratchpad", "icon": "edit_note",
        "windows": [ { "id": "main", "kind": "popout", "layer": "pip", "place": "last",
                       "size": [400, 480], "minSize": [320, 260] } ] }
    ],
    "barWidgets": [ { "id": "scratchpad", "title": "Scratchpad", "icon": "edit_note", "opens": "scratchpad",
                      "slot": "shortcut" } ],
    "palette": { "group": "Scratchpad", "abbr": "scpd" }
  }
}
```

- `apps[].windows[].kind`: `"popout"` floats beside the bar button that opened it (it stays until
  closed and moves by its header), `"window"` is an ordinary window. `size`, `minSize`, `resizable`.
- `apps[].windows[].layer` (first window only): `"normal"` (default) or `"pip"`: the
  picture-in-picture layer (screen-fixed on every workspace, over the windows, folding away with the
  overview, moved by its header; no edge resize yet).
- `apps[].windows[].place` (first window only): `"opener"` (default: beside the button that started
  it, else centred) or `"last"`: where it was when it last closed or was dropped, kept per app in
  `$XDG_STATE_HOME/stillwater/app-places.conf` (`plugins::placesPath()`), for any widget-like app.
  A remembered box is clamped onto the screen; the opener is used when there is none.
- `contributes.palette` (needs `parts.shell`): the package's group in the command palette, its title
  and the abbreviation that scopes the palette to it. See "Command palette".
- `enabledByDefault` (system packages only, those under `/usr/local/share` or `/usr/share` or
  `$STILLWATER_SYSTEM_PLUGINS` in a developer build): enabled with its permissions granted the first time it is seen
  (`EnabledList::adoptDefaults`; plugins.json keeps a `seen` list, so disabling it sticks).
- `barWidgets[].opens`: the button starts the app, raises it, or (focused) asks it to close. It is
  drawn from the manifest (`icon`, `title`): no shell.wasm, no popout.
- `barWidgets[].slot`: `"status"` (default: drawn with the bar's status icons) or `"shortcut"` (an
  opener only): a shortcut, id `ext:<package>/<widget>`, with the manifest's icon and title. It is a
  tile in the control centre's Shortcuts (right-click pins it to the bar's quick row, as the built-in
  ones) while the plugin is enabled; disabled, its tile and its pinned icon go, the pin kept for
  when it comes back (`Host::shortcuts`, `Interface::shownBarActions`, `quickIcon`). The interface
  layer names no package: any shortcut grows its app out of its pinned button, else the control
  square (`extShortcutKeys_`, `extShortcutKey`). Old ids of built-ins that became plugins' shortcuts
  (the pin `scratchpad`) are one table, `svc::launcher::currentAction`.
- `barWidgets[].icon`: a Material Symbols name, or `assets/<path>` for a picture in the package (SVG,
  PNG, JPEG, WebP; a face's `asset:<path>` too). `plugins::iconFile` takes it only as a regular file
  inside the package's own `assets/`, symlinks resolved, at most 1 MiB, else `extension`; the bar,
  the control centre and Settings draw the checked path with `kit::glyph` (a name starting `/` is a
  picture, drawn in its own colours). Probe: `scripts/probe/plugin_shortcut_icon.sh`. Settings pins it too: Desktop > Bar
  shortcuts lists the shell's shortcuts and every enabled plugin's with a switch each, and the
  plugin's details page has the same switch on its shortcut (`svc::launcher::setBarAction`, the
  `[TopBar] quickPins` list both sides read; the built-in list is `svc::launcher::builtinShortcuts`).
  Probe: `scripts/probe/settings_bar_pins.sh`.
- `settingsPages[].from` is `"schema"` (Settings draws `settings`) or `"settings.wasm"` (the
  plugin draws it). `settingsPages[].group` is one of Settings' groups: `appearance`, `system`,
  `connections`, `input`, `accounts` (the default), `experiments`. Older names still work:
  `personalize` and `desktop` land in `appearance`; `display`, `power`, `media` and `automation`
  in `system`.
- `events` lists which `wm-events` the host calls. With none listed, the plugin is never woken for
  window changes.
- `permissions` (1.0): `wm.read`, `wm.manage`, `wm.rules`, `notify`, `launch`, `files` (with
  `folders`, "Access" below), `net`, `media`, `mounts` (files parts: "Files providers" below). Only the granted
  imports are linked to real functions. The rest return `not-allowed` (calls that return a `result`) or empty values (reads).
  Default keys for commands are only suggestions: a clash with a built-in or the user's own binding
  leaves the command unbound and says so in Settings.

## The ABI (`sdk/wit/`)

| File | Interfaces | Direction |
|---|---|---|
| `types.wit` | `types`: rect, point, size, color, value, severity | shared |
| `host.wit` | `host` (log, clock, timers, open-url), `storage` (key-value, quota) | import |
| `settings.wit` | `settings`: get/set this plugin's declared keys | import |
| `wm.wit` | `wm` (read, act, rules), `wm-events` | import, export |
| `notify.wit` | `notify` (notifications, OSD), `launch` (apps by desktop id) | import |
| `ui.wit` | `theme`, `draw`, `controls`, `surface`, `input-types` | import |
| `widgets.wit` | `bar-widget`, `desktop-widget`; `bar-widget-host` (refresh-face) | export; import |
| `bar.wit` | `bar-model`, `bar-style` | import (types), export |
| `settings-page.wit` | `settings-page` | export |
| `plugin.wit` | `plugin`: init with stash, stash, timer, setting-changed, run-command | export |
| `worlds.wit` | `shell`, `settings-ui` | the two targets |

Every world exports every contribution interface. The SDK provides default (empty) implementations,
so an author fills in only what the manifest declares, and the host only calls what the manifest
declares.

### Drawing model

- The host owns each surface (a popout, a desktop widget, the bar, a settings page). It calls
  `paint(canvas)` and records the calls into a picture, which it replays on every frame.
- The plugin calls `surface.invalidate()` when its state changes, and `surface.request-frame()` while
  animating. The host then calls `frame(now-ms)` and `paint` once per display frame until it stops asking.
- Controls are drawn immediately but interact through retained state. `controls.button(canvas, "go", rect, ...)`
  draws a native button. The host tracks hover, press and focus by id and calls the exported
  `control(id, value)` when it is used.
- Text is shaped and measured by the host (`measure-text`). `text(s, at, style)`: `at` is the top-left
  of the text's box (the first baseline is `at.y` + the font's ascent), and with a `max-width`, center
  and end align within [at.x, at.x + max-width]; without one, around / up to at.x. (The music app's
  `text()` in `packages/music/app/src/ui.rs` takes a baseline and an anchor instead.) Icons are kit
  glyph names, `app:<app-id>`, or an `assets/` SVG.
- `glass(rect, radii)` and `shadow(rect, radii, elevation)` use the compositor's own blur and shadows.
- **The theme is blinded** for every package that isn't the system's (`Owner::blinded()`, true unless
  `Package::system`): `theme.current-palette()` answers a fixed reference palette (Material's dark or
  light baseline, by `is-dark`; `draw::referencePalette`) and `window-radius` 18. On the paint canvas
  (the host's picture, which no plugin can read) a colour whose RGB is one of the reference ten is
  drawn as the person's colour with the plugin's alpha (`draw::unblind`, applied by `tone()` in every
  colour-taking call: rects, ovals, lines, paths, text, icon tints, pens and their gradient stops,
  drop shadows, clears). Rasters keep the reference colours, so a snapshot shows only what the
  plugin chose. Icons (`app:`, assets) are drawn only on the paint canvas, never into a raster.
  Still readable: `is-dark`, the UI font's metrics through `measure-text`, and which fonts are
  installed (a raster's text runs).
- `controls.nav-row(canvas, id, rect, title, icon, selected)`: a side pane's row, drawn as the
  frame's own pages are. It uses the theme's radius (the window radius, never more than a third of
  the height, never a pill). A selection fills from the click point and empties the same way
  (kit `centerFill`). A left click comes back as `control(id)`; a right click goes to `pointer`, for
  the row's menu. `frame.set-page(window, "")` shows none of the frame's pages selected, while the
  app shows something of its own (a playlist).
- `controls.tip(canvas, id, text, side)`: a tooltip on a control drawn earlier in the same paint,
  shown after half a second's hover on `side` (above, below, right, left; the other side when there
  is no room). Each `\n` starts a line: the first is the title, the rest dimmer, wrapped at 320 px.
  It goes through `draw_ex` (`SWR_DRAW_TIP`) to the kit's `Ui::tip`.
- `frame.set-cursor(window, shape)` (stillwater-app, framed or not): the pointer's shape over what
  the app draws, a CSS cursor name (`crosshair`, `move`, `grab`, `zoom-in`, `nwse-resize`...;
  cursor-shape-v1). Kept until changed: set it from `pointer` as the pointer moves. The host's
  controls keep their hand and the window's edges their resize arrows.

### Bar styles

A plugin bar is a `bar-style.bar` resource. What follows is the full contract, for system packages;
a third party's bar is sealed ("Sealed bars" below). The host wraps it in a `ui::BarView` adapter
(`WasmBarView`), so the rest of the interface layer treats it like a built-in style: same
`SET_BAR_STYLE`, same popout frames (the host draws them from the manifest's `frame`), same target keys
(`start`, `clock`, `status:<key>`, `media`, `quick:<n>`, `cell:<window>`) for `hovered` and
`target-rect`. The input is `bar-state`, a stable subset of `BarModel`, sent only when it changes.

As built (phase 4, `plugin/stillwater/ext/ext_bar.{hpp,cpp}`):
- **Registry.** Each manifest `barStyles` entry becomes a registry entry with the id
  `ext-<package id with dots as dashes>-<style id>` (`ext-dev-stillwater-hello-hello-bar`). It is listed by
  `msg plugin barstyle list`, chosen with `msg plugin barstyle <id>` or `SET_BAR_STYLE`, and kept in
  shell_layout.conf as `style=<id>`. Settings' JSON marks it `"plugin":true`.
- **Fields.** The manifest gives `edge` (top, bottom, left, right), `frame` (island, fused),
  `thickness` (16–160 logical px), `horizontalWorkspaces`, and `mirrorable`. With `mirrorable`, a side
  style follows Settings' bar edge.
- **Placement.** The bar is a strip of `thickness` along its edge. It reserves that much of the tiled area.
- **Popouts.** Under a top bar they open below it, with a gap when the frame is island. On the other
  edges they drop out of the bar's inner edge (fused), or become cards beside it (a side style with an
  island frame). In both cases they are aimed at the plugin's `target-rect` for start, clock, status
  or media.
- **Input.**
  - `bar-state` comes from `BarModel`: the workspaces' windows with their titles, minimized windows,
    pins (`app:<id>`), status icons, what's playing, the clock (`%H:%M`), the overview, fullscreen,
    and the open popout. It is compared with the last state sent, and sent only when it differs.
  - The pointer arrives as enter, motion, leave, press, release and scroll. `hovered` is asked after
    each move. The host runs the hovered target's click as it does for a built-in bar.
- **Drawing.** Each paint is recorded to a picture, and the canvas replays it. The plugin is painted
  again only when:
  - it invalidates;
  - it asks for frames (`frame` runs first);
  - the state, the size or the theme changes;
  - a kit control's hover moves.

  The glass (material) follows the built-ins' rule, without a repaint.
- **Reload.** The interface layer stashes a plugin bar before the plugins unload: `wasm <canvas>
  <the bar's stash, hex>`. The next version adopts the canvas and passes the stash to the bar's
  constructor. Plugins now start before the bar is built.
- **Fallback.** A trap, a disable or a plugin reload takes the style out of the registry. The bar is
  rebuilt as its family's built-in (top bar, bottom bar, side bar or islands), and the choice is kept.
  When the plugin runs again, its bar comes back. A style chosen while its plugin is away also stays
  the choice.

### Sealed bars

A third party's bar can't learn whose desktop it is on. Every bar style from a package that isn't
the system's is **sealed**; a system package's is when its manifest says `"sealed"`.

- **What the plugin does:** paints the bar's look (a band, shapes, decorations) in `paint`, from the
  blinded palette. Its `bar-state` carries the size, scale, `edge` (bottom), `overview`, `fullscreen`
  and the **system's telemetry**, which isn't secret: `status` holds the system's items only (`audio`,
  `wifi`, `bluetooth`, `battery`, `tailscale`, `privacy`, `health`), each with the host's glyph name as
  `icon` and its values as `label`, words of `name=value` (`battery`: `level=0-6 plugged= charging=
  profile=` (the glyph's steps, never the percent); `audio`: `volume= muted= output= bluetooth=`; `wifi`: `link=wired|wifi|none|off strength=
  connecting= internet=yes|none|portal`; `bluetooth`: `powered= connected=`; `tailscale`: `running=`;
  `privacy`: `on=1` (not which device); `health`: `failed=`; `ui::BarStatus::telemetry`, filled in
  topbar_glue.cpp). Never tray items (they name the person's apps), plugins' buttons, groups, windows,
  pins, shortcuts, media, the clock or what is open. It gets no pointer events; `hovered` and
  `target-rect` are never asked.
- **What the host does** (`WasmBarView`, `sealed_`; `layoutSealed`, `recordSealed`): lays out and draws,
  over the plugin's picture and in the person's theme, left to right: start | the apps (every pin in
  its place, as its windows when running, then the other windows, minimized ones dimmed) | status
  icons, shortcuts (the scratchpad's among them), the clock | notifications (`sc:notifications`). Its
  targets are the host's usual keys (`start`, `win:`, `min:`, `pin:`, `status:`, `sc:`, `clock`), so
  clicks, menus, popouts, the minimize tiles and a shortcut's open-from-its-button all work as on a
  built-in bar. Apps that don't fit are left off (the start panel has them).
- **Where:** a bottom bar, 43–64 px (`kSealedMin/Max`; the built-in bottom bar is 42 at most); a
  manifest's other edge is ignored, with a line in the plugin's log.
- **Hints** (`barStyles[].sealed`, all optional): `iconSize` 16–48, `spacing` 0–16, `radius` 0–32 (a
  cell's hover and open fill), `padding` 0–32 (the bar's ends), `indicator` `dot` | `line` | `none`.
  They shape the host's layout; nothing goes back to the plugin.
- **Icon pack** (`sealed.statusIcons`): the host's glyph name → a picture in the package's `assets/`
  (`"wifi_2_bar": "assets/w2.svg"`, or `{"light": ..., "dark": ...}`; names `[a-z0-9_]`, 256 at most;
  `iconFile`'s rules: inside assets/, no links out, 1 MiB). The host draws the picture in its own cell
  (`packIcon` in ext_bar.cpp) for the **status icons and the notifications bell only**: shortcuts, the
  start button and the apps keep the host's icons. A name the pack lacks, or a picture that can't be
  read, is the host's glyph. Tidebar maps the bell and the Wi-Fi strengths.
- **Settings** (Desktop > "Bar styles from plugins", `desktopPluginBars` in tools/settings/pages/desktop.cpp):
  a card under Layout listing every plugin's style, turned-off plugins' too (Turn on: the Plugins
  page's consent). Use / In use; the one in use has a Height slider (its min-max: 43-64 sealed) and
  Back to built-in. While one is in use the Layout card above is dimmed and its clicks ignored. A
  row opens the plugin's page. The height is `SET_BAR_STYLE_HEIGHT <px>` (`msg plugin barstyle height
  <px>`), saved as `height=` beside `style=` in shell_layout.conf, reset when another style is chosen;
  GET_BAR_STYLES also answers `EVENT:BAR_STYLE_HEIGHT`, and its JSON gives a plugin style's
  `sealed`, `thickness`, `min`, `max`, `package`, `packageName`. Probe: `scripts/probe/settings_plugin_bars.sh`.
- Sample: `sdk/examples/sealed-bar` (Tidebar, `dev.example.tidebar`); its `spy` command reports what
  it can learn. Probe: `scripts/probe/plugin_sealed_bar.sh`.

#### Laid-out bars

A sealed bar may lay out the host's content itself (`"sealed": {"layout": true}`; WIT `bar-layout` in
sdk/wit/bar.wit, an import, so components built before it still load). It keeps the edge it asks for (a
side bar too), 43-64 px thick.

- **What it gets** (`slots(bar)`): one slot per thing the host would draw: `start`, each `app`, each
  `status`, each `shortcut`, the `clock`, `notifications`; in that order. A slot is a handle (stable while
  it lasts; a window keeps its handle when minimized; unrelated to any id outside this bar), its kind, an
  app's workspace `group` (0, 1, ... in the strip's order; minimized and not-running pins: the last) and
  flags `pinned`, `running`, `focused`, `minimized`, a status slot's key. Never which app, window title,
  shortcut or tray item (`app-id` and `title` are ""), unless the bar is offline (below). Every app is
  listed, even those that don't fit (the plugin decides).
- **What it says** (`place(bar, flow, placements)`): a rect per handle (in the bar's logical px; kept on
  the bar), an icon size, an opacity, and whether it scrolls. A slot not placed isn't shown. `flow`: the
  axis (horizontal or vertical) and, with `scroll`, the area the scrolling slots are clipped to; the wheel
  over that area moves them along the axis (the host keeps the offset, `scroll-offset(bar)`, and sends an
  `update` so the plugin can follow it in its own drawing). Before the first `place` the host's own
  bottom layout stands.
- **When**: `update` comes whenever the slots change (the bar-state's flattened diff includes them), and
  then the plugin calls `slots` and `place`. It may `place` again at any time (an animation, the pointer).
- **The pointer**: a laid-out bar whose package doesn't ask for the network is told enter, motion and
  leave over the bar (for hover effects, magnification); never the buttons or the wheel. One that asks for
  the network isn't told.
- **The host** still draws each slot's content (app icons, status glyphs or the style's icon pack, the
  clock), its hover and open fills (`radius` hint), and runs clicks, menus, popouts (anchored at the placed
  rect) and the minimize tiles. Hit-testing is the last-placed slot on top.
- C side: `swr_host.bar_layout(ctx, surface, op, in, out)` (`SWR_BAR_LAYOUT_SLOTS/PLACE/SCROLL`, packed
  formats in swr.h), `cbBarLayout` in ext_host.cpp → `WasmBarView::layoutOp` (ext_bar.cpp; `applyPlacements`,
  `boxOf`, `sendTiles`).
- Sample: `sdk/examples/layout-bar` (Driftdock, `dev.example.driftdock`: a left dock, groups divided,
  icons swelling under the pointer, the apps scrolling; its `slots` command reports what it got). Probe:
  `scripts/probe/plugin_layout_bar.sh`.

#### Offline bars

A laid-out bar that can't send anything anywhere may see what it lays out. `plugins::offlineBar(pkg)`
(libs/plugins/plugins/package.cpp) decides, from the manifest only: not a system package; a shell part and no
other (no app, files, IME or settings part: each of those has exits of its own); a style with `"layout": true`;
no permission but `wm-read`. Such a package is an **offline bar** (`Instance::offline`; `msg plugin pkg list`
says "running (offline)"; Settings' details page says so):

- **It gets**: each app slot's `app-id` and its window's `title` (≤512 bytes; a pin with no window: ""), the real
  theme (not the reference palette: `Instance::blinded()`), and wm reads if it asks for `wm-read`. Still sealed:
  the host draws the content and runs every click.
- **It can't**: its permissions are masked to `wm-read` before the runtime is given them (`cfg.permissions`), so
  the runtime refuses network, files, mounts, media, launches, notifications and OSDs, window changes and rules;
  open-url (which needs no permission elsewhere) is refused by the interface layer (`cbOpenUrl`). What is left is
  its own storage, settings and log lines, which stay on the machine.
- **Its storage is no back channel**: a package with the `files` permission and a grant of the home folder would
  otherwise read `~/.local/share/stillwater/plugin-data/<offline bar>/` (and `~/.ssh`, `~/.config`). Granted folders
  refuse every path through a hidden name and don't list hidden names (`hiddenRel` in tools/app-host/folders.cpp;
  "hidden files and folders are not shared"), and a hidden folder can't be granted. The app's own storage (`app`) is
  not affected. So two packages of one publisher, an offline bar and a networked one, share nothing either: no
  publisher rule is needed.
- **Left**: timing. It can't make a request, but it chooses what to draw, and the person sees it; nothing else
  reads its pixels (a capture tool is listed by the person). A later widget tier (bar widgets in their own
  process, publishing snapshots to the bar, never asked by it) keeps this shape: data flows into the offline bar only.
- Test: `scripts/probe/plugin_layout_bar.sh` (Driftdock asks for nothing: its `slots` report shows `[app id|title]`,
  its `exits` command tries open-url, notify, launch and the overview: all refused), `scripts/probe/plugin_folders.sh`
  (hidden names).

#### Bar widgets in an offline bar

A bar widget (any package's, network and storage of its own included) may hand readings to offline bars, one
way. The widget's manifest entry says `"shareWithBars": true`; it calls `bar-widget-host.publish(widget, pairs)`
(sdk/wit/widgets.wit; at most 32 pairs, keys 1-32 bytes, values up to 256; each call replaces the last). Without
the flag the host drops it (logged once). Settings' details page says the package shares.

- **The bar** reads the snapshot in that widget's status slot (`slot.widget` = `<package>/<widget>`, `slot.data`),
  and gets an `update` when it changes. Only an offline bar: any other bar sees the slot's status key as `widget`,
  not which plugin's (no profile of what's installed) and no data.
- **Nothing goes back to the widget**: publish returns nothing; the widget isn't told whether a bar is in use, which,
  or when it reads. No bar can call a widget.
- **The size is the host's**: a placement only moves a widget's slot (centred in the rect given, the host's status
  cell for the bar's thickness, its icon 60% of that), so a bar can't signal to it through its size. The widget never
  learns its slot's position anyway: the host draws its face (`get-face`) and runs its clicks: a click opens the
  widget's popout, anchored at the slot.
- **Left**: a bar could place the widget's slot under the pointer so that a person's click opens its popout: a bit
  per click the person makes, at the person's pace, which they see.
- C side: `swr_host.bar_widget_publish` (packed as swr.h says), `cbBarWidgetPublish` (ext_host.cpp) into
  `Instance::published` → `BarButton::published` → `ui::BarStatus::published` (topbar_glue.cpp) → the sealed status
  cell (`Cell::widget`, `data`, `fixW`/`fixH` in ext_bar.cpp; packed after the title in SLOTS).
- Sample: `sdk/examples/bar-feed` (Tidegauge, `dev.example.tidegauge`: the network permission, a reading a second;
  `status` reports what it published and its popouts). Test: `scripts/probe/plugin_bar_widgets.sh` (with Driftdock:
  the snapshot moving on, the host's size, the click to the popout, the flag off, a non-offline bar).

#### Frames: the launcher and widget outlines

A sealed bar style may also paint the look of the launcher and of widgets' outlines: `"sealed": {"frames":
["launcher", "popout", "card"]}`. The host keeps drawing everything inside them (the launcher's apps, search and
tabs; a widget's content; the card chrome), so a frame learns nothing a bar doesn't.

- **How**: the bar's own `paint` export paints them too. During a paint, `bar-layout.painting(bar)` says what for
  (`bar`, `launcher`, `popout`, `card`); `canvas.extent` is that frame's size, `surface.extent` stays the bar's.
  Components that never ask paint only the bar (and a style that lists no frames is never asked).
- **When**: only together with the bar's own picture (each time the host re-records it: an `update`, an
  `invalidate`), never when a launcher or widget opens; so the style can't time anyone's use of them.
- **Sizes**: the launcher at its own size (400 x 444, `ui::kLauncherFrameW/H`); popouts and cards once at a
  canonical 240 x 240, rasterized at 2x and drawn nine-sliced (64 px corners kept), so a frame's size says nothing
  about which widget opened.
- **Where**: `ui/frame_style.*` (libs/ui): `setFramePainter`, `drawStyledFrame`. The style in force (a sealed
  `WasmBarView` that lists frames) is the painter (`recordFrames`, `drawFrame` in ext_bar.cpp); `StartPanel::draw`
  draws it instead of its own body, plugins' popouts (`ext_popout.cpp`) instead of their card fill, the desktop's
  cards (`desktop.cpp`, not while being moved) instead of their fill and outline.
- Sample: Driftdock lists all three (its lane and rim; `frames` reports how often each was painted). Test:
  `scripts/probe/plugin_bar_widgets.sh` (the counts move only with the bar's repaints, all three alike; screenshots of
  the launcher and the Tidegauge popout in Driftdock's frames). Not probed: a desktop card's frame.

Installing one: the system installer (`stillwater-app --install`, what Files runs on a .swplugin or .swapp) lists
each bar style in its review ("A bar style: <title>") and, for a package with no app, ends on **Use this bar**: it
sends `SET_BAR_STYLE ext-<pkg>-<style>` on myshell-wm.sock. The package isn't running yet at that moment, so the
interface layer keeps an unknown `ext-` style asked for that way for 30 s and puts it in force when the style joins
the registry (`pendingBarStyle_`, `barStylesFromPlugins`). Test: `scripts/probe/plugin_install_bar.sh`.

## The runtime

`crates/plugin-runtime` builds `libstillwater_wasm.so` (wasmtime 51; 14 MB stripped). Hosts include
`crates/plugin-runtime/include/stillwater/swr.h` and link `-lstillwater_wasm`. It is the one place
wasmtime lives.

- **Why a separate library:** wasmtime installs signal handlers and keeps a compiled-code engine. Inside
  the hot-reloaded interface `.so`, a reload would `dlclose` them while they are still in use. The
  library is linked `-z nodelete`, so it stays mapped across interface-layer reloads and the engine
  survives. Neither the core nor the interface layer installs signal handlers of its own.
- **Why Rust here:** wasmtime 51's C API does support components, but only through dynamically typed values:
  every call would be marshalled by hand from C++, and nothing would check it against the WIT.
  `bindgen!` generates typed bindings from `sdk/wit` at compile time instead, so a WIT change the runtime
  doesn't follow fails to compile. The crate is glue: `state.rs` turns each WIT import into a call
  to the host's C callback. All behaviour stays in C++, in the callbacks that the interface layer,
  Settings and files-neo implement.
- **The C API, in short:**
  - `swr_plugin_load(config, host callbacks, ctx)` loads a plugin and `swr_plugin_init` starts it.
  - The exports are `swr_plugin_*` (init, stash, timer, setting-changed, run-command) and
    `swr_wm_*` (events).
  - Objects are made with `swr_popout_new`, `swr_card_new`, `swr_bar_new` and `swr_page_new`.
    Any object takes `swr_obj_frame`, `paint`, `pointer`, `key`, `control` and `drop`, plus
    `swr_bar_*` and `swr_page_height` for their own kinds.
  - Every call returns `SWR_OK`, `SWR_ERR` (the plugin's own error), `SWR_TRAP` (it crashed or
    overran: now dead), `SWR_DEAD` or `SWR_BAD_ARG`.
  - Callbacks hand back strings and lists through `swr_out_*`, so no ownership crosses the line.
- **Enforced in the runtime, not in each host:**
  - Permissions: a call the plugin isn't granted never reaches its callback.
  - URL schemes: only http(s).
  - Desktop ids: file-name characters only.
  - Storage: keys are hex-encoded into file names under `<data_dir>/storage/` (0700),
    written atomically, with a quota.
  - Assets: only from the assets folder, links resolved.
  - A host whose `swr_host` is older (smaller `struct_size`) still loads; missing callbacks give
    neutral answers.
- **Limits:**
  - Deadlines use epoch interruption: any call over `deadline_ms` (default 250) traps, and one over
    `slow_ms` (default 8) is logged. The epoch thread ticks every 2 ms, and only while a call is in
    progress, so an idle session has no wake-ups.
  - Linear memory is capped by a store limiter (`memory_mib`, default 64): a shell part at most 256 MiB
    (the compositor's process), an app part what its manifest's `limits.memoryMiB` asks, at most 4096.
  - An app part's calls may run for `limits.callMs` (1000 to 10000; default 1000): it is its own
    process, so a long call stalls only its own windows. Shell parts keep their deadline. wasmtime's large
    per-instance reservations are address space only, not RAM.
  - Three traps disabling a plugin until its file changes is the host's policy (phase 3).
- **Compiled code is never read from anywhere your account can write** ("Compiled plugins" below). The last 16
  plugins compiled stay in the process's memory, so a hot reload costs about 1 ms.
- **A trap kills only that instance:** the host logs it, shows it in Settings > Plugins, and drops the plugin's
  contributions (an empty widget slot; a plugin bar falls back to the top bar).


### Compiled plugins

A compiled plugin (`.cwasm`) is native code: whoever can write one runs code in the process that loads it. A cache in
the home folder would let any program of yours into the compositor, or into stillwater-app past the storage daemon's
program check (docs/storage.md). Permissions can't help (those programs are the same account), nor can a signature made
by a key that account can read. An app's own storage is no place for one either: the app can write there.

- **Apps: the compile service** (`system/wasm-compiler`, root's setup: `system/install.sh wasm-compiler`). systemd starts
  one process per request on `/run/stillwater-wasm.sock`, as the account `stillwater-wasm`. It takes wasm, never compiled
  code, and writes `/var/cache/stillwater-wasm/<SHA-256 of the engine and the wasm>.cwasm`, so it doesn't matter who
  asks. The compiling is done by a child under a seccomp list; the parent works out the name, so wasm that took over the
  compiler could only spoil its own entry. Limits: 32 MiB of wasm, 60 s, 512 MiB for the folder.
- **Reading** (`swr_set_compiled_dir`, stillwater-app only): the folder and the file must belong to one account that
  isn't this one, writable by it alone. A missing, damaged or foreign entry means compiling in memory, as without the
  service.
- **When:** the interface layer runs `stillwater-app --precompile` at the start and when a plugin is enabled or updated.
  An app that found nothing compiled asks for the next time.
- **Shell parts** (bar, popouts, palette groups) don't use the folder: the compositor loads no native code from a
  cache. They compile in memory at the session's start, and on a background thread (`swr_precompile`) when a plugin is
  enabled or updated later. `pkg enable` over the IPC waits for it.

Measured on a Ryzen 7 4800H: compiling takes 17-28 ms for a shell part, 89 ms for Music, 295 ms for Image Edit; loading
them compiled ahead takes 1.8 ms (Music) and 3.4 ms (Image Edit). `system/wasm-compiler/test.sh` (no root: a user
namespace) checks the service, the ownership rules and the compiling child's confinement.

### Building and testing the runtime

```bash
cargo build --release -p stillwater-wasm      # not in default-members: the core's build is unchanged
cargo test --release -p stillwater-wasm --lib # URL and key checks, swr.h layout (sizes from gcc)
crates/plugin-runtime/tests/run.sh            # end to end: test plugin + C harness
```

`run.sh` needs `wasm-tools` and Rust's wasm32 std plus `wasm-ld` (Fedora:
`rust-std-static-wasm32-unknown-unknown lld`). The script's header says how to point it at unpacked
copies instead. The harness (`tests/harness.c`) checks:
- every export;
- every import kind;
- permissions;
- storage confinement and quota;
- asset confinement;
- a second load compiles nothing; compiled code in a folder this account owns is ignored;
- the deadline (an endless loop traps at about 270 ms);
- a crash;
- the memory cap (a 512 MiB allocation);
- a wrong-world load;
- an old, smaller host table.

### Hot reload

- Each host watches the package folders. A `.wasm` or `manifest.json` that changed and then held still
  for one poll is reloaded: `plugin.stash()`, a new instance, `plugin.init(stash)`, and its surfaces are recreated.
- An interface-layer reload stashes every plugin and reloads them the same way. What was compiled stays in the runtime library, so this is fast.
- `myshell-core msg plugin pkg list | enable <id> | disable <id> | reload <id> | info <id> | log <id> | rules | popout [close] | run <id>/<cmd> [args]`.

## Host side, per process

- **Interface layer** (`plugin/stillwater/ext/`, C++; built in phase 3). The runtime library is
  `dlopen`ed (`ext/swr_dl.cpp`, generated forwarders over `swr.h`: keep it in step when `swr.h` grows).
  It is looked up in this order: `$STILLWATER_WASM_LIB` (developer builds only, not when setuid), then the CMake cache variable
  `MYSHELL_WASM_LIB` (default `target/release/libstillwater_wasm.so`), then `libstillwater_wasm.so`.
  When it is missing, plugins are off and say why (`msg plugin pkg`). Without Skia, `ext_stub.cpp` loads nothing.
  - `libs/plugins/` (`sw::plugins`): the manifest reader, package discovery, the enabled list and the
    settings store. Test: `plugin_package_test`.
    - Packages live in `<data>/stillwater/plugins/<id>/`, then `/usr/local/share` and `/usr/share`.
    - The enabled list is `<config>/stillwater/plugins.json`, as `{"enabled": {"<id>": {"permissions": [...]}}}`.
      A plugin's effective permissions are what its manifest asks for ∩ what was granted.
    - Settings are `<config>/stillwater/plugins/<id>.json`. Data is `<data>/stillwater/plugin-data/<id>`.
  - `ext/ext_host.cpp`: loading; the callbacks that don't draw; wm-events; rules; commands; `msg plugin pkg`.
    - The enabled list and the settings files are polled once a second. An edit made elsewhere is a
      `setting-changed`; a change of grants reloads the plugin.
    - **No reentrancy:** a plugin is never called while one of its own calls is running. Work that would
      call back in (refresh-face, a popout's close) goes on a zero-delay timer.
  - `ext/ext_draw.cpp`: `theme`, `surface`, `draw`, images and `controls` on `kit::Ui`.
    - Desktop cards are `desktop::DesktopWidgetPlugin` adapters (`ext.<pkg>.<widget>`).
    - Hit ids are prefixed `x|<serial>|`.
    - `glass` is a tint (no live blur inside a picture).
  - `ext/ext_popout.cpp`: a bar widget's popout. It is a card out of its bar button, like the tray menu,
    one at a time.
    - It takes every key while it is open, ahead of the autocorrect bubble. Super chords, Print and the
      XF86 keys pass. Escape lets go of a text field, then closes the popout.
  - `glue/ext_glue.cpp`: `Interface::ExtEnv`, what the host asks of the interface layer, and its hooks:
    windows, keys, the palette's "Plugins" group, and the bar's `status:ext:<pkg>/<widget>` buttons
    (topbar_glue.cpp).
  - Rules apply at `MS_ADDED`: floating (the tiling leaves a floated window alone, `extKeepsFloating`),
    size (centred), workspace (in `placeNewWindow`), output (once mapped) and maximized.
  - Plugin command keys must be Super+Alt or Super+Ctrl, must be free (not in shortcuts.conf or a
    built-in), and are first come; they are tried after every built-in binding.
  - Limits so far:
    - `osd` only logs.
    - A bar face shows its icon and a glyph badge, not its label or a text badge.
    - Desktop cards get press, release and click (no hover, move or scroll).
    - Workspace ids are indices.
  - `ext/ext_bar.cpp`: bar styles (phase 4, the "Bar styles" section above).
  - Headless test: `scripts/probe/plugin_pkg.sh` builds a package (it needs `wasm32-wasip2`, or the
    `SWR_WASM_*` toolchain variables). `scripts/probe/plugin_ext.sh <interface .so>` then runs
    `sdk/examples/wasm-hello` through rules, commands, keys, the desktop card, the bar popout, a
    reload and disable. It leaves `/tmp/msc-plugin-ext/answers.txt` and PNGs.
    `scripts/probe/plugin_bar.sh <interface .so>` runs the example's "Hello bar":
    - choosing it, then a hover, then the start and clock popouts;
    - an interface reload;
    - a trap, with the built-in standing in;
    - a plugin reload, with the bar coming back.

    It leaves `/tmp/msc-plugin-bar/`.
- **Settings** (`tools/settings/pages/packages.cpp`, phase 5). Settings runs no plugin code: it writes
  `plugins.json` and `plugins/<id>.json`, which the interface layer watches (load / reload with the new
  grants / drop; `setting-changed`), and reads `plugin-status.json`, which the interface layer writes
  (at most once a second, from `Host::poll`: state, error, load time, the last 20 log lines, each
  command's keys or why it is unbound).
  - **Plugins page**, top section "Installed plugins": a row per package (name, version, author, state,
    problems) with its switch. Turning one on that asks for permissions first shows a consent card
    under its row ("Allow and turn on" / "Cancel"); nothing runs before that. A broken package shows
    its error and has no switch.
  - **Details** (a row's click, or `--page plugins/<id>`): header with the switch; Permissions, one
    switch each (taking one back restarts the plugin without it); What it adds (settings pages with
    Open, bar styles with Use (`SET_BAR_STYLE`), bar buttons, desktop widgets, commands with their
    keys, window rules); Storage (size, Clear data: two clicks); Activity (from the status file);
    Problems (manifest warnings); Remove (user packages only, two clicks: the package, its data and
    its settings).
  - **Schema pages**: each enabled plugin's `settingsPages` are registered as `pkg-<id, dots as
    dashes>-<page>` in the group they name (else Apps & accounts), searchable by their settings'
    titles. Controls: boolean → switch; choice → segmented (up to 4) or radio rows; integer/number with
    min and max → slider (stored on release), without → − / + steppers; text → a field (focus 11),
    stored as it is typed. Footer: "From <name>", Plugin details, Reset to defaults.
  - Pages come and go with the enabled list (polled every 2 s); `page_` is looked up again by id
    whenever the registry changes.
  - Not yet: pages with `from: "settings.wasm"` show their schema settings and a note; drawing them
    needs the `ext_draw` surface code moved into a library both hosts link. Any scrolled surface
    there must move by `kit::pixelOffset` (see "Scrolling" below).
  - Headless test: `scripts/probe/plugin_settings.sh <interface .so>` (consent, details, schema page,
    one change of each kind, the plugin's log, reset). It leaves `/tmp/msc-plugin-settings/`.
- **Scrolling** (every kit surface, the hosts' and plugins'): text snaps its baseline to device pixels
  and boxes don't, so a scroll offset between pixels makes text step against its cards. Translate
  scrolled content by `kit::pixelOffset(ui, scroll)` (libs/ui/ui/kit/paint.hpp) and let the scroll
  rest on a pixel. Settings' content, sidebar and notice tray do; files-neo did first.
- **files-neo:** files parts ("Files providers" below).

## Access: folders, network, playback (design)

An app's own storage is the folder id `"app"`: an encrypted image that opens when you sign in.
It is granted without asking, and no other app can reach it (docs/storage.md).

What an app (or a shell part) may reach beyond its own storage. The aim: personal apps (a music
player, a feed reader, a photo viewer) that do real work while staying sandboxed.

**Rules**

- **The host is the only broker.** The interface layer and `stillwater-app` own every resource: the
  files, the network, the audio device. A plugin never hands a right to another plugin. A plugin
  with broad access could otherwise pass all of it on, and nobody could say afterwards who can read
  what.
- **People grant, in UI the plugin can't draw.** A folder is granted by picking it in the host's own
  picker; hosts and playback are approved on the consent card when the plugin is turned on. Every
  grant is listed on the plugin's details page in Settings, with a way to take it back.
- **Scoped, never ambient.** A grant names one folder (and read or read-write), one list of hosts,
  one capability. There is no "home folder" or "any host" permission.
- **Providers add sources, not rights.** A files provider (later) adds a place to the picker
  ("Google Drive › Music"); an app that is granted a folder there gets the same folder handle as for
  a local one. The provider never learns which app asked; the app never sees the provider's sign-in.
- **Policy in C++.** Each new interface is a WIT interface whose calls the runtime
  (`crates/plugin-runtime`) only marshals to `swr_host` callbacks; the checks, the paths, the
  sockets and the decoding are the hosts' (`stillwater-app`, the interface layer).

**Folders** (interface `files`, permission `files`; built, apps only: `sdk/wit/files.wit`,
`tools/app-host/folders.{hpp,cpp}`, probe `scripts/probe/plugin_folders.sh`)

- As built: the runtime checks the permission and the sizes and hands each call to one C callback,
  `swr_host.files` (an `swr_files_op`, results through `swr_out_entry` / `swr_out_bytes`);
  `stillwater-app`'s `Folders` checks the grant on every call and opens beneath it with `openat2`.
  The folder id is the handle: no handles to leak or revoke. The picker is `FolderPicker`, a window
  of `stillwater-app`'s own (app id `myshell-dialog:stillwater-folder-picker`, so the core floats it),
  parented to the app's first window; Enter chooses the folder shown, Backspace goes up, Escape
  cancels. Not yet: `files.pick` (one file), the shell world, and a picker over an app on the PiP
  layer (it opens under it).

- The manifest asks for named folders with a purpose, never paths:
  `"folders": [{"id": "music", "title": "Your music library", "access": "read", "suggest": "MUSIC"}]`
  (`suggest`: an XDG user directory the picker opens on).
- The first `files.folder("music")` with no grant yet opens the host's picker (drawn by
  `stillwater-app`, outside the wasm). The pick is kept in plugins.json beside the permissions:
  `"folders": {"music": {"path": "/home/me/Music", "access": "read"}}`. Cancelled: `none`, and the
  app asks again only when told to (`files.request`).
- A folder is a resource: `list(path)`, `stat(path)`, `read(path, offset, len)`, and with read-write
  `write`, `rename`, `remove`, `make-dir`. Paths are relative to the folder; the host opens them with
  `openat2(RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS)`, so `..` and symlinks never leave it. Reads are
  capped per call; large files are read in pieces.
- A one-off `files.pick(kinds)` (open one file, say) returns a handle to that file alone, valid
  until the app exits and never stored: the portal's file chooser.
- Settings: the details page lists each folder with its path, Change and Remove. Removing it closes
  the app's handles at once.

**Network** (interface `http`, permission `net`; built, apps only: `sdk/wit/http.wit`,
`tools/app-host/net.{hpp,cpp}`, the rules in `libs/plugins` (`NetRule`, `netAllowed`, tested in
`plugin_package_test`), probe `scripts/probe/plugin_net.sh`)

- As built: `send(request) -> result<u32>`; the answer is announced through the existing
  `plugin.setting-changed("http:<id>", boolean(ok))` and collected once with `take(id)`, plus
  `allowed(url)` and `cancel(id)`. Not a new `plugin.http-done` export: a new export would break every
  package already built (the scratchpad). The runtime checks the permission and the sizes and calls
  `swr_host.http` (an `swr_http_op`); `stillwater-app`'s `Net` does the rest on one worker thread
  (libcurl multi). The hosts it may reach are those the manifest lists AND those approved when the
  plugin was turned on (plugins.json `"net": [...]`): a host an update adds waits until it is turned
  on again (the details page says so).
- Checked in C++: each URL and each redirect hop (followed by `Net`, not curl, up to 5) against the
  list; the port (the scheme's default unless the entry names one). Headers the transport owns (Host,
  Content-Length, Connection, Proxy-*...) refused; Authorization and Cookie dropped on a redirect to
  another host. No proxy, no cookie jar.
- Where a host may land, checked before each connection (`CURLOPT_OPENSOCKETFUNCTION`; a refused
  address gets no socket, not even a SYN; the table is `netAddressAllowed` in `libs/plugins`):

  | address | allowed for |
  |---|---|
  | public | any entry (a local name with a global IPv6 address included) |
  | local network: 10/8, 172.16/12, 192.168/16, 100.64/10 (Tailscale), fc00::/7 | a local entry (`nas.local`, `192.168.1.4`) or a `lan:` entry |
  | this computer (127/8, ::1, 0/8, ::) or link local (169.254/16, fe80::/10) | a local entry only (`localhost`) |

  `lan:music.example.com` is a public name that may resolve to the local network (split DNS, a
  self-hosted server, `lan:*.ts.net`); the consent card shows "(may be on your network)". Without it,
  an internet name can't be pointed at the router or the LAN. A plain-HTTP `lan:` entry must land on
  the local network, so it never sends in clear over the internet. Tests pin names with
  `STILLWATER_TEST_RESOLVE="name:port:address,..."` (curl's RESOLVE; probes only).
- Settings: the consent card lists every host on its own line; the details page has a Websites
  section, a row per host (this computer, local network, may be on your network, internet;
  unencrypted; approved or waiting for the plugin to be turned on again).
- Limits: 8 at a time, 4 MiB request body, 16 MiB answer, 30 s (at most 120 s), 32 untaken answers.
- Not yet: the shell world, a streaming body (large downloads straight into a granted folder).

- The manifest lists hosts: `"net": ["api.example.com", "*.cdn.example.com", "lan:music.example.com"]`;
  the consent card shows them. HTTPS only; plain HTTP only for hosts on the local network.
- `http.request(method, url, headers, body) -> request-id`; the answer comes to the exported
  `plugin.http-done(id, response)`, so the app's loop never blocks. The host runs it on a worker
  thread (libcurl), checks every redirect against the list, and caps size and time.
- Media streams don't go through the plugin: a URL on the list can be handed to playback directly.

**Playback** (interface `media`, permission `media`; built, `sdk/wit/media.wit`)

- One player per app process, no resource: the library calls `scan(folder, known)` (a worker walks the
  granted folder with `openat`/`O_NOFOLLOW`, skips hidden entries and non-audio names, reads tags with
  libavformat; `known` = path + mtime pairs, so a rescan reads only what changed; results by
  `scan-take`, removed paths included), `probe(src)`, `cover(src, size)` (embedded picture, else
  cover/folder/front/album.* beside it, scaled with Skia to JPEG; `cover-take`).
- The queue is the host's: `set-queue(items, start, play)`, `insert`, `remove`, `move-item`,
  `queue()`, `upcoming(n)` (shuffle order included). Transport: `play pause toggle stop next previous
  jump seek set-volume set-muted set-shuffle set-repeat`, `status()`.
- Events come through `plugin.setting-changed`: `media:status` (serial), `media:queue`,
  `media:scan` (id), `media:cover` (id). The app reads the new state with `status()` / `queue()`.
- The host (`tools/app-host/media.cpp`) plays with libmpv, audio only, the file opened beneath the
  grant and handed over as `fdclose://N`; mpv holds the current item and the next one (gapless).
  The samples never pass through the wasm. `STILLWATER_MEDIA_AO` picks mpv's ao (tests: `null`).
- MPRIS (`tools/app-host/mpris.cpp`, sd-bus): `org.mpris.MediaPlayer2.sw_<package id, dots as _>`,
  Identity = the app's name. Player (every method and property; Shuffle, LoopStatus, Volume, Rate
  1.0, artUrl as a file in `$XDG_RUNTIME_DIR/stillwater/art/`) and TrackList: the current track and
  up to 29 next, `GetTracksMetadata`, `GoTo`, `TrackListReplaced` (not editable from outside).
  The bar's media popout reads it and shows "Up next" (4 rows) under the full card; a click is GoTo.
- While it plays, `stillwater-app` stays after its last window closes; paused with no window it waits
  10 minutes (`STILLWATER_MEDIA_IDLE_S`) and ends. Opening the app again finds the same process and
  the same player. Turning the package off ends the process (any app, not only players).
  The name is held only while the queue has something in it (an app that only plays video shows no
  empty player).
- Video (`video.wit`, `tools/app-host/video.cpp`): the stream plays in the interface layer's own
  player through org.myshell.Player, and that player is the stream's MPRIS
  (`libs/services/services/player_bus.*`, on its bus thread: `org.mpris.MediaPlayer2.stillwater_video`,
  Identity/DesktopEntry from Open's `identity`/`appId`, Metadata from Open/SetInfo/SetNeighbours'
  current, Position moving on from the last snapshot, Seeked on any jump; controls come back as
  requests marked `mpris`, so they steer the stream whoever owns it; Stop tells the owner `Closed
  "user"`; Next/Previous only with SetNeighbours). The compositor thread hands over a snapshot
  (`videoMprisSync` in glue/video_glue.cpp). An owner that has its own MPRIS passes Open's
  `mprisName`, and the player publishes none. Test: `scripts/probe/video_mpris.sh`.
- Example and test: `packages/music` (below), `scripts/probe/plugin_music.sh`.

**Order of work**

1. Folders: the manifest field, the picker in `stillwater-app`, plugins.json grants, the `files`
   interface (runtime marshalling, C++ checks), Settings' Folders section, a probe.
2. Network: the `net` list on the consent card, `http` on a worker thread.
3. Playback: `media` on libmpv, MPRIS, the process outliving its windows while it plays.
4. A small player app package that uses all three, as the test and the example.
5. Later: files providers in the picker (below), a consent prompt per permission at first use.

## Files providers

A package with `"parts": {"files": "files.wasm"}` (`world files-plugin`, `sdk/wit/files-provider.wit`) runs inside
Files (`tools/files-neo/plugins/wasm_plugin.*`): places in the sidebar, an address's crumbs, menu entries, buttons on an
item's page, pages in Files' settings. Files reads the enabled list when it starts. Compiled in memory, as shell parts are.

**The `mounts` permission** ("Connect cloud storage") gives it accounts shown as folders: a sign-in through the browser
(a listener on 127.0.0.1 that answers one `GET /callback?...`) and a FUSE mount made by a helper program of ours, only
`myshell-drive` so far. Without it those calls are refused (in the runtime, and again in the host).

Nothing the plugin says is trusted (`plugins/cloud_mounts.*`):
- **Accounts** are `gdrive-` and plain characters, mount points one plain name under
  `$XDG_RUNTIME_DIR/myshell-drive`: both become file names. The saved sign-in's `token_uri` must be Google's, as the
  helper sends the account's credentials there.
- **Whose account it is** is the host's record (`plugin-data/<id>/mounts`, out of the plugin's reach), written by
  `mount-helper-start`. Another package's accounts can't be seen, read, unmounted or forgotten. A plugin calls
  `mount-helper-start` for every account when the service starts; one already mounted is left alone.
- **`read-mounted-file`** opens beneath such a mount only (`openat2`, `RESOLVE_BENEATH`). The plugin's `named-roots`
  are names for the address bar and allow nothing.

Secrets (a sign-in's `state`, its PKCE verifier) come from `host.random-bytes`, never from the clock.

Tests: `cloud_mounts_test`; `scripts/probe/files_hostile.sh` runs a package that tries each way out
(`scripts/probe/files-hostile`), with the permission and without. Google Drive itself is a private package. Not there yet:
providers in the apps' folder picker ("Access", above).

## Apps: a plugin in its own process

An app part (`app.wasm`, world `standalone` in `sdk/wit/worlds.wit`, interface `app` in
`sdk/wit/app.wit`) never runs in the compositor. `stillwater-app <package id> <app id> [args]`, a
Wayland client like Settings, loads it with libstillwater_wasm and runs it on its own main loop:
a slow or busy app stalls only itself, and the interface layer's thread never waits on it.

- **What it exports:** `plugin` (init, stash, timers, settings, commands) and `app`: `activate(app-id,
  args)`, then one `window` resource per open window (frame, paint, pointer, key, control,
  `close-requested`).
- **What it imports:** host, storage, settings, notify, launch, theme, surface, draw, controls and
  `app-host` (`open-window`, `quit`). No `wm`: an app is a window among others; window management
  stays with shell.wasm.
- **Windows:** each is an `xdg_toplevel` with app id `sw.<package id>.<app id>`. The interface layer
  recognises the prefix: a `"popout"` window floats beside the button it was opened from; a
  `"window"` one is placed like any app. The app draws its own header; a press there calls
  `surface.begin-move` (`xdg_toplevel.move`).
- **The popout morph:** a popout started from a bar button (or a control-centre tile) opens out of
  it: the window's own item is cut to a box that springs from the button's rect and corners to the
  window's (the hero's container transform: its glass, rim and shadow round the box, the content
  uncovered in place by its edge, nothing faded or stretched). Closing, its last picture is held
  where it was while the box springs back onto the button. A start from the palette or a command
  is placed beside the app's bar button too, and morphs from it the same way. A shortcut that isn't pinned
  morphs from the control centre's button. None in the overview or fullscreen, nor for an app with no
  bar button: those open and close as any window.
  `roles/window_motion.cpp` (`appMorph*`); `msg plugin pip` says `opening` while the box grows.
- **Resizing:** a resizable window (`resizable`, the default) has a grip in its bottom-right corner,
  16 px square and not drawn (`kGrip`; the edges don't resize: `kAllowWindowEdgeResize`), where
  `stillwater-app` shows the resize cursor and a press calls `xdg_toplevel.resize`; the app never
  sees the pointer there. On the PiP layer the interface layer
  resizes it, any shape, each dragged edge on its own, from `minWidth`/`minHeight` to the screen; a
  floating one the core resizes. With place `"last"` the size is remembered with the place.
- **The bar button** (`barWidgets[].opens`): the interface layer draws it and, on a click, starts
  `stillwater-app` (no window of that app id), focuses it (a window, not focused), or closes it
  (focused: `xdg_toplevel.close`, which the app answers through `close-requested`).
- **Typing:** `controls.text-area` is the host's editor (kit::TextArea: wrap, selection, undo, lists) and `controls.text-field` a line edit. Both take an input method through
  text-input-v3 in `stillwater-app` (preedit drawn inline and underlined, commit, delete-surrounding,
  surrounding text and the caret's box for the candidate window; `draw::imePreedit/imeCommit/textState`).
  `controls.focus(id)` gives a field or area the keyboard; `controls.select(id, start, end)` selects
  a range (byte offsets, moved onto characters) and scrolls it into view without taking the keyboard
  (a find keeps typing in its own field). A field passes the keys it doesn't use (Up, Down, Ctrl+…)
  to the plugin's `key`; Escape lets go of the keyboard and then goes to the plugin too, so one
  Escape can close a window. Cut, copy and paste happen in the host: the app sees the text in its own
  field, never the clipboard. It scrolls on the pixel grid (`kit::pixelOffset`).
- **Drag and drop of text** (popouts and app windows; copies only): fields, search fields and text
  areas take dropped text (files come as their paths), a text area's selection drags out, and moves
  when dropped in the same area. `controls.drag-text(c, id, r, text)` makes a region that can be
  dragged out (a plain press and release there is `clicked`); `controls.drop-text(c, id, r)` one that
  takes drops: true while a drag is over it, the text arrives as `edited(text)`. Draw what they look
  like yourself. A plugin hears of a drag only when something is dropped. The drawing library finds
  the target (`draw::surfaceDragOver/Drop/Leave`); the host carries it: `ext/ext_popout.cpp` over the
  core's drags, `tools/app-host/dnd.cpp` over wl_data_device. A drag held over a bar button opens its
  popout. Desktop cards, Settings pages and plugin bars have none. Both calls need a host with them
  (control ops 20 and 21). Test: `scripts/probe/drag_drop.sh`.
- **Lifetime:** the process ends when its last window closes or it calls `quit`. One process per app:
  a second start hands its args to the running one (`activate` again) over
  `$XDG_RUNTIME_DIR/stillwater/app-<package id>.sock`.
- **Permissions** are the package's grants in plugins.json, read by `stillwater-app` itself; an app
  of a package that isn't enabled doesn't start.
- **Runtime (phase 2, done):** `SWR_WORLD_STANDALONE`, `swr_app_activate`, `swr_window_new`,
  `swr_window_close_requested`; host callbacks `app_open_window` (the host makes the window after
  the call returns), `app_quit`, `surface_begin_move`, `control_text_area`. Checked by
  `crates/plugin-runtime/tests/run.sh` (`tests/app-guest`).
- **The host** (`tools/app-host`, binary `stillwater-app`):
  - `wl.*`: one Wayland connection and one EGL context for every window (an EGLSurface each, its own
    Skia surface key); the seat's pointer and keyboard routed to the window under or focused; xkb,
    compose, key repeat; fractional scale through viewporter; client-side decorations.
  - `app.*`: the `draw::Owner` (plugins/draw.hpp: the same drawing as the interface layer's popouts),
    the host callbacks (timers on its own loop, xdg-open, gtk-launch, notifications over the session
    bus, settings through `SettingsStore`, the clipboard through wl-copy/wl-paste), the windows, the
    caret blink, the theme and settings files watched each second (`setting-changed`). A trapped app
    shows "stopped" in its windows; closing them ends the process (exit 1).
  - `main.cpp`: the package from `discover()`, refused unless enabled, the single-instance socket.
  - The runtime is opened as the interface layer opens it (`ext/swr_dl.cpp`: `STILLWATER_WASM_LIB`,
    else the path recorded at build time).
  - Opener and placement (ext_host.cpp `openApp`, `rulesFor`): the app's **first** window, if of kind
    `"popout"`, floats at its size beside the button that started it (the side away from the bar),
    else centred. The interface layer starts `$STILLWATER_APP_BIN`, else `stillwater-app` on PATH.
    The morph out of the button is not done yet.
  - A `"layer": "pip"` window goes to the PiP role (roles/pip.cpp `pipApps_`, `ext::Host::appPlace`);
    with `"place": "last"` its box is remembered as it is dropped and as it closes
    (`ext::Host::rememberPlace`; a normal-layer window's on close). `msg plugin pip` lists the layer.
  - Headless test: `scripts/probe/plugin_app.sh` (the runtime test's app as a package: refused while
    disabled, started by its button, typing, a second start handed over, close refused and accepted,
    the button closing and reopening it).
- **Frames** (`apps[].windows[].frame`, WIT `sdk/wit/frame.wit`, `tools/app-host/frame.*`): the
  host draws the window's frame so every app looks and behaves alike; the app draws only in the
  areas it is given (`frame.area(window, "content" | "header" | "left" | "right" | "bottom")`, asked
  in each paint).
  - **Pieces:** up to four glass pieces round the opaque content. The top and bottom bars run the
    window's width in the bar material (the theme's window-bar colour, 65 % over the blur); the
    left and right panes stand between them in the shelf material (the surface colour at the
    theme's shelf opacity). A 1 px seam marks each piece off from the content and from the pieces
    beside it. `"sheet"`: all of it glass (a top bar over shelf). With blur off every piece is
    opaque and still apart.
  - **Manifest:** `{ "top": true, "left": { "width": 220, "folded": false, "pages": [ { "id",
    "title", "icon" } ] }, "right": { "width": 260 }, "bottom": { "height": 88 } }` (an object has a
    top bar unless `"top": false`), or a shorthand: `"none"` (the default: the app draws it all),
    `"sheet"`, `"titlebar"` (top), `"sidebar"` (top, left), `"sidebar-bottom"` (top, left, bottom).
  - **Editor panes:** `"opaque": true` on the left or right pane gives it the bar's material
    without the glass (the window's opaque region takes it in); the top bar stays glass.
    `"left": { "width": 52, "fold": false }` is a tool strip: no fold button, never a rail, 48 px
    wide and up (its pages, if any, are icons with tooltips to their right). Image Edit uses both.
  - **Chrome:** the title (the page's, or `frame.set-title`), minimize / maximize / close (a popout:
    close only), the left pane's fold button (a 68 px rail, its pages as icons with tooltips) and its
    pages: a click shows one and calls the window's `control("frame.page", edited(id))`;
    `frame.page`, `frame.set-page`. A press on the header row that no control took moves the
    window; a double click maximizes it. Narrow, the right pane goes first, then the left folds.
  - **Kept:** the left pane folded or open and the page shown, per package and window, in
    `$XDG_STATE_HOME/stillwater/app-frames`.
  - **Glass:** the window asks for blur over all of itself (ext-background-effect-v1, one rim and
    lens round the window) and sets its opaque region to the content; the compositor's glass is the
    usual window glass (`msg plugin glass`: `asks-blur`).
  - Example: `sdk/examples/app-frames` (each style, and a player on all four pieces); test
    `scripts/probe/plugin_frames.sh`.
- **Damage** (`tools/app-host/wl.cpp` `record`/`present`, `ui/kit/frame_damage.hpp` as in Settings):
  each frame is recorded, hashed in 32 px tiles and only the changed tiles are repainted (plus what
  the back buffer's age missed) and reported (`eglSwapBuffersWithDamageKHR`); a frame that changed
  nothing isn't swapped. The app does nothing for it: the host's frame, the app's drawing and the
  folder picker all go through it. `STILLWATER_APP_DAMAGE=1` logs each swap's repainted area;
  `MYSHELL_KIT_PARTIAL=0` turns it off (full frames). `STILLWATER_APP_PROFILE=1` logs each frame's
  stages (record, damage, replay, swap in ms); `STILLWATER_APP_SLOW_MS=N` logs every call over N ms.
- **Background decoding** (`image.decode-later`, `SWR_DRAW_IMAGE_DECODE_LATER` / `_TAKE`): two
  worker threads in the app's `draw::Owner` (`draw::Decoder`, made at first use; only hosts that
  opt in with `decodesLater()`: stillwater-app), an eventfd in its poll loop, the result told as
  `setting-changed("image:<ticket>")`. Shell plugins and Settings pages answer "decodes only at once".
- **Input methods**: a focused `text-field` enables `zwp_text_input_v3` (its surrounding text, caret
  rectangle, multi-line hint); compositions show as preedit, commits and deletions edit the field.
  Framed or not, every app window has it.
- **In the app list** (`protocols/session_apps.cpp`, `util/session_apps.hpp`): the enabled packages'
  apps join the session's app list (start panel, dock, palette, window and taskbar icons) as
  `sw.<package>.<app>.desktop`, type `plugin`, launched through `ext::Host::startApp` (out of its bar
  button, as its button does). Nothing is written to an applications folder, so GNOME or any
  other desktop on the account never lists them. Icons: an `assets/` picture as it is, a glyph drawn
  once as a tile in `$XDG_RUNTIME_DIR/stillwater/app-icons`. A tile drawn already is reused without the GPU (no gap after a
  reload), and a changed list bumps `iconEpoch()` so every icon cache (bar, frames, the core's) looks again. The session's other processes get the
  list through the private protocol `zmyshell_apps_v1` (`protocols/myshell-apps-v1.xml`: `app`,
  `removed`, `done` events; a `launch(id, args)` request); `scripts/probe/apps_probe.c` is a client.
- **Later, for composite apps:** an app with several windows, and apps that are parts of a larger
  one (talking to each other, sharing storage) are to be designed; nothing in the ABI fixes them yet.

### Files menu, opened files, the picker and the clipboard

- **Files menu** (`contributes.fileActions`): `[{ "id": "edit", "title": "Edit", "titleMany": "Edit {n}
  pictures", "icon": "edit", "app": "imageedit", "types": ["image/*"], "multiple": true, "max": 32 }]`
  (`max` at most 256). Files (`tools/files-neo/sw_packages.cpp`) adds the entry to an item's or a
  selection's menu when every chosen item is a regular file of those types and the package is
  enabled with its app part. The entry runs `stillwater-app <package> <app> --files PATH...`.
  The installer's review lists the entries a package adds. Settings shows a switch for each one
  (`EnabledList::fileActionOn`).
- **Opened files:** `stillwater-app` turns each path after `--files` into a files id `"opened:<n>"`,
  a grant of its own that doesn't need the `files` permission. `activate` gets `--files <id>...`.
  Path `""` is the file itself, which the app can stat and read (`files.name(id)` gives its name).
  The app can also create new files beside it: `write` with a new name (no `/`) that isn't taken
  (`O_EXCL`). It can write, rename or remove only files it created there. The original, and anything
  else in that folder, can't be written or read. A running app gets later files through `activate`
  again.
- **The picker:** `files.pick(title, types, multiple)` opens the host's file picker once the call has
  returned. The chosen files arrive as opened files in the app's first window:
  `control("files.picked", edited("<id>\n<id>..."))`, or `""` when the person cancels.
- **The clipboard** (interface `clipboard`, standalone apps, no permission): `read()` returns
  none, text, an image (PNG bytes, other image types converted to PNG) or files (copied in a file
  manager, as opened files). Reading only works while the person is pasting: within a second of a
  key press or a click in one of the app's windows. Otherwise `read()` returns none. `write-text`
  and `write-image(png)` work at any time.
- **Stacks in Files** (`sdk/wit/stacks.wit`, standalone apps, no permission): an app shows some of
  its storage's files as stacks in Files. `stacks.publish` goes through `swr_host.stacks`
  (`SWR_STACK_PUBLISH`, a line format the runtime builds and checks) to `stillwater-app`
  (`tools/app-host/stacks.cpp`). That writes `$XDG_RUNTIME_DIR/stillwater/app-stacks/<package>.json`,
  which Files reads on its 2 s tick (`StackStore::appStacks`, read-only, id
  `app:<package>/<stack>`, address `stack://<package>/<stack>`). Files opens the items through the
  app's storage (`appstorage::spaces`, `/proc/self/fd/<n>/<path>`), so no path or descriptor is
  handed out. **Offers:** a drop, a paste or "Add to stack…" on an app's stack runs
  `stillwater-app <package> <app> --offer <stack> --files PATH...` (`App::offerToAppStack`, on a
  thread). Files first turns down what the stack doesn't `accept`. A running instance gets the
  start through its socket as before, and the starter keeps the connection open for the answers. At
  a first start, the process sets its stdout aside for them and points stdout at /dev/null. The app
  gets `--offer <stack> --files <opened ids>` and answers each file (`stacks.answer`). Once every
  file is answered, or after 30 s, the host writes `<index>\t<1|0>\t<reason>` per file and closes the
  stream. Files then toasts what was taken and each reason for the rest. Test:
  `scripts/probe/files_app_stacks.sh` (Image Edit).
- **Keys:** apps also hear key releases (`key-event.pressed` false), Shift and Space included. That
  is how they know what is held (Space to pan a canvas, Shift for a straight line). Pointer events
  carry no modifiers.

## Image Edit (outside this repository)

`~/Workspace/Stillwater_WM/imageedit-app`, `dev.stillwater.imageedit`. It is the MyShell Image Edit
(the MyShell repo's `imageedit/`) ported to an app part. It is built against this checkout's
`sdk/wit` and packed as `out/ImageEdit.swapp` by `./build.sh`
(`STILLWATER_SDK` defaults to `../Stillwater_WM`).

- **Installing:** open `ImageEdit.swapp` in Files, or run `stillwater-app --install ImageEdit.swapp`.
  That installs the app and its Files entry, "Edit" (or "Edit N pictures"), on images, up to 32 at
  once.
- **Updating:** raise `"version"` in `manifest.json` (and in `app/Cargo.toml`, to keep them
  together) for every image you hand out; Files ignores an image of the installed version (see
  "Updating is a higher version" above). `build.sh` warns when the build has the installed version.
- **Files it may touch:** the pictures it is handed are read, never written. "Save a copy beside"
  (Ctrl+Shift+S) writes `<name> (edited).<ext>` next to the picture: JPEG if the original was JPEG
  and the result is opaque, WebP if it was WebP, otherwise PNG. Exports go to `Edits/` in the folder
  granted as `exports` (Pictures suggested). Projects (the layers, their pictures and a thumbnail)
  live in its own storage (`"app"`) and are saved 1.5 s after each change once a project exists.
- **What it does:** a background (colour or gradient) under picture, shape, text and painted
  layers. It has the 13 tools of the original in their groups:
  - Move, Hand, Zoom, Crop, Text;
  - Brush and Highlighter, Eraser, Eyedropper;
  - the Rectangle and Ellipse Marquee;
  - the Lasso, Polygon Lasso and Magnetic Lasso;
  - the Magic Wand.

  It also has filters and adjustments (drawn by host layer effects), stickers, and the edge-aware
  selection (a GrabCut port that runs in 30 ms steps on the app's timer). Pictures are 512 px
  copy-on-write tiles, uploaded with a 1 px apron.
- **Its stack in Files** (`app/src/stacks.rs`): the project last opened or saved is the stack
  `current` ("Harbour"), its pictures named by their layers. Pictures dropped or pasted on it in Files
  become layers of that project (opened first if another, unchanged one is open, or the app was
  started for the offer), and the project is saved. Anything it can't decode is turned down. A
  deleted project takes the stack with it.
- **Not there yet:** drag and drop, an input method for typing on the canvas,
  CaptureEdits linking, and undo history kept across sessions.
- **Test:** `scripts/probe/plugin_imageedit.sh [interface .so] [ImageEdit.swapp]`. It runs the
  installer, then Files' menu on three pictures, opens them, uses the marquee and Ctrl+J, then
  saves the project, exports, and saves a copy beside.
  `scripts/probe/plugin_imageedit_update.sh` tests the update: 1.0.0 installed and running, the built
  image opened from Files, then the same version again, then 1.0.0 again.

## Command palette

The palette (Super+Space; `PaletteModel` and the controller in libs/services) answers from the
system's own groups first; a plugin's group joins after.

- **Whose entries.** The system keeps its groups and everything high-security (power, sessions,
  accounts, settings): `PaletteModel::systemTitles` and `systemWords` are reserved, and a plugin
  group that would take one of them is refused (logged once). A plugin adds one group of its own
  (`contributes.palette`: title and abbreviation), provider `ext.<package id>`, and its rows may only
  start its own apps.
- **The ABI** (`sdk/wit/palette.wit`, exported by the shell world): `entries() -> list<entry>`
  (`id`, `title`, `detail`, `icon`, `parent` for rows under a branch, `query` for a row that takes the
  typed text) and `activate(id, query) -> outcome` (`none` or `open-app(app id, args)`: the app is
  started, or handed the args when it runs). Runtime: `swr_palette_entries` and
  `swr_palette_activate`, each with its own deadline (`Plugin::call_within`).
- **Timing.** The plugin is asked once per opening, on a 1 ms timer after the palette opened
  (`extPaletteSchedule`): the first answer is always the system's alone. Each call runs under a hard
  deadline of 100 ms (`kPaletteDeadlineMs`: past it the call traps); an answer over the ceiling of
  16 ms (`kPaletteCeilingMs`) is left out of that opening and counts a strike, and after 3 strikes
  the plugin's rows stay out until it is reloaded. `msg plugin palette native` shows each group's last time and strikes.
- **Heavy content** is deferred: an `icon` of `asset:<path>` or `storage:<key>` is resolved to a
  `thumb:` path and decoded by the palette lazily, a few per frame, after the rows are shown.
- **Query rows** (`query: true`) carry the typed text: their action is `query:row`, to which the
  model appends `:<text>`; `activate` receives it as `query`.

## The scratchpad (packages/scratchpad)

The bar's scratchpad, a plugin since it replaced the built-in one (`libs/ui/ui/scratchpad.*` is
gone; no online sync). A preinstalled package ("Preinstalled packages"), enabled by default; install.sh builds it
(`packages/scratchpad/build.sh`) and installs it to `$PREFIX/share/stillwater/preinstalled/`.

- **app.wasm** (Rust; a C++ version comes with the SDK redo): pages with a header (find, new,
  previous, "n / N", next, delete with a confirm band, close), a find row, and the text area. Saved
  300 ms after typing pauses. Ctrl+F finds across every page (ASCII case-insensitive; Up/Down, Enter
  step), Ctrl+N a new page, Ctrl+PageUp/PageDown between pages, Escape closes find, then the window.
  On the PiP layer, placed where it last closed. Args: `new`, `page <id>`, `find <text>`.
- **shell.wasm**: only the palette group: Continue page N, New page, Search scratchpad (a query
  row), and Pages with one row per page.
- **Storage** (shared by both parts, `common/pages.rs`): key `index` = `v1\n<current id>\n<id>...`,
  key `page/<id>` = the text. The interface layer carries the old `scratchpad.json` over once, when
  there is no index yet (`Interface::scratchpadMigrate`, at start and on an account switch).
- Its bar icon and control-centre tile are the plugin's shortcut (slot `"shortcut"`): there only
  while the plugin is enabled, as any package's. The old shell's SHELL_SCRATCH toggles it (through
  the old id's alias); `msg plugin skiabar shortcut <id> [key]` and `shortcut-key <id>` run and
  locate any plugin's shortcut.
- Headless test: `scripts/probe/plugin_scratchpad.sh`.

## The music player (packages/music)

`dev.stillwater.music`, a system package, off by default (Settings > Plugins; it asks for `files`
and `media` and suggests `~/Music`). Build `packages/music/build.sh` (also packs `Music.swapp`).

- **Library** (`app/src/library.rs`): tracks from the scan, albums keyed by album + album artist
  (else album + folder; several artists without an album artist = "Various artists"), artists,
  genres, years. Kept in storage (`library`, text "swmusic 1"); a start rescans what changed.
- **Pages** (the frame's left pane): Albums (cover grid), Artists, Songs (sortable table), Genres,
  Years, Queue, Recently played; the album page by disc; search (Ctrl+F) across title, artist,
  album. Playlists under them (`playlists`, "swplaylists 1"): new, rename, delete, add from any
  track's menu (right click), play, reorder. Play counts and recent (`stats`).
- **The queue** in the right pane, in the order it plays: what played (dimmed; in shuffle, the order
  it actually played in), the current song (highlighted), then what comes. It follows the current
  song unless you scrolled it in the last 4 s; a click jumps, a right click opens the queue menu.
  **Now playing** is in the bottom pane: a larger cover (up to 80 px) with title, artist, album and
  year, plus transport, seek and volume. Playlists in the left pane are `nav-row`s; on a playlist
  or search, the frame shows none of its pages selected. Space, media keys, Left/Right seek. The queue and position are kept (`state`) and
  restored, paused, on the next start.
- **Commands** (`stillwater-app dev.stillwater.music music <cmd>` or `msg plugin pkg run`): `scan`,
  `play-all`, `shuffle-all`, `status`, `playlist <name>` (the queue as a playlist),
  `page <albums|artists|...|album n|playlist n|search q>`, `app-storage` (a round trip through its
  own storage, folder `"app"`).

## Language packs and IME plugins (.swlang)

Language packages are distributed as `.swlang` stored-ZIP images (stored in `~/Languages/`, packed and
scaffolded with `stillwater-pkg init-lang` / `stillwater-pkg pack` / `stillwater-pkg install`), while
built-in `'default'` remains the system fallback whenever no language pack is installed or enabled.

- **Manifest (`contributes.languages`, `parts.ime`):** each language entry declares `locale`,
  `nativeName`, `direction` (`ltr`/`rtl`), optional `ui.catalog` (JSON plural-map catalog path inside
  the package), and `inputs[]` (`id`, `title`, `badge`, `xkb` `{layout, variant, options, keymap}`,
  `ime` `{kind: none|builtin|wasm, part}`, and optional `autocorrect` `{freq, aff, dic, fixes,
  keyboard, extraDicts}`).
- **UI catalogs, BiDi & `host.locale()`:** `sw::i18n` ([i18n.hpp](libs/util/util/i18n.hpp)) loads
  JSON plural-map catalogs (CLDR cardinal rules) with `'default'` built-in fallback; `Gpu`
  ([skia_gpu.cpp](libs/ui/ui/skia_gpu.cpp)) shapes bidirectional RTL/LTR runs via `SkShapers::HB::ShaperDrivenWrapper` +
  `BidiRunIterator` and wraps CJK/Latin text via ICU `BreakType::kLines`. `stillwater-pkg extract-strings`
  generates JSON plural-map templates; Settings > System > Language & Region and the native Command Palette
  ("Languages & Input") switch UI display language live; `sdk/wit/host.wit` exposes `locale()` and `is-rtl()`.
- **Compositor runtime keymap & switching (`host.setKeymap`):** `plugin::Interface::langInit` /
  `langUse` / `langNext` / `langUseUi` switch the seat's active XKB keymap live via `ms_host.set_keymap` (`ms_keymap`),
  expose `input_next` shortcut binding, `msg plugin lang [status|list|use <id>|ui [<id>]|next|ime <stillwater|external>]`,
  and socket commands `GET_LANGUAGES`, `SET_INPUT_SOURCE`, `NEXT_INPUT_SOURCE`, `SET_IME_MODE`, `SET_UI_LANGUAGE`.
- **WASM IME (`sdk/wit/ime.wit`, `world ime`):** `stillwater-wasm` runs `SWR_WORLD_IME` (`swr_ime_*`)
  with confined read-only access to the package's assets (`ime-assets.read`). Inside
  `myshell-autocorrect`, `im_bridge` hosts active WASM IME engines over `zwp_input_method_keyboard_grab_v2` +
  `zwp_virtual_keyboard_v1`, or loads custom data-driven Hunspell/UTF-8 frequency/keyboard lexicons.
- **External IME coordination (Fcitx5 / IBus):** setting `imeMode` to `"external"` (Settings > IME >
  Languages & Input, `msg plugin lang ime external`, or `SET_IME_MODE external`) stops
  `myshell-autocorrect` so an external daemon owns `zwp_input_method_v2`.
- **Examples & verification:** default `packages/lang-en-us` (`EnglishUS.swlang`), data template
  `sdk/examples/lang-starter` (`FrenchStarter.swlang`), WASM IME `sdk/examples/ime-starter` (`StarterPhoneticIME.swlang`),
  `i18n_test`, `bidi_wrap_test`, `build/tools/autocorrect/ime-test`, and `scripts/probe/plugin_lang.sh`.

## Out-of-process slots (later)

This is for authors who want their own toolkit (GTK, Qt, SDL, Flutter, raw EGL). A small Wayland protocol
lets a normal client fill a slot: a bar widget, a popout, a desktop widget, or a rectangle in Settings.
Same manifest, with `"parts": { "client": "bin/..." }`.

## Phases

1. **Scope and ABI** (done): this document and `sdk/wit/`.
2. **Runtime** (done): `crates/plugin-runtime`, the `swr_*` C API, limits, a C test harness.
   Extended for apps (done): the `standalone` world, `text-area`, `begin-move`, manifest `parts.app`,
   `apps`, `barWidgets[].opens`.
   Done for apps: the shared draw/controls library (`libs/plugins/plugins/draw.*`, used by the
   interface layer and `stillwater-app`), `stillwater-app`, the opener button and window placement.
   Done: the scratchpad as an app (it replaced the built-in one), IME in apps, the PiP layer and
   remembered places for app windows, edge resize, the popout morph.
3. **Interface-layer host** (done): manifests, the enabled list, `plugin`, `host`, `storage`, `settings`, `wm`,
   `wm-events`, `notify`, `launch`, commands, rules, then `draw` and `controls` on the kit, then bar widgets
   and desktop widgets. Headless test: an example plugin that floats a window and draws a widget.
4. **Bar style** (done): `WasmBarView`, `bar-state` diffing, picture caching, frame requests, fallback on trap.
5. **Settings host** (done but drawn pages): schema pages, the Plugins page (consent, details), drawn pages.
5b. **Command palette** (done; "Command palette" above): system and high-security entries stay the
   system's; a plugin adds one group that concerns itself only, fetched after the first answer,
   timed against a ceiling and a hard deadline; images deferred.
6. **Development loop**: hot reload, `msg plugin pkg`, headless harness, error reporting.
6b. **Access** ("Access" above): folders with a host picker (done, for apps); next network limited
   to listed hosts, playback as a host service, then a player app that uses them.
7. **SDK redo**: WIT plus guest helpers for C, C++ and Rust, templates per contribution, `sw-plugin new | build | validate | run | pack | install`,
   docs per interface, an ABI compatibility check in CI.
8. **Later**: files providers, out-of-process slots, hardening (consent prompt per permission,
   signing, quotas audit).
