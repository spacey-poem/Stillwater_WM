# Plugins (third-party feature packages)

Status: phases 1 to 4 are done; phase 5 (Settings) is done.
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
- **Live:** the interface layer watches both folders: an image added and enabled loads,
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
  "icon": "timer",
  "parts": { "shell": "shell.wasm" },
  "permissions": ["desktop.read", "wm.manage"],
  "events": ["windows", "focus", "workspace"],
  "contributes": {
    "barWidgets": [
      { "id": "timer", "title": "Focus timer", "icon": "assets/timer.svg",
        "popout": { "width": 360, "height": 440, "autoClose": false } }
    ],
    "desktopWidgets": [
      { "id": "today", "title": "Today's sessions", "cells": [3, 2], "minCells": [2, 2] }
    ],
    "styles": [ { "id": "slim", "title": "Slim", "file": "assets/slim.json" } ],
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

Whose work it is: `"license": { "name": "MIT", "url": "https://..." }` for the package itself, and `credits` for what others made in it (16 at most):
`{ "what": "App icons", "author": "...", "license": { "name": "GPL-3.0", "url": "https://..." }, "source": "https://..." }`. Addresses are https only.
The package's page in Settings has them on its *Licences* card, with buttons to the project and to the licence; nothing checks them.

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
  overview, moved by its header; no edge resize yet). `"video"` is the system's video player's only ("Playback").
- `apps[].windows[].place` (first window only): `"opener"` (default: beside the button that started
  it, else centred) or `"last"`: where it was when it last closed or was dropped, kept per app in
  `$XDG_STATE_HOME/stillwater/app-places.conf` (`plugins::placesPath()`), for any widget-like app.
  A remembered box is clamped onto the screen; the opener is used when there is none.
- `contributes.palette` (needs `parts.shell`): the package's group in the command palette, its title
  and the abbreviation that scopes the palette to it. See "Command palette". Typed without it, the group's rows are
  one step further ("5 more in ...") while an app, a window or the front app's menus have the words.
- `enabledByDefault` (system packages only, those under `/usr/local/share` or `/usr/share` or
  `$STILLWATER_SYSTEM_PLUGINS` in a developer build): enabled with its permissions granted the first time it is seen
  (`EnabledList::adoptDefaults`; plugins.json keeps a `seen` list, so disabling it sticks).
- `barWidgets[].opens`: the button starts the app, raises it, or (focused) asks it to close. It is
  drawn from the manifest (`icon`, `title`): no shell.wasm, no popout.
- `barWidgets[].slot`: `"status"` (default: drawn with the bar's status icons) or `"shortcut"` (an
  opener only): a shortcut, id `ext:<package>/<widget>`, with the manifest's icon and title. It is a
  tile in the bar's Shortcuts (the ⋯ button; its pin puts it on the bar, as the built-in ones)
  while the plugin is enabled; disabled, its tile and its pinned icon go, the pin kept for
  when it comes back (`Host::shortcuts`, `Interface::shownBarActions`, `quickIcon`). The interface
  layer names no package: any shortcut grows its app out of its pinned button, else the ⋯
  button (a plugin's bar: the control square; `extShortcutKeys_`, `extShortcutKey`). Old ids of built-ins that became plugins' shortcuts
  (the pin `scratchpad`) are one table, `svc::launcher::currentAction`.
- `barWidgets[].icon`: a Material Symbols name, or `assets/<path>` for a picture in the package (SVG,
  PNG, JPEG, WebP; a face's `asset:<path>` too). `plugins::iconFile` takes it only as a regular file
  inside the package's own `assets/`, symlinks resolved, at most 1 MiB, else `extension`; the bar,
  the shortcuts popout and Settings draw the checked path with `kit::glyph` (a name starting `/` is a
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

**Icon and preview** (any package). `icon` is a Material Symbols name or `assets/<file>`; without it the package is known
by the icon of the first thing it contributes. `preview` is its square picture: a larger look at what it is, or at what it
makes the desktop look like. It is not an image but a few shapes, drawn by the host in the person's theme, so it changes
with their colours, light or dark, and with how round their windows are. Settings shows it (Plugins, a plugin's page, the
bar styles), and the installer. A package without one gets its icon on a square of the theme.

```json
"icon": "dock_to_bottom",
"preview": [
  { "box": [0, 0, 100, 100], "fill": ["primaryContainer", "tertiaryContainer"] },
  { "path": "M0 62Q22 44 46 58T100 48V100H0Z", "fill": "primary", "opacity": 0.22 },
  { "box": [7, 58, 86, 34], "fill": "surface", "opacity": 0.82, "round": 1.6 },
  { "circle": [22, 75, 8], "fill": "primary" },
  { "icon": "wifi", "at": [70, 75, 16], "fill": "onSurface" }
]
```

- The square is 100 by 100 units, whatever its size on screen (48 px in a list, 96 on the plugin's page): keep shapes
  large. Drawn in order, clipped to the square. At most 48.
- One of `box` [x, y, width, height], `circle` [x, y, radius], `path` (SVG path data, at most 2048 bytes), `icon` (a
  Material Symbols name) with `at` [x, y, size], its middle.
- `fill`: a role of the theme, or two for a gradient down the shape: `primary`, `secondary`, `tertiary`, `error`, each with
  its `...Container`; `background`, `surface`, `surfaceVariant`, `surfaceContainerLowest` / `Low` / (none) / `High` /
  `Highest`; `outline`, `outlineVariant`; what is written on one: `onPrimary`, `onSurface`, `onPrimaryContainer`... There are
  no colours of your own. `opacity` 0 to 1; `stroke`: a line this wide instead of a filled shape.
- `round` (a box): its corners are the theme's in proportion to the box's own size. 1 as they are, 0 none, up to 3 rounder,
  `"full"` a pill.
- A shape that can't be drawn is left out and said so on the plugin's page. Code: `libs/plugins/plugins/preview.*`
  (`sw::plugin_preview`), `parsePreview`. Test: `scripts/probe/plugin_preview.sh`.
- `permissions` (1.0): `desktop.read` (older name `wm.read`; not together with a way out: "Connected and confined
  packages" below), `wm.manage`, `wm.rules`, `notify`, `launch`, `files` (with
  `folders`, "Access" below), `net`, `media`, `background` ("Background apps" below), `mounts` (files parts: "Files providers" below). Only the granted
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
| `bar-settings.wit` | `bar-settings` (settings-ui: the bar's height and the host's switches for it) | import |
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

### UI libraries

A plugin may bring its own UI library instead of the system's controls. Any that puts out triangles works, as it
would on a GPU: `canvas.draw-mesh(image, vertices, indices, alpha, mode, sampling)` draws them (one Skia `drawVertices`;
colours not premultiplied, UVs 0-1, 16-bit indices, edges faded by the library itself). The plugin's own code does the
layout, text and animation.

- **egui**: `sdk/rust/stillwater-egui` runs it. `Core` holds the context, input and textures; `bridge!(crate::stillwater::plugin)`
  makes `EguiSurface` (paint, pointer, key) and `egui_timer` over the plugin's own wit-bindgen types. A context is kept by
  name between openings (its fonts, scroll positions, fields). egui's repaint delay becomes `request-frame` or a host
  timer, so a still picture costs nothing. Not there: the clipboard, IME composition, paint callbacks, cursor shapes.
- **Pointer events**: a popout hears enter, motion, leave and scroll, as an app's window does (`Popout::tell`,
  `Popout::axis` in ext_popout.cpp), and motion outside it while a button pressed on it is held. The wheel over a popout is the popout's.
- **The on-screen keyboard** comes by itself when a text field in a popout is pressed with a finger. The host's fields are known to it. One the plugin
  draws is pixels until it says, in each paint, that it has the keyboard and where it is: `controls.text-input(c, r, secret)` (control op 26; heeded in
  popouts, `draw::typed`). The egui bridge says it for every egui field, a password's as secret (no key looks pressed). No IME comes with it.
  Test: `ONLY=popouts scripts/probe/osk.sh`.
- **Colours**: a blinded plugin's reference colours are matched per vertex, so half-transparent ones (a premultiplied
  library's faded edges) may miss. A confined package has the real theme and no such trouble.
- **Cost**: shell parts run on the compositor's thread, frames at most every 16 ms.
- C side: `SWR_DRAW_MESH` in `swr_draw_call` (`vertices`, `indices` appended), `cbDrawEx` in libs/plugins/plugins/draw.cpp.
- **In the SDK**: `rust/stillwater-egui` and `examples/egui-popout` come with the app SDK (`stage-app-sdk.sh`); sdk/docs/apps.md "egui".
- **A bar of one's own**: `sdk/skills/stillwater-bar/SKILL.md` (for people and coding agents) walks through `sdk/examples/bar-starter`
  (Skiff); both are in the app SDK, with Tidebar's sources as `examples/tidebar`. Keep the skill in step with any bar-visible
  change. Test: `scripts/probe/plugin_bar_starter.sh`.
- Sample: `sdk/examples/egui-popout` (Tidepool). Test: `scripts/probe/plugin_egui.sh`.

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
  `msg plugin barstyle list`, chosen with `msg plugin barstyle <id>` or `SET_BAR_STYLE` (`builtin`: the built-in one as it was before), and kept in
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
- **The start.** A shell part's compiled code is never kept on disk, so each start compiles it, on the runtime's own
  thread (`Host::Impl::comingUp`, `loadReady`): the desktop doesn't wait. Until a plugin's bar is ready (egui's takes
  about half a second) the built-in of its family stands in.
- **Fallback.** A trap, a disable or a plugin reload takes the style out of the registry. The bar is
  rebuilt as its family's built-in (top bar, bottom bar, side bar or islands), and the choice is kept.
  When the plugin runs again, its bar comes back. A style chosen while its plugin is away also stays
  the choice.

### Styles

A package can bring styles for the kit's controls (docs/styles.md: how buttons, switches and rows look, and where the windows' buttons are):

```json
"contributes": {
  "styles": [ { "id": "mac-like", "title": "Mac-like", "file": "assets/styles/mac-like.json" } ],
  "barStyles": [ { "id": "dock", "style": "mac-like", ... } ]
}
```

- `file`: a `.json` under `assets/`, 64 KiB at most; 8 styles at most. `stillwater-pkg pack` refuses a package with one that isn't a style, `info` lists
  them. A package may be nothing but styles. It is data the system checks, told nothing: no permission.
- `barStyles[].style`: the one that goes with that bar.
- **The person decides.** The installer's review names it. It is offered as the bar is chosen (the installer's "Use this bar", Settings), by the
  installer's "Use this style" for a package without a bar, and in Settings > Theme > Style: each time the system's own card asks, and only a click on
  "Use it" there puts it on. The package has no way to: no import does it, and `STYLE_ASK <id>` on myshell-wm.sock only asks.
- **After a yes** the checked file is copied to `~/.local/state/stillwater/package-styles/ext-<package>_<style>.json`; the kit reads only that. An update
  of the package updates it without asking again (but for `window-buttons`, set only by a yes). Turned off or removed, the built-in style is back within
  seconds, and the windows' buttons where they were.

Code: `StyleDecl` in package.hpp, `glue/package_style_glue.cpp`. Test: `scripts/probe/plugin_style.sh`.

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
  read, is the host's glyph. Tideline maps the bell and the Wi-Fi strengths.
- **Settings** (Desktop > Bar, `desktopDock` in tools/settings/pages/desktop.cpp): every bar in one list, the built-in
  first, turned-off plugins' too (Turn on: the Plugins page's consent), and under it the settings of the one in use: the
  built-in's rows, a page the plugin draws ("Drawn settings" below), or, without one, rows made from its manifest (its
  height in its min-max, 43-64 sealed; its `settings`; the host's switches). Use on the built-in's row goes back to it. A
  row opens the plugin's page. The height is `SET_BAR_STYLE_HEIGHT <px>` (`msg plugin barstyle height
  <px>`), saved as `height=` beside `style=` in shell_layout.conf, reset when another style is chosen;
  GET_BAR_STYLES also answers `EVENT:BAR_STYLE_HEIGHT`, and its JSON gives a plugin style's
  `sealed`, `thickness`, `min`, `max`, `package`, `packageName`. Probe: `scripts/probe/settings_plugin_bars.sh`.
- Sample: `sdk/examples/sealed-bar` (Tideline, `dev.example.tideline`); its `spy` command reports what
  it can learn. Probe: `scripts/probe/plugin_sealed_bar.sh`.

#### App icons

A bar may bring its own pictures for the apps: `"sealed": { "appIcons": "assets/icons/apps.json" }`, or `{ "file": ..., "setting": "app-icons" }`
with a yes-or-no setting of the package's that turns them off. While that bar is in use the whole shell shows them: the bar, the launcher, the
switcher, a window on its way into the dock. The system's icon theme and the apps' own lists aren't touched, and another bar has none of them.

```json
{ "format": 1,
  "tile": { "corner": 0.225, "margin": 0.055, "icon": 0.68, "light": "#fafafa", "dark": "#333336" },
  "icons": { "firefox.svg": ["firefox", "org.mozilla.firefox"] } }
