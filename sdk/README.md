# Stillwater WM Application & Plugin SDK

The Stillwater SDK provides everything needed to build native Wayland + Skia applications and WebAssembly apps and plugins for Stillwater WM.

## Apps (WebAssembly packages): start here for third-party apps

Apps that people install from one `.swapp` file are WebAssembly packages, built in Rust against the
ABI in `wit/`, and need neither this repository nor the C++ parts below. See
[docs/apps.md](docs/apps.md) (the guide), `examples/app-starter` (the template),
`scripts/build-app.sh` (the build). `make app-sdk` packs just that
(`build/sdk/dist/stillwater-app-sdk.tar.gz`, nothing to build first); `./install.sh` installs it with
the WM in `/usr/local/share/stillwater-sdk`, matching the installed WM; `make package` includes it.

## What's Included

- **UI Kit (`libs/ui/ui/kit/`)**: Skia-backed Material 3–style controls (`controls.hpp`), typography & paint helpers (`paint.hpp`), palette & theming (`palette.hpp`), Skottie morph glyphs (`glyphs.hpp`), text editing (`text_area.hpp`), and frame damage tracking (`frame_damage.hpp`).
- **Reference Starter App (`tools/settings/`)**: `stillwater-settings`, a full multi-page Wayland + EGL + Skia application built on `sw::ui_kit`.
- **Build & Skia Setup (`sdk/Makefile`, `sdk/scripts/install-skia.sh`)**: One-command Skia `chrome/m157` installation (when needed) and CMake/Make build targets.

## Quick Start

```bash
cd sdk

# 1. Install Skia m157 into ~/.local/opt/skia-m157 (skips if already installed; pass --deps on fresh machines)
./scripts/install-skia.sh

# 2. Build the UI Kit and Settings starter app
make

# 3. (Optional) Install SDK headers, static libraries, protocols, and stillwater-settings to ~/.local
make install
```

## Targets (`sdk/Makefile`)

- `make skia` — Installs Skia `chrome/m157` via `sdk/scripts/install-skia.sh` if not present.
- `make ui-kit` — Builds `sw_util`, `sw_theme`, and `sw_ui_kit`.
- `make settings` — Builds `stillwater-settings` (`tools/settings`).
- `make files-neo` — Builds `stillwater-files-neo`.
- `make package` — Packages a self-contained, distributable SDK (`build/sdk/dist/stillwater-sdk.tar.gz`) with headers, static libraries (`sw_ui_kit`, `sw_util`, `sw_services`, `sw_video`), `StillwaterSDKConfig.cmake`, protocol XMLs, `install-skia.sh`, and the `starters/settings` app.
- `make install` — Installs headers, static libs, protocol XMLs, `install-skia.sh`, and `stillwater-settings` to `PREFIX` (default `~/.local`).
- `make test` — Runs the CTest suite.
- `make clean` — Removes `build/sdk` and example build outputs.

## Distributing & Using the Standalone SDK

On the machine building the SDK:
```bash
cd sdk
make package
```
This produces `build/sdk/dist/stillwater-sdk.tar.gz`.

On the target developer machine (no `Stillwater_WM` repo required):
```bash
tar -xzf stillwater-sdk.tar.gz
cd stillwater-sdk
make skia          # installs Skia m157 if not already present (pass ./scripts/install-skia.sh --deps on fresh machines)
make               # builds the Settings starter app
```

## Documentation

See [docs/native.md](docs/native.md) for detailed documentation on:
- Stillwater WM architecture (Rust/Smithay core + hot-reloaded C++ interface + Skia apps)
- Available Wayland protocols (standard + `zmyshell_*` / `ext_background_effect_v1`)
- The Picture-in-Picture (PiP) player (`roles/pip.cpp`, `packages/player`, `libs/video/`)
- Context-aware app menus over `myshell-wm.sock` (`InternalMenuClient`, `APP_MENU_STATE`, `EVENT:APP_MENU_ACTION` / `EVENT:APP_MENU_FILTER`)
- Files plugins: `docs/plugins.md`, "Files providers"
