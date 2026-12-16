# Stillwater

A Wayland compositor that shows rich desktop effects can be cheap: glass
with real gaussian blur, height-based shadows with variable penumbra, lit
rims with edge bloom. The trick is to **work
out each effect once and keep it until its inputs change. This 
hands over some of the work of your GPU to the CPU which now 
tracks window and UI damage aggressively**.

That's where the name comes from. When nothing moves, the compositor does
nothing: a frame whose inputs match the last one draws zero pixels. When
something does move, only the part that changed is redrawn. A shadow that
slides with its window is a baked texture drawn somewhere new. A workspace
slide moves a virtual camera over a picture that's already blurred. The water
stays still unless something actually disturbs it and the desktop is literally
a set of blurred static images unless something changes on it.

This is the why of the dwindle layout and why the workspace scroll direction
is parallel to the UI. Other effects such as edge bloom too are either fully
cached or cheaply redone from an existing cache.

Basically this is an AI written version of my personal compositor I built over
four years with wlroots and Qt, translated to smithay and skia. Smithay because
wlroots is looking old at this stage and skia because I love how sharp the
text tuned out to be, especially on a hiDPI monitor. And I cannot work with
rust and large chunks of the code was already written with C++.
Most of the UI is what I built for myself and might seem odd but I suppose it
can inspire someone to build something better. I am a surgeon and my definition 
of productivity might be different from yours. The UI is full of odd features
like autocorrect(if you read 'sahdes' in this document, it's the 
autocorrect working on a 'shader'), automatically closing brackets, keyboard and 
mouse debounce (because the old razer can still serve a few more years and the 
mousewheel is really not gone).

Super key takes you to an unimaginatively named command pallette which can work
as your start, even though another launcher is provided. It's basically my vision
of a UI wide single tool that can tap into every application but it certainly
do not support any third party applications as of yet but uses a workaround
(Type `this ` in the pallette over an app and it might surprise you - Google 
Chrome would for sure).
 
![Stillwater desktop](image.png)

## Limitations

Disclaimers before you install:

- **Multi-monitor support is poor.** One main monitor holds the workspaces, the
  bar and the overview. Every other monitor is a single tiled desktop with no bar
  of its own. Monitors can be arranged, and windows moved between them, but if you
  rely on several screens, expect rough edges.
- **English only.** There are no language packs for any other language yet: the
  interface is in English, and autocorrect and the bundled keyboard pack are US
  English.
- **Logins are slow on NVIDIA.** With an NVIDIA card as the main GPU, the screen
  can stay black for about 12 seconds at every login while the effect shades
  compile. On Intel or AMD it's about 3 seconds after the slow first one.
- **Few distributions are tested on real machines.** It's developed on Fedora and
  Ubuntu. On the others, releases are only checked in containers.
- **I have't really worked out how drag and drop works.** Ctrl V works though.

## Installation

There are two ways to install Stillwater:

- **[The prebuilt release](#prebuilt-release)**: a download, nothing to compile.
  Use this one unless you want to change the code.
- **[From source](#from-source)**: about 10 GB of disk space, and up to a few hours
  on a slow machine.

Either way it goes into `/usr/local` and adds a "Stillwater" session to your login
screen. The desktops you already have stay as they are.

### Prebuilt release

For 64-bit Intel and AMD machines (x86_64). Each release is tested by installing it and
starting the desktop on Debian 12 and 13, Ubuntu 24.04, Fedora 43 and 45, and Arch
Linux, in containers. Other distributions with glibc 2.34 or newer may work too.

1. Download `stillwater-<version>-x86_64.tar.xz` from the
   [Releases page](https://github.com/spacey-poem/Stillwater_WM/releases). You don't need
   the `-debug` file.
2. Unpack it and run its installer, as yourself. It asks for `sudo` when it needs it:

   ```bash
   tar -xf stillwater-*-x86_64.tar.xz
   cd stillwater-*-x86_64/
   ./install.sh --system
   ```

   `--system` also turns on the [root services](#root-services). Leave it out to install
   only the desktop.
3. If the installer reports missing libraries, run the command it prints. It also prints
   one for the optional features (video and music, idle dimming, opening archives as
   folders).
4. [Log in](#log-in).

### From source

You need Fedora, or Debian 13 / Ubuntu 25.04 or newer. On older Debian and Ubuntu
releases, first install Rust 1.85 or newer with [rustup](https://rustup.rs). On other
distributions, install the packages listed in [INSTALL.md](INSTALL.md) by hand and skip
`--deps`.

```bash
git clone https://github.com/spacey-poem/Stillwater_WM.git
cd Stillwater_WM
./install.sh --deps      # the packages the build needs (dnf or apt), then a check
./install.sh --skia      # build Skia (first time only) and Stillwater, then install
```

Run these as yourself, not with `sudo`: the script asks for it when it installs. If the
machine has little memory, use `JOBS=2 SKIA_JOBS=2 ./install.sh --skia`.

The [root services](#root-services) are separate:

```bash
system/install.sh userswitch storage netmon scaphandre ddc
```

Name them as above. With no names, or with `./install.sh --system`, a source checkout
also installs power, memory and fan settings made for the developer's own laptop.

[INSTALL.md](INSTALL.md) has the package lists, every option and troubleshooting.

### Root services

Optional parts that run as root:

| Service | What it's for |
|---|---|
| `userswitch` | signing in and switching accounts from Stillwater - UNSTABLE|
| `storage` | encrypted storage for plugin apps |
| `netmon` | network use per app |
| `scaphandre` | energy use per app, if [scaphandre](https://github.com/hubblo-org/scaphandre) is installed |
| `ddc` | the brightness of external monitors |

### Log in

Log out, pick **Stillwater** from the session menu on the login screen, and log in. Press
**Super+D** for the launcher; the other shortcuts are under [Keys](#keys).

X11 apps need [xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite), which
Stillwater starts by itself when it's installed.

If the session doesn't start, go back to your usual desktop and look at
`~/.local/state/stillwater-core/session.log`.

### Update or remove

- **Update a prebuilt install**: unpack the new release and run its `./install.sh` the
  same way.
- **Update from source**: `git pull`, then `./install.sh`.
- **Remove**: `./install.sh --uninstall`, from the release's folder or the checkout. Your
  settings stay in your home folder.

After an update, the interface reloads in the running session. The rest takes effect at
the next login.

### The first start

The first login needs no setup. An account that has never run Stillwater gets:

- **The look**: the top bar, light colours taken from the wallpaper, and the
  project's own glass, lens, shadow and bloom settings. If your system is set to
  dark, it starts dark.
- **A wallpaper**: a coastline generated for your monitor's resolution.
- **The clock**: 12 or 24 hours, as your system already shows it.
- **The time zone**: the one your system has. Only if none is set (or it's still
  the installer's UTC), Stillwater looks it up from your internet address, then
  sets it or asks you to confirm it.

Change any of it in Settings. The defaults are in `data/defaults/`, copied once by
`data/stillwater-first-run`. Accounts that already have settings are left alone.

### What it sends over the network at startup

- **Location**: Settings > Location is on by default. At session start it sends
  your internet address and the hardware addresses of up to ten nearby Wi-Fi
  access points to [BeaconDB](https://beacondb.net), or to Google if
  `GOOGLE_API_KEY` is set, for an approximate position. GeoClue, where installed,
  is asked too.
- **Time zone**: only when none is set, one request to Fedora's GeoIP service, or
  Ubuntu's if that doesn't answer.

## Keys

`Mod` is Super on a TTY. Nested, it's Alt or Super (the host desktop usually
keeps Super). Force one with `MYSHELL_CORE_MOD=alt|super`.

| Keys | Action |
|---|---|
| Mod+Return | terminal |
| Mod+D, Mod+Space | launcher |
| Mod+Q | close window |
| Mod+F / Mod+Shift+F, F11 | maximize / fullscreen |
| Mod+M / Mod+Shift+M | minimize / restore the last minimized |
| Mod+V | float ↔ tile |
| Mod+1…9 / Mod+Shift+1…9 | go to / move window to workspace |
| Mod+Ctrl+arrows, Mod+PgUp/PgDn | previous / next workspace |
| three-finger swipe | along the column: workspaces (follows the fingers); sideways: overview / launcher |
| Mod+arrows or hjkl / Mod+Shift+arrows | focus / swap tiles |
| Ctrl+Alt+Super+arrows or hjkl | go to the monitor that way: keyboard and pointer (more than one monitor) |
| Ctrl+Alt+Super+Shift+arrows | move the window to that monitor, up to its limit |
| Alt+Super+arrows | resize the tile split |
| Mod+Tab | overview (arrows, Enter, Escape, click) |
| Mod+Grave | cycle focus |
| Mod+S | next motion style |
| Mod+Shift+B / N / G / R / A | toggle blur / shadows / bloom / rounding / animations |
| title bar drag, Mod+drag | tile drag (tiled windows); floating windows just move |
| Mod+right-drag | resize |
| Ctrl+Alt+F1…F12 | switch VT (TTY) |
| Mod+Shift+E, Ctrl+Alt+Backspace | quit |

## Configuration

Optional: `~/.config/stillwater-core/config.toml` (the old `myshell-core`
and `myshell-preview` paths are still read). See `data/config.example.toml`.
Every value defaults to the original compositor's (gaps 5, corner radius
12, the shadow and rim constants, the Glide style, the vertical workspace
column), except `glass_windows`, which is on so the desktop blur shows.

## Technical details

```
 idle desktop                → no frames (the bar's clock: refreshes about once a second)
 window slides or fades      → the baked shadow / bloom textures are redrawn in a new place, not re-shaded
 workspace slide             → the camera moves; the windows layer, kept in camera space, damages nothing
 client commits a few rects  → only those rects, and only the glass above them, are redone
```

### The principles

1. **Damage-driven, all the way down.** Every effect element has a stable
   id and bumps its commit only when what it draws changes, so smithay's
   damage tracker skips everything that stood still. A change damages only
   the boxes that moved, never the hole inside a window that a shadow or rim
   leaves clear.
2. **Key every effect on its inputs, and cache the result.** A shadow
   depends on its caster's box, radius and height and on what it falls on.
   A blur depends on what's under it. If those match, the old texture is
   still right.
3. **Moving isn't changing.** Translating or fading a baked texture is one
   texture fetch per pixel. Re-running the shader means gaussian sums per
   pixel. Caches are built in element-local or camera space, so motion
   leaves them valid.
4. **Low frequencies get low resolution.** Shadows bake at half size. Blur
   pictures are kept at half and quarter size, and live captures at 0.4×.
   They're soft anyway, and bilinear upsampling hides the difference.
5. **Every cache has an off switch.** Each one can be disabled at runtime
   or by environment variable, so its cost and its savings can be measured
   against the uncached path, with an identical image.

### What is cached

#### In the compositor (`crates/compositor/src/render/`)

| Cache | What it holds | Redone only when | Off switch |
|---|---|---|---|
| **Element commits** (`elements.rs`) | Stable ids and commit counters for every shadow, rim, glass and tint element | What the element draws changes; the damage covers the moved boxes, not the whole element | — |
| **Scene cache** (`mod.rs`) | The z-sorted scene list and each item's precomputed glass looks, per output | The scene, shadow config, bloom size, output size or scale changes; frames where only clients changed skip every spatial query | — |
| **Shadow cache** (`shadow_cache.rs`) | Each shadow's analytic rounded-box shader baked into a half-size texture | Its size, scale or receivers change. Moving and fading reuse the texture, and peers (things at or above its height) are cut out when it's drawn, not baked in | `MYSHELL_CORE_SHADOW_CACHE=0` (live shader) / `=1` (full-size bake) |
| **Baked bloom** (`mod.rs`) | Reflection-only edge bloom baked into an offscreen texture | Its uniforms change beyond a sub-pixel shift; reused across translations and fades | — |
| **Desktop picture** (`blur.rs`) | The wallpaper and desktop layers, blurred at half and quarter size | One of the desktop's elements changes. Glass over the desktop (tiled windows, docked chrome) is just a crop of it | — |
| **Window picture, "slidebox"** (`blur.rs`, `windows_damage.rs`) | The windows layer in camera space, blurred, for glass high above the windows | A window moves on its own, commits (only its damaged rects are recaptured), comes, goes or restacks. A workspace slide carries everything with the camera and damages nothing | `MYSHELL_CORE_FX_SLIDEBOX=0` |
| **Shared far bloom** (`mod.rs`) | One half-resolution composite (desktop + window picture + fixed layers) shared by every far live bloom in a frame | Any of its source pictures' serials, the camera position or the output size changes | — |
| **Live blur** (`blur.rs`) | What's under a floating glass or popout, captured at 0.4× and blurred | Damage reaches its region (`damaged_within`) | — |
| **Compose canvas backdrop** (`compose.rs`) | The sharp capture under a plugin canvas that draws over the scene, handed to the plugin as a GL texture (no copy) | Damage reaches it. The plugin records its frame as an `SkPicture` (`MS_CANVAS_RECORD`) and replays it in `canvas_compose` | — |
| **Occlusion and holes** (`mod.rs`) | Cached glass hides what's under it, and shadow and rim passes skip the window interiors they leave clear | — | `MYSHELL_CORE_FX_OCCLUSION=0`, `MYSHELL_CORE_FX_HOLES=0` |
| **Texture pool** (`blur.rs`) | GL textures bucketed to 32 px steps (up to 8 per size, 64 total) | Never freed while they're reused: live blurs, compose layers and baked shadows resize and close without reallocating | — |
| **Icon cache** (`icons.rs`) | App icons decoded (PNG via `image`, SVG via `resvg`) on a worker thread as soon as the path arrives | Never during a frame; only the 128² upload happens on first draw | — |

#### In the apps and the shell (`libs/ui`, `tools/`)

The same idea is used on the client side:

- **files-neo folder view**: each tile's static content is rasterized once
  into an offscreen image, keyed by a hash of what it shows, then blitted.
  A cache miss is recorded and rasterized in a queue. The oldest tiles are
  pruned past a budget, and only the hover and selection highlights, the
  storyboard scrub and the thumbnail shimmer are drawn live. Scrolling
  eases to rest on a whole device pixel, so cached tiles blit sharp, not
  resampled.
- **Thumbnails** (`libs/ui/ui/thumbnail.cpp`): uses the freedesktop
  thumbnail cache (`~/.cache/thumbnails`), shared with other file managers.
  Thumbnails it makes are written back for them to use, and missing ones
  are generated in batches by a worker process.
- **Navigation tree** (files-neo): folder listings are cached and
  read again only after a file operation clears them.

### Seeing the caches work

```bash
stillwater-core msg stats              # fps, mean / p99 / worst frame time, blur and GPU time per stage
stillwater-core msg stats --reset      # start a new measurement
stillwater-core msg blur-trace 3       # 3 s trace: every blur/bake call, who it was for, and held / baked / hit / miss
stillwater-core msg blur-trace result  # the last trace as JSON (also $XDG_RUNTIME_DIR/myshell-blur-trace.log)
stillwater-core msg effects blur=off bloom=off
stillwater-core msg tune bloom=1.5 opacity=0.8 scale=1.25
scripts/bench.sh 6 5                   # 6 windows, 5 s per scene
```

The blur trace is the clearest view of the design. It also runs from
Settings > Experiments > Blur call trace. On a still desktop it shows
almost everything `held`. In a workspace slide it shows the shadows and
blooms held while only their positions change.

`scripts/bench.sh` opens windows and runs a fixed set of scenes, printing
fps, mean/p99/max frame time and blur time for each: idle, windows opening
and closing, workspace slides, three-finger swipes and overview scrubs, the
overview, a floating glass window over moving content (live blur), opaque
windows, a strong bloom, 150 % scale, and the overview with each effect off
in turn. Run it with a cache's off switch set to see what that cache saves.
For example, skipping the window interiors in the shadow and rim passes
cut slide frames under software rendering from 15.6 to about 13 ms (p99
from 39 to 26–29 ms), with an identical image. `MYSHELL_DRAW_STATS=1`
(headless) logs the pixels each element actually shades per frame, a
measure that doesn't swing with the GPU clock. Set `stats_log_secs` in the
config to log a summary periodically.

### How it's built

Stillwater has two halves. The **core** (Rust, smithay) owns every Wayland
object, input, sockets, child processes, rendering and all the caches above.
The **interface layer** (C++, `plugin/stillwater`) is a shared library the
core loads through a C ABI and **hot-reloads**: rebuild it and the running
session swaps it in, typically within a second, with every socket
connection, Wayland global and protocol object kept alive. The core knows no
roles: every window is an item with generic properties. The plugin decides
what things are: tiling and workspaces, the tile drag, popout heroes, PiP,
decorations, adaptive brightness, the supervisor, the shell's
`myshell-wm.sock` protocol and the custom Wayland protocols. It also draws
the shell (bar, dock, popouts, desktop; `libs/ui`) on Skia canvases.

```
┌──────────────────────── stillwater-core (Rust, smithay) ─────────────────────────┐
│ Wayland objects · input · rendering (GLES: shadows, blur, rims, bloom)           │
│ caches: scene · shadows · bloom · desktop/window pictures · live blur · textures │
│ scene items + nodes · springs · camera · sockets · children · luminance readback │
└──────────────▲──────────────────── C ABI (plugin.h) ─────────────────────────────┘
               │ hot reload: state stashed, connections/objects/world replayed
┌──────────────┴──────── libstillwater-interface.so (C++, plugin/stillwater) ──────┐
│ roles · workspaces · myshell-wm.sock · custom protocols · supervisor · policy     │
│ the shell (libs/ui): bar, dock, popouts, desktop, drawn on Skia canvases          │
└───────────────────────────────────────────────────────────────────────────────────┘
```

The ABI is `plugin/include/stillwater/plugin.h` (with a C++ wrapper in
`plugin.hpp`). `plugin/starter` is a minimal template plugin, and
`plugin/README.md` is the guide.

### Effects

The effects follow the original MyShell compositor (C++, wlroots, SceneFX),
with the same constants:

| Effect | In Stillwater |
|---|---|
| Motion styles (Glide / Brisk / Bouncy, one spring per curve) | `crates/common/src/motion.rs`: the same table and `Spring1D` integrator (fixed 1/240 s substeps) |
| Window open / close (scale 0.85 + fade), maximize / fullscreen morph, tiles reflowing | Rect springs on every window. The close snapshot is taken in a pre-commit hook, so clients that unmap before destroying still animate |
| Minimize into the dock | Flies into the dock icon, drawn over the dock |
| Workspace camera, three-finger swipe (the camera follows the fingers, then settles), overview zoom | `wm.rs`, `gestures.rs`: same rules and constants. Other finger counts, pinches and holds are forwarded over `pointer-gestures` |
| Tile drag: the window closes into its card, outlines grow out of the tiles the drop would change, swap, or drop on another workspace or the dock | `tile_drag.rs`: the same phases, targets and outlines |
| Height-based shadows: drop shadow + ambient-occlusion crease | `shadow.rs` + an analytic rounded-box gaussian shader, cut out under the caster, **baked** (shadow cache) |
| Rounded corners (12 px) | Per-surface clip shader (AA), skipped for surfaces clear of the corners |
| Blur and tone (brightness / contrast / saturation / noise) | A separable gaussian, the source halved first above sigma 8, over the **cached** desktop and window pictures |
| Glass windows (88 % opacity by default) and docked chrome over the desktop | A crop of the **cached** desktop picture. Floating windows and popouts get a live blur |
| Glass rim (`RimStyle`) and edge bloom | The same light, constants and bloom formula, **baked** when reflection-only |
| Fractional scaling (`wp_fractional_scale_v1`) | Per-surface buffer scale; changes live, with windows re-laid out on springs |

Every effect can be switched off or tuned live, from Settings or with
`stillwater-core msg effects ...` / `msg tune ...`, to see what it costs.

### Building by hand

Rust 1.85+, CMake, a C++20 compiler, Skia and the usual Wayland compositor
libraries (INSTALL.md lists them).

```bash
cargo build --release -p stillwater-core                                   # the core
cmake -S plugin/stillwater -B build/stillwater && cmake --build build/stillwater   # the plugin
```

### Running it for development

- **As a session**: pick *Stillwater* at login. `stillwater-session` sets up
  the environment and runs the core with the plugin. Log:
  `~/.local/state/stillwater-core/session.log`.
- **Developing the plugin in the running session**: rerun `./install.sh`.
  It replaces `$PREFIX/lib/stillwater/libstillwater-interface.so`
  atomically, and the core reloads it in place.
- **Nested** (a window on another desktop):
  `stillwater-core --plugin build/stillwater/libstillwater-interface.so`.
- **Headless tests**: `scripts/headless-shell.sh` and the probes in
  `scripts/probe/`.

### IPC

`$XDG_RUNTIME_DIR/myshell-core-$WAYLAND_DISPLAY.sock` (exported to clients
as `MYSHELL_CORE_SOCKET`): newline-delimited JSON, see
`crates/common/src/ipc.rs`. `stillwater-core msg ...` speaks it, and
`stillwater-core msg '<json>'` sends any request. The shell's own protocol
is the plugin's `myshell-wm.sock`.

### Layout of the code

```
crates/common       motion styles + springs, the JSON IPC (msg)
crates/compositor   the core
  scene.rs          items and nodes, z-sorted (drawing + hit-testing)
  wm.rs             windows, workspaces, springs, the fallback policy
  render/           composition, shaders, blur pictures, shadow cache, damage tracking, icons
  plugin/           the plugin host: load/reload, the ABI, protocol bridge, sockets
  backend/          udev (TTY), winit (nested), headless
plugin/include      the C ABI (plugin.h) and its C++ wrapper (plugin.hpp)
plugin/stillwater   the interface layer
plugin/starter      a minimal template plugin
libs/               the shell UI (libs/ui), display, services, video, wallpaper
tools/              files-neo, settings, settingsd, lock, overlay, account agent, autocorrect
system/             the machine's root services (userswitch, charge-limit, fan, …)
sdk/                building third-party plugins
data/               session launcher, session entry, example config
scripts/            headless test rig, probes, benchmarks
```

## Acknowledgements

Stillwater stands on other people's work. Thank you to:

- [Smithay](https://github.com/Smithay/smithay), the Rust library the compositor is
  built on.
- [Wasmtime](https://github.com/bytecodealliance/wasmtime), which runs the plugins and
  plugin apps.
- [Skia](https://skia.org), which draws the shell and the apps.
- [libvterm](https://www.leonerd.org.uk/code/libvterm/), the terminal in Files.
- [mpv](https://mpv.io) and [FFmpeg](https://ffmpeg.org), for video and music.
- [xwayland-satellite](https://github.com/Supreeeme/xwayland-satellite), which runs X11
  apps.
- [SceneFX](https://github.com/wlrfx/scenefx) and
  [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots), the base of the original
  compositor these effects follow.
- Google's [Material Symbols](https://github.com/google/material-design-icons), the glyphs
  nearly every icon is made of.
- [FrequencyWords](https://github.com/hermitdave/FrequencyWords) by Hermit Dave, and
  [LibreOffice](https://www.libreoffice.org), whose word lists autocorrect is built from.

## Licence

Stillwater's own code is under the [MIT licence](LICENSE). The bundled components keep
their own licences, and not all of them are MIT: the word frequencies are CC BY-SA 4.0
and the misspellings list is MPL-2.0. [THIRD_PARTY.md](THIRD_PARTY.md) lists each one,
with its source.