```

`icons`: a picture beside the list (SVG or PNG, 1 MiB at most) and the names it stands for, in any case: an app's id, or the `Icon=` of its desktop
entry. No set has every app, so there is never a gap nor a broken picture. In this order:

1. the pack's picture; one that is missing, can't be read or shows nothing counts as not there;
2. with `tile`, the app's own icon on a tile like the others: `corner` of the tile's side, `margin` round it, `icon` how large it is on it, `light` the
   ground, `dark` for an icon that is light itself. One that is a tile already is only cut to the same shape. Kept in `~/.cache/stillwater/app-icons`;
3. the app's own icon as it is;
4. its first letter on a coloured tile, also in what a plugin draws with `draw-icon("app:...")`.

A list with a mistake in it: the apps keep their own, and the log says why. Cards that ask something show the app's own icon always. Other people's
drawings have their own licence: name it in `credits` (manifest.json, above) and put its text beside them. Mac-like's are the MacTahoe theme's
(GPL-3.0), taken over by `packages/maclike/icons.py`. Code: `parts/icon_pack.*`, `glue/app_icons_glue.cpp`. Tests: `icon_pack_test`,
`scripts/probe/plugin_maclike_icons.sh`.

#### Laid-out bars

A sealed bar may lay out the host's content itself (`"sealed": {"layout": true}`; WIT `bar-layout` in
sdk/wit/bar.wit, an import, so components built before it still load). It keeps the edge it asks for (a
side bar too), 43-64 px thick.

- **What it gets** (`slots(bar)`): one slot per thing the host would draw: `start`, each `app`, each
  `status`, each `shortcut`, the `clock`, `notifications`; in that order. A slot is a handle (stable while
  it lasts; a window keeps its handle when minimized; unrelated to any id outside this bar), its kind, an
  app's workspace `group` (0, 1, ... in the strip's order; minimized, floating containers and not-running pins: the last) and
  flags `pinned`, `running`, `focused`, `minimized`, a status slot's key. Never which app, window title,
  shortcut or tray item (`app-id` and `title` are ""), unless the bar has `desktop.read` (below). Every app is
  listed, even those that don't fit (the plugin decides). The apps come in the built-in top bar's order: the pins
  with nothing open, each workspace's windows along the strip (an open pin is in its window's workspace), floating
  containers, minimized windows.
- **Workspaces** (`workspaces(bar)`, with `desktop.read` only): each group's number (Super+1..0's; 11 the game
  workspace; 0 for one that comes and goes) and whether it is on screen, also a numbered one on screen with no window,
  which no slot is in. A component that uses it needs a plugin runtime that has it.
- **Tray icons** (`tray-icons(bar)`): which status slots are programs' tray icons, and, with `desktop.read`, which of
  them asks for attention. Go by this, not by how a slot's key looks. A component that uses it needs a plugin runtime
  that has it. Sample: Driftdock's `slots` command.
- **What it says** (`place(bar, flow, placements)`): a rect per handle (in the bar's logical px; kept on
  the bar), an icon size, an opacity, and whether it scrolls. A slot not placed isn't shown. `flow`: the
  axis (horizontal or vertical) and, with `scroll`, the area the scrolling slots are clipped to; the wheel
  over that area moves them along the axis (the host keeps the offset, `scroll-offset(bar)`, and sends an
  `update` so the plugin can follow it in its own drawing). Before the first `place` the host's own
  bottom layout stands.
- **When**: `update` comes whenever the slots change (the bar-state's flattened diff includes them), and
  then the plugin calls `slots` and `place`. It may `place` again at any time (an animation, the pointer).
- **Hiding** (every plugin bar): over a maximized or full-screen window it slides past its edge as the built-in bars
  do; the pointer at that screen edge brings it back over a maximized one, and it stays under the pointer and while
  something is open from it (`WasmBarView::updateReveal`). The plugin does nothing for it: away, it gets no pointer.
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

#### Confined bars

(Once "offline bars".) A bar that can't send anything anywhere may see what it lays out. It asks for `desktop.read`,
which makes its package **confined** ("Connected and confined packages" below: `plugins::confined`, `Instance::confined`;
`msg plugin pkg list` says "running (confined)"; Settings and the installer say "Private"). A laid-out bar that doesn't
ask gets opaque slots and the reference palette, whatever else it asks for.

- **It gets**: each app slot's `app-id` and its window's `title` (≤512 bytes; a pin with no window: ""), the real
  theme (not the reference palette: `Instance::blinded()`), and wm reads. The app ids and titles go when the person
  takes `desktop.read` back (`Instance::seesDesktop`); it stays confined. Still sealed:
  the host draws the content and runs every click.
- **It can't**: `kPermExits` is masked out of its permissions before the runtime is given them (`cfg.permissions`), so
  the runtime refuses network, files, mounts, media, launches, notifications and OSDs, window changes and rules;
  open-url (which needs no permission elsewhere) is refused by the interface layer (`cbOpenUrl`). What is left is
  its own storage, settings and log lines, which stay on the machine.
- **Its storage is no back channel**: a package with the `files` permission and a grant of the home folder would
  otherwise read `~/.local/share/stillwater/plugin-data/<confined bar>/` (and `~/.ssh`, `~/.config`). Granted folders
  refuse every path through a hidden name and don't list hidden names (`hiddenRel` in tools/app-host/folders.cpp;
  "hidden files and folders are not shared"), and a hidden folder can't be granted. The app's own storage (`app`) is
  not affected. So two packages of one publisher, a confined bar and a networked one, share nothing either: no
  publisher rule is needed.
- **Left**: timing. It can't make a request, but it chooses what to draw, and the person sees it; nothing else
  reads its pixels (a capture tool is listed by the person). A later widget tier (bar widgets in their own
  process, publishing snapshots to the bar, never asked by it) keeps this shape: data flows into the confined bar only.
- Test: `scripts/probe/plugin_layout_bar.sh` (Driftdock asks for `desktop.read`: its `slots` report shows `[app id|title]`,
  its `exits` command tries open-url, notify, launch and the overview: all refused), `scripts/probe/plugin_confined.sh`
  (the scope taken back; `net` added, which stops it), `scripts/probe/plugin_folders.sh`
  (hidden names).

#### Bar widgets in a confined bar

A bar widget (any package's, network and storage of its own included) may hand readings to confined bars, one
way. The widget's manifest entry says `"shareWithBars": true`; it calls `bar-widget-host.publish(widget, pairs)`
(sdk/wit/widgets.wit; at most 32 pairs, keys 1-32 bytes, values up to 256; each call replaces the last). Without
the flag the host drops it (logged once). Settings' details page says the package shares.

- **The bar** reads the snapshot in that widget's status slot (`slot.widget` = `<package>/<widget>`, `slot.data`),
  and gets an `update` when it changes. Only a confined bar: any other bar sees the slot's status key as `widget`,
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
  the snapshot moving on, the host's size, the click to the popout, the flag off, a bar that isn't confined).

#### Drawn settings

A package draws its own settings: `"parts": { "shell": "shell.wasm", "settings": "settings.wasm" }`, a second component of the world
`settings-ui`. Where it shows: `"settingsPage": "<id>"` on a bar style (Settings > Desktop > Bar, under the list while that bar is in
use), or a `settingsPages` entry with `"from": "settings.wasm"` (a page of its own in Settings). The id comes to `page`'s constructor.

- **The page** (`settings-page.wit`): asked its height at a width before each paint (at most 6000 px), painted on a card of Settings',
  with all of `draw` and `controls`. Text fields work, with input methods. The pointer is told of presses only: hovering is the controls' own.
- **What it has**: `settings` (its own, shared with the bar, which hears `setting-changed` within a second or so), timers, `theme`, and
  **`bar-settings`**: the height and its range, whether the bar hides until needed (`floats`) and whether windows shrink to its icons, and
  setting them. The setters work only while the page is told of a click, a drag or a key.
- **What it hasn't**: storage (Settings has no pass for it), notifications; `open-url` only for a connected package, in answer to input. A
  confined package's page is told the real theme, as its bar is.
- **The host keeps** the list of bars, permissions and the way back. A page that fails to load, stops or takes over 250 ms in a call is
  ended, and Settings' rows stand in its place with the reason. Code of a bar not in use never runs there.
- **Building**: the part is a crate of its own in `<crate>/settings` (WIT `../wit`); `sdk/scripts/build-app.sh` builds both.
- Host side: `tools/settings/plugin_ui.*`, `App::plugUi` (pages/packages.cpp). Samples: `packages/maclike/settings`,
  `packages/tidebar/settings`, `sdk/examples/bar-starter/settings`. Test: `scripts/probe/settings_bar_pages.sh`.

#### Bars in two parts

`"sealed": { "layout": true, "strip": 30 }` on a bottom bar adds a second part of the same bar along the top of the screen (20 to 48 px).

- **One surface.** It is `strip` + the bar's thickness high. Its first `strip` px are shown along the top, the rest at the bottom.
  Slots, placements, the pointer and the paint all use that one space, so nothing else in the interface changes. A slot placed
  across the line is moved to the part its middle is in.
- **The strip** has no glass and no shadow: what the plugin draws lies on the wallpaper. It stays over a maximized window, which
  ends below it (`Interface::coverBox`), and goes only for a full-screen one.
- **The bottom part** is a dock: its glass, rim and shadow are only inside the outline given to `window-motion.draw-glass` while the
  bar itself is painted (none given: none drawn), and beside it clicks reach the desktop. It hides over a maximized window as any
  plugin bar. It may be 43 to 88 px high.
- **Its glass** is always what is really under it (`MS_MATERIAL_LIVE`: at rest it is blurred once), and none at all once it is out of
  sight. A window carried or on its way into the bar is under it too (`Fx::ui_z` in the core's render/mod.rs).
- **Headroom**: `"headroom": 40` (0 to 96 px) puts that much of the surface between the strip and the dock, for icons that grow out of it.
  It keeps no room, and a click there reaches the window under it but where a slot is placed: place the grown icon's slot up to its
  top while the pointer is on it, and back at rest. What opens from a slot, or lands on it, goes by its part on the dock.
- **Room**: both parts are kept off the tiles (`BarStyleSpec::strip`, `styleStripPx()`). Popouts are free cards: under the strip at
  its right end, or over the dock by their button.
- **Settings of its own beside the bar's**: `"settings": ["magnification"]` in `sealed` (any bar style, 4 at most) names switches, or numbers
  with a range, of the package's `settings`; Settings > Desktop shows them under the bar's height while it is in use, unless
  the bar has a page of its own ("Drawn settings"). The plugin
  reads them with `settings.get` and hears `setting-changed`, as any.
- Host side: `WasmBarView::strip`, `headroom`, `dockRects`, `toBar`, `onScreen`, `placeStrip`, `setDockGlass` (ext_bar.cpp).
- **Sample: Mac-like** (`packages/maclike`, `dev.example.maclike`, preinstalled, off until allowed). Test: `scripts/probe/plugin_maclike.sh`
  (`DARK=1`, `ONLY="look act cover host float summon carry settings media dock hide"`).

#### Bars that float

`"sealed": { "layout": true, "floats": true }`: the person may let the bar hide until it is needed (Settings > Desktop, "Hide until
needed"; off to begin with, kept as `float` on the shell_layout.conf line; `SET_BAR_STYLE_FLOAT 0|1`, `msg plugin barstyle float on|off`).
The plugin does nothing for it and isn't told.

- **Room**: none is kept for it (`barFloats()`, `applyReservedArea`); a strip still keeps its own.
- **It comes out** for the pointer at its edge, and while windows are on the move (`BarModel::summoned`): a workspace swipe, Alt+Tab, a
  window carried, any drag and drop (`dnd_changed` in the ABI: a client's too, from its start), the overview, a minimize on its way
  into it. After those it stays 0.9 s. The start panel holds it out; a popout of the strip doesn't bring it. Never over a
  full-screen window.
- **A drag held on for 4 s** with no other workspace come to wants what is under the bar, not its icons: it goes, wherever the
  pointer is, and comes back when the pointer reaches the edge anew, for 4 s more. Another workspace starts it over; a popout the
  drag opened stays (`WasmBarView::dragSync`, `BarModel::dragging`).
- **Beside its outline** is the window under it: clicks, drops and the pointer leaving go by the pill, not the band.
- **Its glass** is live (`MS_MATERIAL_LIVE`) until it is out of sight, then none.
- **Away**, its icons take no drags (`BarView::away`, `iconWorkspaceAt`).
- Host side: `WasmBarView::hides`, `updateReveal`, `dockBox` (ext_bar.cpp).

#### Bars that show the app's menus

A bar that draws its content may show the focused app's menu titles, with `"menus.read"` (observes, so confined):

- **`bar-layout.menus(bar)`**: the titles, `app` (the app's name, always there and first), `menu`..., `more` last. `place` them as slots
  (they aren't in `slots`), draw their `label`, lit when `hovered`, `pressed` or `open`. Place as many as fit; when some don't,
  place `more` too: its menu has the rest.
- **With `menus.read` alone the plugin knows the names only.** What is in a menu, and what is picked, stays with the host, which draws
  the menu under the title and runs it: a click, a pass over another title while one is open, arrows, Escape. The app's name has New Window,
  Minimize, Close Window and Quit; with no app in front, Overview and Settings.
- **The bar draws the menus too** with `"menus.control"` (a permission of its own: menus name files, tabs and folders; it confines) and
  `"popouts": {"app-menu": {"width": 460, "height": 860}}`, the most one may take. Its popout `bar:app-menu:<title>` hangs from the title's left
  end; `system.read("app-menu")` is what is in the open menu, no other, and nothing once it is closed (512 entries, the menu's own first).
  `system.act`: `app-menu` picks (the menu closes, then it is run), `app-menu-open` and `app-menu-leave` say a submenu is gone into and left (an
  app may fill it only then, and closes its own with it). `fit-popout` gives the size: the first paint is done before anything shows,
  so there is no jump. With `"glide": 240` (ms, 600 at most; none: at once) the card's glass moves on to the next title's place and size, one text
  fading into the other, as it does when a submenu or more entries change its size (`Popout::glide`). The host opens it, takes a pass over the next title there (at once, no `popoutMotion`), and Left and Right when
  the plugin's `key` returns false. Without either, all as above. Code: `stripOwn_`, `stripSystemRead`, `stripSystemAct`.
- **Where they come from**: the menu made for the corner's pill and the palette (`services/app_menu.*`; Settings > Automation > App
  menus sets each app's mode). Exported menus (dbusmenu) come by themselves. An app without them has its controls
  read 0.6 s after it got the focus, and again as the pointer comes to a title (3 s apart at most). A browser with no exported menu is
  read only then, as reading makes it keep a tree of its pages. A window's titles are remembered, so they are up at once when it is
  back in front.
- While such a bar has its titles up, the corner's menu pill stays away.
- **A pick in an app that draws its menus in its page** (Electron): its own menu is still open as our card goes, so the pointer is kept off
  the window for 0.4 s (`stripShield`), or it would pass over the app's menu bar and open the menu beside.
- Host side: `glue/strip_menu_glue.cpp`, the menu `shell_ui/bar/tray_menu.*` (`asMenuBar`); `msg plugin skiabar menus` prints titles and rows.
- **Sample**: Mac-like (`packages/maclike/src/apps.rs`, `Menu`). Test: `scripts/probe/plugin_maclike_menus.sh` (Nautilus, Chrome, VS Code, Calc; `HOSTED=1`: the
  host's menus).

#### Bars that show what plays

A bar that draws its content may show the song that plays, with `"media.read"` (observes, so confined):

- **Status slot `media`**: there while something plays or was paused last. Place it where the song is drawn, as wide as it is; a click
  opens the media popout under it (the bar's own if `popouts` has one, else the host's; `open` in `looks` while it is up). On a strip the
  popout is centred under the song and its buttons.
- **`"sealed": {"layout": true, "drawsContent": true, "mediaButtons": true}`** adds the slots `media-previous`, `media-play` and `media-next`.
  The host runs their clicks: a bar can't act on a player by itself.
- **The song itself**: `system.read("players")` (the one with `active`), its picture `system.cover(id)` when the `cover` field changes; read
  again on `setting-changed("system:players")`. Compare before drawing: that also comes for things a bar doesn't show.
- Without `mediaButtons` nothing is added but `media`. A bar without the permission, or whose popouts lack `media`, is told nothing.
- **Sample**: Mac-like: in the strip's middle, moved over by a long menu, then only the cover and one button, then nothing.
  Tests: `scripts/probe/plugin_maclike.sh` (`ONLY=media`), `plugin_maclike_menus.sh` (`ONLY=calc`).

#### Bars that draw their content

A laid-out bar with `desktop.read` granted (so a confined one) may draw what is in its slots too, in its own look:
`"sealed": {"layout": true, "drawsContent": true}`. The host then draws nothing on the bar.

- **`draws-content(bar)`**: whether it does now. False when `desktop.read` was not given or was taken back: the
  host draws the slots, as in any laid-out bar, and the plugin should paint only its band.
- **`looks(bar)`**: how each slot is: the glyph's name, the clock's text (`label`), a status icon's own colour (only
  when it isn't the plain ink), hovered, pressed, open, on the workspace on screen. `update` comes when any changes.
- **`draw-slot(bar, canvas, handle, rect, tint)`**: the slot's picture inside `paint`, any size: an app's or tray
  program's icon, a glyph in `tint`. Refused outside the bar's own paint, and in a frame's.
  A tray icon that couldn't be seen (white on a light ground, black on a dark one) comes on a rounded plate of the theme's
  primary, within the rect. `tint` says what the ground is: light ink is taken to stand on a dark one, whatever the theme (a
  strip on the wallpaper); without a tint the theme says it. Nothing for the plugin to do, and it isn't told.
- **What stays the host's**: every click, menu, popout and minimize target, at the rects given to `place`. Give `place` the
  final rects at once and animate only the drawing.
- **Sample: Tidebar** (`packages/tidebar`, `dev.example.tidebar`, preinstalled, off until allowed): everything on it is laid
  out, shaped and animated by egui ("UI libraries"): the tide, a capsule per workspace, the focused app's title, marks,
  the clock, the weather from a feed; it paints the launcher's and widgets' frames too. A title in a script egui's fonts lack
  is drawn with the host's text. At rest it asks for no frame. Test: `scripts/probe/plugin_tidebar.sh` (its `state` command
  reports the layout and the frames' cost; `DARK=1`).
- **An update that asks for more**: nothing new is granted by it. Settings > Desktop's row for such a style says
  "Allow..." and opens the plugin's consent card.

#### Bars that draw their popouts

A bar that draws its content may draw its popouts and menus too, in the built-in ones' place:

```json
"permissions": ["desktop.read", "system.read", "media.read", "calendar.read", "system.control",
                "apps.read", "apps.control", "notifications.read"],
