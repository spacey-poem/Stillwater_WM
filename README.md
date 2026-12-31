# Stillwater

A Wayland window manager that shows rich desktop effects can be cheap: glass
with real gaussian blur, height-based shadows with variable penumbra, lit
rims with edge bloom, animations everywhere. The trick is to **work
out each effect once and keep it until its inputs change**.

That's where the name comes from. When nothing moves, the compositor does
nothing: a frame whose inputs match the last one draws zero pixels. When
something does move, only the part that changed is redrawn. A shadow that
slides with its window is a baked texture drawn somewhere new. A workspace
slide moves a camera over a picture that's already blurred. The water stays
still unless something actually disturbs it.


## What is this?

- This project is a tiling window manager based on Smithay as the compositor
and uses Skia to render the surfaces. 
- It has a plugin based design based on WASM32 for the most part using Wasmtime.
- The caveat of cheap effects is the single layer of windows. There is an 
experimental floating windows mode but that also multiplies the number of caches based on the number of windows.
- Other than that, this project has in concept most of what made for myself in Qt and wlroots and the features are a copy or a translation of those.
- All of the Smithay (Rust) part has been done with AI (Mostly Gemini 3.1 pro) and large chunks of the shaders and functions have to be redone.

<img width="1920" height="1080" alt="2026-12-31_16-34-25" src="https://github.com/user-attachments/assets/fbd598d8-bf4c-4e27-8b8e-e4dfaa3e97d5" />

<img width="1920" height="1080" alt="2026-12-31_16-33-24" src="https://github.com/user-attachments/assets/2215c757-a36a-462a-b52a-a6f667cbea7a" />

<img width="1920" height="1080" alt="2026-12-31_16-26-59" src="https://github.com/user-attachments/assets/65f9036e-4171-42fc-bcc8-7ea5fcff1c8d" />

<img width="1920" height="1080" alt="2026-12-31_16-24-53" src="https://github.com/user-attachments/assets/bf82f15b-2d54-4356-9eef-8934c4ebf8ce" />

<img width="1920" height="1080" alt="2026-12-31_16-31-07" src="https://github.com/user-attachments/assets/c3fd721b-399c-4773-b087-398d653c0397" />


## Limitations

Know these before you install:

- **Multi-monitor support is poor.** One main monitor holds the workspaces, the
  bar and the overview. Every other monitor is a single tiled desktop with no bar of its own.
- **English only.** There are only preliminary language packs and currently: the
  interface is in English, and autocorrect and the bundled keyboard pack are US
  English. Another language requires someone fluent in it to make a WASM32 based 
  plugin for that language.
- **Few distributions are tested.** It's developed on Fedora and Ubuntu. Others
  have package lists but little testing behind them (INSTALL.md).
- **Touchscreen support for more devices.** My laptop is an Acer Spin 713 Chromebook.
  Autorotate is broken in kernel and I have not been able to fix the side button the eraser on the stylus. The additions in the project did not help me.
- **Applications that cannot be removed** This is a stripped down version of my personal project and the settings app and files app are intertwined with the rest of the system. The files app is really not something I want to highlight. It is my vision of a comfortable UI.

## Installing

See **INSTALL.md**. In short:

```bash

tar -xf stillwater-v1.0.0-x86_64.tar.xz
cd stillwater-v1.0.0-x86_64
./install.sh --system

./install.sh --deps      # packages (dnf or apt), then a check
./install.sh --skia      # build Skia (first time only), the core and the C++ parts; install
                         # log out and pick "Stillwater" in the display manager
```

Rerun `./install.sh` to update. The running session hot-reloads the plugin.
A new core, session script or lock takes effect at the next login.
`system/install.sh` (or `./install.sh --system`) installs the machine's root
services. `PREFIX=`, `--stage DIR` (`DESTDIR=`) and `--uninstall` are supported.
A prebuilt release unpacks anywhere: `./install.sh [--system]` in its folder.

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


## Building by hand

Rust 1.85+, CMake, a C++20 compiler, Skia and the usual Wayland compositor
libraries (INSTALL.md lists them).

```bash
cargo build --release -p stillwater-core                                   # the core
cmake -S plugin/stillwater -B build/stillwater && cmake --build build/stillwater   # the plugin
```

## Running

- **As a session**: pick *Stillwater* at login. `stillwater-session` sets up
  the environment and runs the core with the plugin. Log:
  `~/.local/state/myshell-core/session.log`.
- **Developing the plugin in the running session**: rerun `./install.sh`.
  It replaces `$PREFIX/lib/stillwater/libstillwater-interface.so`
  atomically, and the core reloads it in place.
- **Nested** (a window on another desktop):
  `stillwater-core --plugin build/stillwater/libstillwater-interface.so`.
- **Headless tests**: `scripts/headless-shell.sh` and the probes in
  `scripts/probe/`.

## Configuration

Optional: `~/.config/stillwater-core/config.toml` 
I will move most of the settings into encrypted storage in subsequnt releases.
The appearance / theme is the only part that will be left outside.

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