"sealed": { "layout": true, "drawsContent": true,
            "popouts": { "control": { "width": 380, "height": 560 }, "calendar": {}, "media": {},
                         "launcher": {}, "notifications": {},
                         "menu": { "width": 320, "height": 520, "header": 84, "strip": 66, "row": 40 } } }
```

- **What is drawn**: the bar's `bar-widget.popout` with the id `bar:control:<tab>` (`overview`, `audio`, `wifi`, `bluetooth`,
  `battery`, `tailscale`: the icon clicked), `bar:calendar`, `bar:media`, `bar:launcher`, `bar:notifications` or
  `bar:menu:<key>` (a right click on an app, a pin or the home button; a tray icon's menu). The frame, place, opening and closing are the
  host's (200-720 by 120-900). With `media` a status slot named `media` comes while something plays.
- **A menu's height** is the host's sum, from what the manifest says its parts take: `header`, `strip` (only with window
  actions), `row` for each item, 9 for a separator, `height` at most. It is resized when the items change.
- **Any other popout's height** is the manifest's until the plugin says less: `bar-layout.fit-popout(popout, width, height)` from its
  paint (160 by 120 px to the manifest's size, a width of 0 leaves it; not for `menu`). It keeps its place by its button. The surface has the manifest's
  size from the first paint on, not yet in `popout`'s constructor; a list is laid out in that most, not in what was last asked for.
- **On a bar in two parts** a strip's popouts hang under their button, the dock's stand over theirs; a card with no room under
  its button goes over it (`frame::cardPlace`).
- **What it reads**: `system.read(part)` (sdk/wit/system.wit; fields: sdk/docs/apps.md "System popouts"), again when
  `setting-changed` says `system:<part>`; `system.cover(player)` is a picture, never a URL. Ids are salted per run of the
  interface layer: no address, access point or bus name gets out.
- **What it does**: `system.act(action, target, value)`, a fixed list, only as the answer to the person's own press, drag,
  scroll or key in that popout (500 ms, one act per input, two kept at most: `Instance::allowAct`/`takeAct`), done after the
  call returns. No passwords: a new secured network, pairing and the like open Settings.
- **Permissions**: `system.read`, `media.read`, `calendar.read`, `system.control`, `apps.read`, `apps.control`,
  `notifications.read`; all need a confined package. The launcher needs both of the apps', a menu `apps.control`, the
  notifications `notifications.read` and `system.control`. A
  popout whose permissions aren't all given is the built-in one's, so an update that adds popouts changes nothing until
  the person allows it.
- **Stays built in**: the notifications' banners, the clipboard, and every card that asks for a password or a permission.
- **A swipe** opens or closes a plugin's launcher at once; only the built-in one follows the fingers.
- **Code**: `ext/ext_system.*` (who may, the action table), `glue/system_glue.cpp` (the data, the acts, `barPluginPopout`),
  `glue/bar_menu_glue.cpp` (what a menu holds and does; opening).
- **Sample: Tidebar** (`packages/tidebar/src/popouts.rs`, `popouts/desk.rs`), all egui. Tests: `scripts/probe/plugin_tidebar_popouts.sh`
  (`DARK=1`, `ONLY=control|media`): a private sound server, a made-up player, calendar and backlight;
  `scripts/probe/plugin_tidebar_desk.sh` (`ONLY=launcher|sheet|menus|notes`): made-up apps, a window, a tray icon, notifications.
- **Sample: Mac-like** (`packages/maclike/src`: `panels.rs`, `apps.rs`, `popouts.rs`, `flight.rs`), small cards fitted to what is in them, a
  launcher over the dock, windows drawn into it ("Bars that animate windows"). Test: `scripts/probe/plugin_maclike_popouts.sh`
  (`DARK=1`, `ONLY="control panels launcher menus notes motion"`).

#### Bars that animate windows

A bar that draws its content may draw windows on their way into it and back, in place of the host's own flights:

```json
"permissions": ["desktop.read", "windows.animate"],
"sealed": { "layout": true, "drawsContent": true, "windowMotion": { "minimize": 460, "restore": 440 } }
```

The glass of the bars shows the flight too: the host blurs the window's picture once and bends that copy through the
same mesh `draw-window` was given. Nothing for the bar to do; what else it draws in a flight isn't in the glass.

- **How** (WIT `window-motion`): while a window flies, the bar's own `paint` is called once a frame with a canvas over the way it
  takes, over the windows and the bar. `flying(bar)` answers then (else none): the window's box, its slot on the bar, both in that canvas's px, the
  app id, `minimizing`, and `progress`, 0 to 1, even in time. `draw-icon` draws the app's icon.
- **The picture**: `draw-window(bar, canvas, vertices, indices, alpha)` draws the window's picture as a mesh, as
  `draw-mesh` does an image: bent, tinted, faded, with its own transparency and round corners. It never becomes an `image`,
  and is refused on any canvas but that paint's, so no pixel of it can be read.
- **What stays the host's**: when it starts, the clock (120-900 ms), landing, and the window itself, hidden meanwhile. At
  progress 0 of a minimize and 1 of a restore the picture should stand exactly at `window-rect`; at the other end the slot already
  shows the app. Both rects may change on the way (the tiler makes room, the bar moves its slots).
- **Glass on the way**: `draw-glass(bar, canvas, outline, alpha)` gives the shape's edge as a closed line of points (512 at
  most, close together where it bends), anew each paint. The host fits it to arcs and lines and the core draws its own glass
  in it: the blur, the lens along the edge, the rim, the shadow, as the window or popout has at rest (an opaque window: rim and
  shadow). A `draw-window` after it lies in that glass: cut to the outline, faded with it, the edge's light over it, so nothing
  changes when it lands; let the mesh reach a pixel or two past the outline, with no soft edge of its own. All else is drawn above
  both. The plugin declares a shape; what is behind it it never sees. (Two canvases: `Flying::body` holds `inside`, the flight's
  own `over`.)
- **Glass of your own making**: `popout-look(bar, look, tint)` says what the bar's own popouts, launcher and menus are made of at rest
  (say it as the bar is painted and when it changes; it goes for the next one that opens; none: the theme's): the lens along the edge, how far it parts
  the colours, the light on the edge, less blur, brightness and saturation, and how much of the card's colour lies over it. `flight-look(bar, look)` says
  another for this paint of one on its way: a thick clear drop that settles, say; end on the one at rest. The host clamps every value, so text stays
  readable, and draws it: no shader of a plugin's ever runs, and nothing behind it is seen. Mac-like does both, with a switch on its page
  (`packages/maclike/src/flight.rs`). Test: `scripts/probe/menu_glass.sh`.
- **Popouts, the launcher and menus too**: `"popoutMotion": {"open": 400, "close": 340}` (120-900 ms; with `drawsContent`, no
  permission of its own). While one comes out of its button or goes back, `flying` answers with an empty `app-id`; `minimizing`
  is closing, `window-rect` the card, `tile` the button, and `draw-window` draws the card's live picture. The card takes the pointer and keys
  from the first frame; closed on the way out it turns round where it is. Any plugin's popout from that bar goes the same way,
  and so do the host's clipboard card and an app's popout window opened from a bar button (the scratchpad: its live picture
  out, the core's closing picture back; `WindowFlight::asPopout`, `appPour` in roles/window_motion.cpp). A bar widget overrides
  it with `"motion"`: `"bar"` (default), `"host"` (the host's own opening, whatever the bar) or `"none"` (there at once: it animates
  its own content); for an opener, the app window it opens. The screenshot menu keeps its own, as all do when a paint fails or is
  slow. Code: `Host::pour` and `PourSource` in `ext/ext_host.*`, `WasmBarView::flightBody`. Test:
  `scripts/probe/plugin_tidebar_pour.sh` (`DARK=1`, `ONLY=look|round|host`).
- **The host's own flights instead**: when the person wants them (Settings > Desktop, "Shrink windows to their icon", under the style in use; off to
  begin with, `shrink` on the shell_layout.conf line, kept whatever the bar; `SET_BAR_STYLE_SHRINK 0|1`, `msg plugin barstyle shrink
  on|off`; the plugin isn't told); without the permission; for a full screen window, one with a server-side frame, one on another
  monitor, one hidden from screen capture, in the overview; when a paint traps or passes the deadline (the window lands at once);
  and after three frames in a row over 12 ms of the plugin's own time (in its log), until the style is built again.
- **Code**: `flightStart`/`flightTick` in `roles/window_motion.cpp`, `barFlight` in `glue/bar_menu_glue.cpp`, `WasmBarView::flight*`
  in `ext/ext_bar.cpp`.
- **Sample: Tidebar** (`packages/tidebar/src/flight.rs`): the window pours into its place. Test:
  `scripts/probe/plugin_tidebar_motion.sh` (`DARK=1`, `ONLY=look|round|faults`).

#### Frames: the launcher and widget outlines

A sealed bar style may also paint the look of the launcher and of widgets' outlines: `"sealed": {"frames":
["launcher", "popout", "card"]}`. The host keeps drawing everything inside them (the launcher's apps, search and
tabs; a widget's content; the card chrome), so a frame learns nothing a bar doesn't.

- **How**: the bar's own `paint` export paints them too. During a paint, `bar-layout.painting(bar)` says what for
  (`bar`, `launcher`, `popout`, `card`); `canvas.extent` is that frame's size, `surface.extent` stays the bar's.
  Components that never ask paint only the bar (and a style that lists no frames is never asked).
- **When**: only together with the bar's own picture (each time the host re-records it: an `update`, an
  `invalidate`), never when a launcher or widget opens; so the style can't time anyone's use of them. A confined
  bar's, which has nobody to tell and may animate, only when the theme or its size changes.
- **Sizes**: the launcher at its own size (400 x 444, `ui::kLauncherFrameW/H`); popouts and cards once at a
  canonical 240 x 240, rasterized at 2x and drawn nine-sliced (64 px corners kept), so a frame's size says nothing
  about which widget opened.
- **Where**: `shell_ui/base/frame_style.*` (libs/ui): `setFramePainter`, `drawStyledFrame`. The style in force (a sealed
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
  compiler could only spoil its own entry. Limits: 32 MiB of wasm, 60 s, 2 GiB for the folder (the least recently used go first).
- **Reading** (`swr_set_compiled_dir`: stillwater-app, the lock's view, autocorrect, Files, Settings, and the interface where it is
  a process of its own): the folder and the file must belong to one account that
  isn't this one, writable by it alone. A missing, damaged or foreign entry means compiling in memory, as without the
  service.
- **When:** the interface layer runs `stillwater-app --precompile` at the start and when a plugin is enabled or updated.
  It asks for every part of every enabled package. An app that found nothing compiled asks for the next time.
- **Shell parts** (bar, popouts, palette groups) come from the folder too, as the interface is the person's own process. With
  `interface=core` they don't: the compositor loads no native code from a cache. What isn't there (the first start after an
  update) is compiled in memory on a background thread (`swr_precompile`); `pkg enable` over the IPC waits for it.
- **Memory:** compiling two egui bars (4 MB of wasm each) leaves some 440 MB of freed memory in the C library's heaps. So the
  runtime gives it back after each compile (`compile_here`), which still leaves about 150 MB: the folder is what saves it.
- **Bars not in use sleep:** a package with bars and commands alone (no widgets, events, rules, palette, feeds or permission
  that reaches out) is known to the registry, but its code is loaded only once one of its bars is chosen or a command is run
  (`Host::Impl::sleeps`, `wake`), and dropped 10 s after its bar went out of use, its stash kept. `msg plugin pkg list`: "asleep".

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
- `stillwater-core msg plugin pkg list | enable <id> | disable <id> | reload <id> | info <id> | log <id> | rules | popout [close] | run <id>/<cmd> [args]`.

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
    - The enabled list and the settings files are watched. An edit made elsewhere is a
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
  - Pages with `from: "settings.wasm"` are drawn by the plugin ("Drawn settings"); if that fails, its schema settings and why.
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

- An app's own protocol, or a server only the person knows: "Sockets" below.
- The manifest lists hosts: `"net": ["api.example.com", "*.cdn.example.com", "lan:music.example.com"]`;
  the consent card shows them. HTTPS only; plain HTTP only for hosts on the local network.
- `http.request(method, url, headers, body) -> request-id`; the answer comes to the exported
  `plugin.http-done(id, response)`, so the app's loop never blocks. The host runs it on a worker
  thread (libcurl), checks every redirect against the list, and caps size and time.
- Media streams don't go through the plugin: a URL on the list can be handed to playback directly. With the network service
  (docs/network.md) every redirect and playlist segment must be on the list too, and `stillwater-app` can't connect by itself.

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
- Video (`video.wit`, `tools/app-host/video.cpp`): the stream plays in the system's video
  player (below) through org.myshell.Player, and that player is the stream's MPRIS
  (`libs/services/services/player_bus.*`, on its bus thread: `org.mpris.MediaPlayer2.stillwater_video`,
  Identity/DesktopEntry from Open's `identity`/`appId`, Metadata from Open/SetInfo/SetNeighbours'
  current, Position moving on from the last snapshot, Seeked on any jump; controls come back as
  requests marked `mpris`, so they steer the stream whoever owns it; Stop tells the owner `Closed
  "user"`; Next/Previous only with SetNeighbours). An owner that has its own MPRIS passes Open's
  `mprisName`, and the player publishes none.
- **The system's video player** is a package too, one of the system's own: `packages/player`
  (`dev.stillwater.player`), run by `stillwater-app` in a process of its own. D-Bus starts it for the first
  Open (`org.myshell.Player.service`); it ends about 10 s after the last stream
  (`STILLWATER_PLAYER_IDLE_S`). The two halves:
  - `tools/app-host/player.*` (native) holds what a package must not have: the stream's address, headers and
    cookies, mpv, the storyboards, the proxy each app's Open brings, the D-Bus service.
  - The package (WASM) draws the picture (`player.draw-picture`) and every control, and says what a press
    does. Its interface is `sdk/wit/player.wit`; what changes it hears as `setting-changed`
    (`player:open`, `player:film`, `player:status`).
  - Only a system package whose app's first window is `"layer": "video"` is the player. To anyone else every
    call of the interface fails, and the layer means nothing.
  - The shell only places the window (roles/pip.cpp `films_`): the shape is the window's minimum size, it
    never takes the keyboard except in full screen (`MS_INPUT_KEYLESS`), and an interface reload doesn't
    touch what plays. When the player dies the app hears `Closed "crashed"`; the next Open starts another.
  - Turned off in Settings, there is no player: apps are told that the stream failed.
  - Test: `scripts/probe/video_player.sh`.
- `msg plugin pip` lists the films and pictures-in-picture on screen.
- Example and test: `packages/music` (below), `scripts/probe/plugin_music.sh`.

**Montage** (interface `montage`, permission `media`, standalone apps; `sdk/wit/montage.wit`): editing video and sound

- A picture (PNG, JPEG, WebP, BMP by its first bytes) is a source too (`info.still`): decoded by Skia, turned by its EXIF, at most
  3840 px, handed to ffmpeg and mpv as a PNG in memory; the graph repeats its one frame for the clip's length.
- The app describes a `timeline` (sections of clips with crops, effects, gaps and blends; sounds laid over them). It never
  names a filter or a codec. `tools/app-host/montage_graph.*` checks every number and makes one libavfilter graph of it, used
  twice: by mpv for the preview (`lavfi-complex`) and by `ffmpeg` for the saved file, so what plays is what's saved.
- `open(file)` holds a descriptor; ffprobe says what it is. `still` and `peaks` run ffmpeg on up to three threads. The preview
  is drawn into textures by mpv in the app's process and handed out as `frame()`. mpv can't seek files cut differently to one
  time, so a seek in a timeline compiles the graph again from there and loads that.
- `save` writes a new file (never over one) in a granted folder or beside a handed-over file: H.264 (libx264, else openh264)
  and AAC in MP4 or Matroska, VP9 and Opus in WebM. The process stays until it's done; a cancelled or failed one is removed.
- Strange files: only containers that name no other file (`kFormats`). mpv needs an EDL for the cuts, and with that would take
  any list of files for what it says, whatever its name. So it opens nothing but `swfile://<n>` (`Player::serveFiles` in
  `libs/video`), which reads our descriptor and refuses text on the very bytes mpv gets. Don't hand mpv a path here.
- Needs `ffmpeg`, `ffprobe` and libmpv on the machine. FFmpeg 8.1 hangs on an endless `apad` beside a `split`: give it `whole_dur`.
- Tests: `montage_graph_test`, `serve_files_test`, `scripts/probe/plugin_videoedit.sh`.

**Order of work**

1. Folders: the manifest field, the picker in `stillwater-app`, plugins.json grants, the `files`
   interface (runtime marshalling, C++ checks), Settings' Folders section, a probe.
2. Network: the `net` list on the consent card, `http` on a worker thread.
3. Playback: `media` on libmpv, MPRIS, the process outliving its windows while it plays.
4. A small player app package that uses all three, as the test and the example.
5. Later: files providers in the picker (below), a consent prompt per permission at first use.

### Sockets

(interface `sockets`, permission `sockets`; built, apps only: `sdk/wit/sockets.wit`, `tools/app-host/{sockets,endpoint_card}.{hpp,cpp}`, the
rules in `libs/plugins` (`EndpointDecl`, `EnabledList::endpoint`), probe `scripts/probe/plugin_sockets.sh`, sample `sdk/examples/mqtt`)

An app that speaks its own protocol over TCP: MQTT, SMB, IMAP. **The system knows no protocol; it decides only where to.** The manifest
names each server as an endpoint:

```json
"permissions": ["sockets"],
"endpoints": [
  { "id": "cloud", "address": "mqtt.example.com:8883", "tls": true },
  { "id": "broker", "title": "MQTT broker", "ask": true, "port": 1883, "find": "_mqtt._tcp" }
]
```

- **`address`**: known. The consent card and the installer show it, and turning the package on approves it. `lan:` before it: a public name
  that may lead to the local network, as in `net`. No wildcards, always a port. At most 16 endpoints.
- **`ask`**: the person's own. `sockets.ask(id)` opens the host's card (`EndpointCard`, a window of `stillwater-app`'s, as the folder picker is);
  they type a name or address. It may be on their network or the internet, whatever its name, but an internet name that
  leads to this computer is refused; `localhost` typed as such isn't. The card warns when the name isn't a local one and there is no `tls`.
- **`find`** (with `ask`): what such a server announces itself as on the local network (mDNS/DNS-SD; one type, or a list of at most 4). The card
  lists those it finds, and the app gets the one picked, never the list (docs/network.md "Finding devices").
- Approved ones are in plugins.json: `"endpoints": {"broker": {"address": "nas.local:1883", "tls": false}}`. An update with another address
  or another `tls` isn't approved by that: a known one waits until the package is turned on again, one that asks is asked again.
- **`tls`**: the host does it (curl) and checks the certificate against the system's. A server with a certificate of its own making is refused:
  its authority has to be the system's too, or the app brings its own TLS over an endpoint without `tls`.
- Settings > Plugins > the package has a Servers section, with Forget for the person's own. Forgetting or changing one ends its connections and
  tells the app (`setting-changed("endpoint:<id>", ...)`).
- `connect` returns an id; all else comes as `setting-changed("socket:<id>", boolean(open))`, then `read`, `write`, `status`. A thread and a curl
  handle that only connects (`CURLOPT_CONNECT_ONLY`) for each; 1 MiB waits each way; 16 at a time. `close` lets what was written go out first.
- It is a way out (`kPermExits`): such a package can't see the desktop.
- For the broker it is the rule `tcp://host:port` (`NetRule::tcp`), `lan:tcp://...` for the person's own.
- `sdk/rust/stillwater-sockets` makes a socket an `std::io` stream, for a protocol crate that takes one.
- Not yet: accepting connections, UDP, one app's share as a place in Files.

## Connected and confined packages (design)

Built so far: step 1 below (the two classes, `desktop.read`, the Private label), with the bar as its first user
("Confined bars" above), packages' feeds, and the other observing scopes with `system.act` ("Bars that draw their
popouts").

- `classConflict(manifest)` (libs/plugins/plugins/package.cpp) names both sides of a refused manifest. `discover()`
  makes it the package's error, so nothing runs it; `image::pack`, `claim` and `install` refuse it.
- `confined(pkg)`: a third party's usable package with an observing scope (`kPermObserve`; ways out: `kPermExits`).

**The rule: a third party's package either sees the desktop or has a way out, never both.**

| | Connected | Confined |
|---|---|---|
| For example | Watchlist, music, cloud storage, a weather widget | bars, docks, window switchers, tilers |
| Parts | any | shell only |
| May have | network, files, mounts, media playback, notifications, launches, links | the observing scopes, `wm.manage`, `wm.rules` |
| Sees the desktop | never | what its scopes name |
| Adds to the shell | bar buttons, palette entries, widgets | bars and other surfaces |
| Feeds | publishes | reads |
| Runs in the background | its app part, with `background` | no app part |

- **The class is derived, not declared.** Asking for any observing scope (below) makes a package confined. One that
  asks for a way out too is an invalid manifest: not installed, not run, and the error names both sides. There is no
  warning to click through. An update can't change class quietly: it goes through the same check.
- **Observing the desktop is what confines, not having a shell part.** The scratchpad and Watchlist have shell parts
  that only add a button or palette entries; they stay connected. A package that asks for neither side keeps what it
  has now (blinded theme, sealed bar).
- **System packages** are exempt, as they are from sealing. Preinstalled ones aren't: they run as a third party's.
- **What it rules out**, on purpose: a third party's tool that uploads which apps were used. It can keep its figures
  on the machine. If that isn't enough, a host "Export..." button that the person clicks could come later.

### Observing scopes

Separate, so that a bar showing the weather needn't know window titles:

| Scope | Gives |
|---|---|
| `desktop.read` | running apps, window titles, workspaces, focus (`wm.read` still works as its older name) |
| `system.read` | sound, network, Bluetooth, battery, brightness and Tailscale, with names |
| `media.read` | what plays: title, artist, cover, position, state, what is next. Not the `media` permission, which plays |
| `calendar.read` | the calendar's events |
| `apps.read` | every installed app: names, icons, pinned, running, how often opened (confined shell parts only) |
| `apps.control` | opens apps, and holds and does what the menus of apps, windows and tray icons do; only as the answer to a click or key |
| `notifications.read` | the notifications in the list: who, what, their pictures (confined shell parts only) |
| `windows.animate` | draws windows as they minimize and come back, with pictures it can't read (confined bars only) |
| `menus.read` | the names of the focused app's menus, not what is in them (confined bars only) |
| `menus.control` | what is in the one the person opened, and picking from it: only as the answer to a click or a key (confined bars only) |
| `feeds.read` | other packages' published feeds |

One consent card covers them all, with one line above: **"Private: it can see what is listed here, and has no way to
send it anywhere by itself."** Settings' details page shows the same **Private** label. Connected packages get no
label, only their permission list. A scope the person takes back reads as empty; the package stays confined, as the
class comes from the manifest and not from the grants.

### What confined means

One-way information flow: data comes in, nothing goes out.

- **Refused**: network, files, mounts, media playback, launches, notifications and OSDs, `open-url` (which needs no
  permission elsewhere), the clipboard, publishing feeds. The permissions are masked before the runtime is given
  them, (`cfg.permissions`), and the interface layer refuses the calls that have no bit.
- **No other part**: app, files and IME parts have exits of their own, and every part shares the package's
  storage (`plugin-data/<id>`). A settings part is allowed: Settings gives it no storage and no notifications, and refuses its
  `open-url` ("Drawn settings"). Schema settings pages are the host's.
- **Kept**: its own storage, settings and log lines, which stay on the machine. Granted folders already refuse hidden
  paths (`hiddenRel`), so a connected package can't read them.
- **The real theme** instead of the reference palette.

### Feeds

Built. `shareWithBars` made general: a connected package publishes, confined ones with `feeds.read` read
(`sdk/wit/feeds.wit`, imported by the shell world: `publish(kind, data)`, `read()`).

- **Publishing**: the manifest lists the kinds (`"publishes": ["weather"]`, 8 at most, `[a-z0-9-]`; `system` and `media`
  are the host's). Each call replaces that kind's last snapshot (32 pairs, keys 1-32 bytes, values up to 256; none: it is
  withdrawn). Only a shell part has the call. A listed kind is a way out in `classConflict`, so a reader can't publish.
- **Schemas** (`checkFeed` in libs/plugins/plugins/feeds.cpp, so any weather package works with any reader): `weather`
  needs `condition` (clear, partly-cloudy, cloudy, fog, drizzle, rain, sleet, snow, thunderstorm, wind, unknown) and
  `temperature` (Celsius); optional `feels-like`, `high`, `low`, `humidity` and `precipitation` (percent), `night`
  (true/false), `place` (64 bytes), `observed` (seconds since the epoch). A bad required field drops the snapshot and the
  last good one stays; other bad or unknown fields are left out; both are said once in the publisher's log. Other kinds
  pass unchecked.
- **Reading**: every enabled package's feeds with who published each (`source`, `name`, `published`).
  `setting-changed("feed:<kind>")` when the data changes, comes or goes (its package turned off).
- **One way**: `publish` returns nothing whatever happens, and readers are told on a later turn (`runDeferred`), so a
  publisher can't time them. `msg plugin pkg info` shows which kinds are published, never the values.
- C side: `swr_host.feeds` (`SWR_FEEDS_PUBLISH/READ`), `cbFeeds` in ext_host.cpp (`Instance::feeds`, `appFeeds`), `App::feedsCall`.
- `shareWithBars` keeps working, as a feed only bars read. Samples: Tidegauge and Weathervane publish, Driftdock reads. Tests:
  `plugin_package_test` (testFeeds), `scripts/probe/plugin_feeds.sh`.
- **From an app part** (the usual one: it has `http`, the shell world doesn't): `stillwater-app` checks the snapshot
  and writes `$XDG_RUNTIME_DIR/stillwater/feeds/<package>.json`; the interface layer reads it within a second and checks
  it again (`readAppFeeds`, `syncAppFeeds`). It outlives the process, not the session or the package's being on. With the
  same kind from both parts, the newest counts. Reading from an app part gives nothing. To refresh by itself: "Background
  apps" below.
- The host's own readings (`system.read`, `media.read`...) come by `system.read(part)` instead, under their own scopes.
  A cover is handed over as a decoded picture, never as its URL.

### Actions

An action can carry a message: MPRIS `OpenUri` makes a player fetch any URL, and launching or closing apps in a
pattern can be seen by others.

- **Only as the answer to the person.** A confined package draws its own controls and asks with `system.act`: a fixed
  list, one act per real press, drag, scroll or key in its popout, to things named by salted ids ("Bars that draw their
  popouts"). `OpenUri` is never offered, nor any text of the plugin's own.
- **The host draws those that lose something**, so they can't be dressed up as something else: stopping a program
  (`barMenuAsk`: our card names it and asks, whatever was clicked), and logging out, restarting and shutting down (`power-menu`
  only opens the power menu). Closing a window is a request its program may answer with "save?", so a menu's Close isn't asked.
- **Settings timers are shown and ended, never started**: the `timers` part (`system.read`) lists the running ones, `timer-cancel`
  ends one (its setting goes back, as the palette's End now). Starting one is the command palette's: a bar doesn't need it.
  (`extSystemParts`/`extSystemAct` in glue/system_glue.cpp; told again from `timersChanged`.) A laid-out bar also gets the desktop's
  Home as an app slot with no window (`Cell::home`, `WasmBarView::homeTile`).
- **Window management** (`wm.manage`, `wm.rules`) stays callable, as a tiler can't wait for a click each time. Closing
  windows stays in it on purpose, for confined packages too. It is a request, which the
  program may answer with "save?".

### Lock screens

They were plugins once and are themes now: a JSON file, no code (docs/lock-themes.md). A package with `parts.lock` is refused.

### What is left

- A plugin chooses what it draws, so it can mislead the person, or put a control where a click is likely: a bit at a
  time, at the person's pace, in their sight.
- `wm.manage` can move windows in a pattern. Connected packages can't observe the desktop through `wm`, but an app may
  notice its own window's size or focus change.

So the promise is "no way to send data by itself", not "cannot leak".

### What changes for packages

- `wm.read` with any way out is no longer valid. The samples show one class each: `sdk/examples/wasm-hello` is confined
  (it lost `notify`), `sdk/examples/bar-feed` connected (it has it now).
- A package already installed that breaks the rule doesn't run, with the reason on its details page.
- Offline bars needed no permission to be told app ids and titles. Now they ask for `desktop.read`, as Driftdock does.

### Order of work

1. Done. The class: `offlineBar()` became a general check in libs/plugins, applied by `discover()`, the installer,
   Settings and `Instance`; `desktop.read`; the Private label. The bar is its first user.
2. Feeds: `publishes`, `feeds.read`, the weather schema, app parts in the background (done); then `system.read` and `media.read` (done).
3. Acts as the answer to input (done: `system.act`), with the host's own card where something is lost.
4. The lock screen: done, then taken out again; a theme now ("Lock screens", above).

Tests: manifests of both classes and every refused mix in `plugin_package_test`; a hostile confined package that tries
each way out, as `scripts/probe/plugin_layout_bar.sh` does with Driftdock's `exits`.

## Spatial sound engines

What makes an app's sound come from its window (Settings > Sound > Sound follows windows) is a package with `parts.spatial` (`sdk/wit/spatial.wit`, world `spatial`). The one
that comes with us, `packages/spatial` (`dev.stillwater.spatial`), is made of nothing another can't use. The person picks one under **Sound engine**.

```json
"parts": { "spatial": "spatial.wasm", "settings": "settings.wasm" },
"settings": [ { "key": "height", "type": "integer", "default": 70, "min": 0, "max": 100, "title": "Up and down", "unit": "%" } ],
"contributes": { "spatial": { "settingsPage": "main" } }
```

- `start({rate, output, most})`: once for each app that plays, each with an instance and memory of its own, not on the sound thread (15 s at most). `output` is `speakers` or
  `headphones`; going from one to the other is another instance, faded over. It says how many samples late its sound is, or an error (the person sees it, and the app is heard as it is).
  Only here may it ask `ears.at(azimuth, elevation)`: the installed measured ears (HRTF), at the rate in use, elevation too.
- `process(place, left, right)`: on the sound thread, up to 1024 samples. `place` is the window's sides in screens (-1..1 is the screen, `top` 1, `bottom` -1), where it will be when this is
  *heard*; `away`, how far out of sight; `minimized`. A window that fills the screen, and one that is minimized with that setting at its end, should be left exactly as it is: minimizing is how
  people get at an app's own sound.
- **Settings are the engine's.** The manifest's `settings`, drawn by Settings, or by its own page (`settingsPage`, a page of its `settings` part: "Drawn settings"), right under the list of
  engines. A change is there at once (`setting-changed`). What isn't sound stays Settings': which output, which engine, which apps.
- **It hears everything that plays**, so it is confined like an input method: no permissions, no part but `spatial` and `settings`, no storage, no network, files, clocks or stash; the consent card says so.
- **When it fails**: a trap, 30 ms for one block, or over 60 % of the time a block lasts, again and again, and it is out; the built-in engine does it, and without that plain panning
  (`tools/spatial/pan.hpp`). Settings says why. It is tried three times, and again after a minute, an update or being chosen anew.
- The host: `tools/spatial/engine.*` (loads, watches packages and settings on a thread of its own, hands ready engines to the sound thread), `swr_spatial_*` in `swr.h`. What takes a stream over, follows
  the window and lets go is the program's, never an engine's.
- To start from: `sdk/examples/spatial-starter`; in the SDK also `examples/spatial`, the built-in one's source. `stillwater-spatial --check PACKAGE_DIR` measures one (sides, height, loudness, clicks,
  delay, cost; what it says of a screen filled is the rule above), `--render PACKAGE_DIR speakers|headphones IN.wav OUT.wav [L R T B [AWAY]] [minimized] [key=value...]` is for listening.
  Tests: `scripts/probe/spatial_program.sh` (`ONLY=engine`), `spatial.sh`, `settings_spatial.sh`.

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
- **Keyboard and screen readers:** `tools/app-host/reach.*` puts the kit's `KeyNav` and `AccessWindow` over every window of
  the process: the app's, the host's own (pickers, the address card) and the installer. The host's controls and
  frame are in it by themselves; what an app draws itself by `controls.region`, `begin-group`/`end-group` and `name-control`
  (control ops 22 to 25; sdk/docs/apps.md "Keyboard and screen readers" is the authors' side). A region is hit only
  while the window is read or gone through by keyboard, and its press goes to the app's `pointer`; the frame's parts
  are areas (`Ui::area`): what lies in one and is in no group belongs to it. A made press never moves or resizes the
  window, and no window is destroyed inside one (`App::reaching`). Plugins' bars, popouts
  and cards have no keyboard way in yet. Test: `scripts/probe/plugin_a11y.sh` (Music).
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
    opaque and still apart. `"split": true`: the left pane goes up to the window's top, its header in
    its own material, and the bar is over the content alone (as in Files and Settings); folded to a
    rail, the bar runs over it again.
  - **Manifest:** `{ "top": true, "split": false, "left": { "width": 220, "folded": false, "pages": [ { "id",
    "title", "icon" } ] }, "right": { "width": 260 }, "bottom": { "height": 88 } }` (an object has a
    top bar unless `"top": false`), or a shorthand: `"none"` (the default: the app draws it all),
    `"sheet"`, `"titlebar"` (top), `"sidebar"` (top, left), `"sidebar-bottom"` (top, left, bottom).
  - **Editor panes:** `"opaque": true` on the left or right pane gives it the bar's material
    without the glass (the window's opaque region takes it in); the top bar stays glass.
    `"left": { "width": 52, "fold": false }` is a tool strip: no fold button, never a rail, 48 px
    wide and up (its pages, if any, are icons with tooltips to their right). Image Edit uses both.
  - **Chrome:** the title (the page's, or `frame.set-title`), minimize / maximize / close at the left or the
    right end or some at each, as `Theme::windowButtons` says (a popout: close only), the left pane's fold button (a 68 px rail, its pages as icons with tooltips) and its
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
- **Kept files:** `files.keep("opened:<n>")` gives a random name for a handed-over file, to be stored in a project;
  `files.recall(name)` opens it again in a later run, read-only (nothing can be made beside it), or says why not (moved,
  deleted). `files.forget(name)` when no project uses it. The paths are the host's (`plugin-data/<id>/kept-files.json`); the
  app never learns them. At most 5000.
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
  app's storage (`appstorage::open`, once such a stack is shown, `/proc/self/fd/<n>/<path>`), so no path or descriptor is
  handed out. **Offers:** a drop, a paste or "Add to stack…" on an app's stack runs
  `stillwater-app <package> <app> --offer <stack> --files PATH...` (`App::offerToAppStack`, on a
  thread). Files first turns down what the stack doesn't `accept`. A running instance gets the
  start through its socket as before, and the starter keeps the connection open for the answers. At
  a first start, the process sets its stdout aside for them and points stdout at /dev/null. The app
  gets `--offer <stack> --files <opened ids>` and answers each file (`stacks.answer`). Once every
  file is answered, or after 30 s, the host writes `<index>\t<1|0>\t<reason>` per file and closes the
  stream. Files then toasts what was taken and each reason for the rest. Test:
  `scripts/probe/files_app_stacks.sh` (Image Edit), the `stacks` and `page` groups of `plugin_videoedit.sh`.
  **They end with the app:** the JSON has the process's `pid` (Files ignores a dead one's) and is removed at start and end; an
  offer reaches only a running app. **Editing elsewhere** (`publish-library`, items with a `key` and `editable`): Files copies the
  item to `stillwater/stack-edits/<package>/<n>/` (a storage file in `$XDG_RUNTIME_DIR`, i.e. memory, unless it is too big; others in
  `~/.cache`), says `stillwater-app <package> <app> --stack edit <stack> <key> COPY`, starts the editor and says `closed` when that
  ends, `done` or `discard` by the person's buttons. An editor that ends within 10 s with nothing changed only handed the file on: it stays
  out until Done. The app hears `stacks:edit`, `stacks:edited`, `stacks:released`; its process stays while anything is out. If
  it dies meanwhile, a changed copy is left where it is (its log says where).
- **Keys:** apps also hear key releases (`key-event.pressed` false), Shift and Space included. That
  is how they know what is held (Space to pan a canvas, Shift for a straight line). Pointer events
  carry no modifiers.

### Background apps

An app part can run with no window, as a service: it fetches, publishes a feed, and a confined bar reads it. The network
never comes into the compositor.

```json
"permissions": ["net", "background"],
"publishes": ["weather"],
"background": { "run": "interval", "everyMinutes": 30 }
```

- **`"run": "interval"`**: started every `everyMinutes` (5 to 1440, 30 by default), and ended by `app-host.quit` or
  after 2 minutes. By the clock on the wall, so a run missed in a suspend comes after it. The first is at once when it is
  turned on. **`"run": "always"`**: kept running; after a crash started again in 5 s, doubling to 10 minutes. One that
  quits by itself with nothing wrong isn't started again until it is turned on again or the session starts.
- **The permission** `background` is on the consent card with the mode in words. It is no way out by itself, but an app
  part is: a confined package can't have either.
- **Who runs it**: the interface layer (`ext/ext_background.*`): `stillwater-app --service <package id>`, in its own
  scope, as a process the core keeps over a hot reload (tag `plugin-app <package id>`). An interval's last run is the time
  of `$XDG_RUNTIME_DIR/stillwater/background/<package id>`. Turned off, the permission taken back or another version:
  SIGUSR1, on which it ends once no window is open. Permissions or hosts changed: it exits 76 and is started with the new
  ones.
- **One process per package**, as always: `activate` gets `["--background", "always"]` or `["--background",
  "interval"]`. When the app is open already it gets that call too (the service exits 75), and opening the app while the
  service runs opens its window in the service. Closing the last window ends the app only if no background run is on.
  `quit` while a window is open: just after the person's press or key, or in an "always" app, it closes the windows; else
  it ends the background run.
- **Nothing on screen by itself**: with no window open, and no start by the person in the last 30 s, `open-window`,
  `open-url`, `launch`, the clipboard, the video player, a web sign-in and the pickers are refused
  (`App::mayShow`). Notifications work, with their permission.
- **Light**: no EGL or Skia until something is drawn (`Display::gpu`); it looks at its files every 5 s instead of 1.
- `msg plugin pkg info <id>` says the mode, whether it runs, how often it was started and its last exit.
- Sample: `sdk/examples/weathervane` (Open-Meteo). Tests: `plugin_package_test` (testBackground),
  `scripts/probe/plugin_background.sh`.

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

## Video Edit (outside this repository)

`~/Workspace/Stillwater/videoedit-app`, `dev.stillwater.videoedit`: the MyShell repo's video editor as an app part (Rust, no
Qt), built like Image Edit: `./build.sh` → `out/VideoEdit.swapp`. Installing and updating are as there.

- **Files' entry:** "Edit" (or "Edit N videos"). One video opens to crop and trim, and Save makes `<name> (edited)` beside it;
  several become a track.
- **What it does:** video tracks of clips (trim, crop, an effect in and out: blur, shrink, slide), a master the tracks are put on
  with blends between them, sound tracks (volume, fades), a library of CC0 music and effects and the person's own sounds, undo.
  It saves to `Edits/` in the folder granted as `exports` (Videos suggested).
- **Projects** live in its own storage and name their videos by `files.keep`. One that was moved shows as missing ("Find the
  file…" in its clip's menu), and nothing is saved until it is found or taken out.
- **Not there:** dropping files on the window (the WIT has text drops only; paste works), opening the old editor's projects.
- **Test:** `[DARK=1] [GROUPS_="files quick tracks again"] scripts/probe/plugin_videoedit.sh`.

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

`dev.stillwater.music`, a preinstalled package (`$PREFIX/share/stillwater/preinstalled/`), enabled by
default (Settings > Plugins; it asks for `files` and `media` and suggests `~/Music`). Build
`packages/music/build.sh` (also packs `Music.swapp`).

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
  `ime` `{kind: none|wasm|fcitx5|ibus, part}`, and optional `autocorrect` `{freq, aff, dic, fixes,
  keyboard, extraDicts, rules, kind: builtin|wasm, part, context}`: "Autocorrect in a language pack").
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
  `zwp_virtual_keyboard_v1` (an outcome counts only for a key the engine took, and one without a preedit clears the composition; a held key it takes
  repeats, and its release is the app's only if the press was; test: `scripts/probe/wasm_ime.sh`), or loads custom data-driven Hunspell/UTF-8 frequency/keyboard lexicons.
- **External IME coordination (Fcitx5 / IBus):** setting `imeMode` to `"external"` (Settings > IME >
  Languages & Input, `msg plugin lang ime external`, or `SET_IME_MODE external`) stops
  `myshell-autocorrect` so an external daemon owns `zwp_input_method_v2`.
- **Autocorrect in a language pack.** `myshell-autocorrect` finds the word just finished, asks what it may have
  been, decides whether to change the text (`correctorConfident`: ours or a pack's, the same bar), applies it and
  handles undo, the popup and learning. Who answers is the pack's choice, per input:
  - `kind: "builtin"` (default): our engine (`tools/autocorrect/corrector.c`) over the pack's data: `freq` ("word
    count" lines), `aff`/`dic` (hunspell; without them the system's, by the rules' `dictionaries`), `fixes` ("typo
    right" lines, taken unasked), `keyboard` (`rows`, `offsets`, `soundAlike`, `aboveSpace`) and `rules`: what is
    particular to the language, every key described in `tools/autocorrect/rules.h` (letters, elisions, capitals,
    abbreviations, plurals, how run-together words are told apart). Nothing of English is in the code: its data is
    `tools/autocorrect/data`, installed in `share/myshell-autocorrect`, which the built-in `'default'` input goes by
    whatever packs there are (`plugins::defaultAutocorrect`), as does an English pack for what it leaves out.
    `aff`, `dic` and `extraDicts` are read only from a package that came with the system: libhunspell would parse them in
    the process that sees what is typed. Anyone else's go into a corrector of the pack's own.
  - `kind: "wasm"`, `parts.corrector` (or the input's `part`): the pack's own code, `world corrector`
    (`sdk/wit/corrector.wit`): `check(request) -> verdict`. It may ask the host's `lexicon` (`contains`,
    `log-probability`, `nearest`, and `standard`: what our engine says) over the same data files if it lists them,
    and reads its own files with `ime-assets`. With `"context": true` it is told the sentence so far (200 bytes at
    most, whole words), which the installer and Settings say.
    `sdk/rust/stillwater-corrector` is our engine as a library, with a hunspell reader, so a pack can bring the whole of
    it: `packages/lang-{en-us,fr-fr,de-de}` are one program (`pack/` there) and each language's files, built by
    `packages/build-lang.sh`. What is particular to a language is in `rules.json` (the library's own keys: its `src/rules.rs`:
    elisions, compounds, digraphs, names). `packages/lang-data.sh fr|de` makes the words and fixes again from their
    sources and, with `SENTENCES=1`, measures the pack on sentences it wasn't tuned with. `lexicon` then has what the pack can't:
    the person's words, the lists they installed, and the system's spelling dictionary (the rules' `dictionaries`).
  A corrector's package is confined, as an input method's: no other part but `ime`, no exits. It has no storage at
  all, its log lines are dropped, and it isn't asked about the person's own words or ones with inner capitals. Its
  suggestions are cut to plain text of 63 bytes (`plainText`, im_bridge.cpp). `init` has 3 s to read its files, a call 100 ms with what it asks of
  the host (`nearest` takes up to about 7 ms in 77,000 words); a failure leaves the word as typed, three in a row turn it
  off until the package changes, and our engine goes on if the pack has a word list, or with the built-in's for English.
  Tests: `ime-test` (its corrector: `FEATURES=faults sdk/examples/corrector-starter/build.sh build/corrector-faults`),
  `decide-test`, `files-fuzz` (a pack's files broken at random, under the sanitizers), `scripts/probe/autocorrect.sh`; the library
  against our engine: its `dump` example and `engine-dump`, whose answers are to be the same.
- **Downloads** (manifest `downloads`; `plugins/downloads.hpp`, `plugins/fetch.hpp`): a dictionary under a licence of its own, or
  too large to ship, which the person fetches. A corrector's or an input method's package has no way out and gets none by this:
  it lists the files, **Settings** fetches them when its button is pressed (never in the background), and the part reads
  them with `ime-assets`, as `downloads/<id>/<as>`:
    ```json
    "downloads": [{
      "id": "dictionary", "title": "German spelling dictionary",
      "description": "Knows rarer words. Until it is here, the pack goes by its own list.",
      "source": "https://www.j3e.de/ispell/igerman98/",
      "license": { "name": "GPL 2 or 3", "url": "https://..." },
      "files": [{ "url": "https://.../de_DE_frami.dic", "sha256": "<64 hex digits>", "size": 4356903, "as": "words.dic" }]
    }]
    ```
    `license.name` is required, `source`, `license.url` and `description` (300 bytes) are not. At most 8 downloads of 8 files,
    each 64 MiB or less. A file in a zip: `"member": "de/words.dic"`, with the zip's `sha256` and `size`; it's taken out after the check.
    Pin the address to a version (a commit, a release): a file that changes there is refused, not taken.
  - The card (Settings > Plugins > the package) says the size, the server, the licence and whose it is; the installer says it may be
    fetched. HTTPS only, redirects too, never an address in the local network, no more bytes than `size`, and nothing is kept
    unless every file's SHA-256 is the manifest's. No proxy is used (the address check needs the real server).
  - They are kept as published in `~/.local/share/stillwater/plugin-downloads/<package>/<id>/`, with `.source`, the key of
    what was fetched. A package whose new version lists other files goes on with the old ones until the person presses
    Update. Removing the package removes them.
  - The daemon loads the pack again when one comes or goes (`downloadsStamp`). `ime-assets` answers with an error until then, so
    a pack must work without: `sdk/rust/stillwater-corrector/pack` goes by its word list (`dictionary`, `listed_compound`).
    The German pack is the first; without its dictionary it mends as many slips (56.5% to 56.3%) and wrongly changes about
    10 more words in 10,000.
  Tests: `plugin_package_test` (`testDownloads`), `ime-test`, `scripts/probe/pack_download.sh` (needs
  `packages/fetch-downloads.sh packages/lang-de-de`: what a manifest lists, fetched for tests and `lang-data.sh`).
- **The person's own words** are no pack's: `plugins/personal_words.hpp`, a folder per language (the locale's first
  part) in `~/.local/share/MyShell/autocorrect/lang/` (0700, not encrypted) with their words, removals and what the
  daemon is learning. They come before a pack's fixes and corrector; a corrector may meet one as an answer of
  `lexicon`. Private as they start: GTK apps' lists (Enchant's) count, and get what is added, only while the language
  is shared (`shared.txt` there; Settings > IME > Share with GTK apps). English's folder began with a copy of
  Enchant's English lists, which were left as they were; Settings offers to take the words out of them.
  Tests: `personal_words_test`, `settings-ime-transfer-test`, `scripts/probe/autocorrect.sh`.
- **Examples & verification:** the full packs `packages/lang-{en-us,fr-fr,de-de}` (`EnglishUS.swlang`, `FrenchFrance.swlang`, `GermanGermany.swlang`), a pack with its own corrector
  `sdk/examples/corrector-starter` (`GermanCorrectorStarter.swlang`), data template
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
5. **Settings host** (done): schema pages, the Plugins page (consent, details), drawn pages.
5b. **Command palette** (done; "Command palette" above): system and high-security entries stay the
   system's; a plugin adds one group that concerns itself only, fetched after the first answer,
   timed against a ceiling and a hard deadline; images deferred.
6. **Development loop**: hot reload, `msg plugin pkg`, headless harness, error reporting.
6b. **Access** ("Access" above): folders with a host picker (done, for apps); next network limited
   to listed hosts, playback as a host service, then a player app that uses them.
6c. **Connected and confined packages** ("Connected and confined packages" above; the classes are done): seeing the desktop and having
   a way out exclude each other; feeds, host-owned actions (done).
7. **SDK redo**: WIT plus guest helpers for C, C++ and Rust, templates per contribution, `sw-plugin new | build | validate | run | pack | install`,
   docs per interface, an ABI compatibility check in CI.
8. **Later**: files providers, out-of-process slots, hardening (consent prompt per permission,
   signing, quotas audit).
