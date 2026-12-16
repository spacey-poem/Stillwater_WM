# Fedora 45 install log (2026-11-30)

The record of the first install on a fresh Fedora 45 machine. What it taught is folded
into INSTALL.md and install.sh; this file keeps the history.

## Target machine

| | |
|---|---|
| OS | Fedora Linux 45 (Workstation), kernel 7.3.4-300.fc45.x86_64 |
| CPU | AMD A6-7310 APU, 4 cores |
| GPU | AMD Radeon R4 (Mullins), integrated |
| RAM | 10 GiB + 8 GiB swap |
| Disk | 79 GB free on /home |

It is a slow machine and the WM's intended target, so builds take far longer
than the scripts' estimates. `install.sh` already caps the C++ build at 4
jobs and Skia at 3.

## Dependencies (Fedora 45)

When this record starts, the machine has `git` and `pkgconf`, but no
compiler, Rust or CMake. Every package below was checked with
`dnf repoquery` against the Fedora 45 repositories.

### Toolchain

| Package | Needed by |
|---|---|
| `cargo`, `rust` | the core (`crates/compositor`, Rust 1.85+) |
| `gcc`, `gcc-c++`, `cmake` | the plugin, libs and tools (C++20) |
| `clang`, `ninja-build`, `python3`, `git` | Skia (`scripts/skia-build.sh`: gn + ninja, built with clang) |
| `pkgconf` | every `pkg_check_modules` |

### Libraries (headers)

| Package | Needed by |
|---|---|
| `wayland-devel`, `wayland-protocols-devel` | the core and every Wayland client (lock, overlay, settings, files-neo) |
| `libxkbcommon-devel` | the core, the clients |
| `libinput-devel`, `systemd-devel` (libudev, libsystemd), `libseat-devel` | the core (DRM session, input); libsystemd for settingsd, services, the system daemons |
| `mesa-libgbm-devel`, `libdrm-devel`, `mesa-libEGL-devel`, `libglvnd-devel` (GLES) | the core's renderer; EGL/GLES for the Skia clients |
| `pixman-devel` | the core (smithay) |
| `cairo-devel`, `pango-devel`, `pam-devel`, `libxcrypt-devel` | `tools/lock` (stillwater-lock) |
| `pulseaudio-libs-devel` | `libs/services` (audio) |
| `libcurl-devel` | `libs/services`, settings, settingsd |
| `sqlite-devel` | settingsd, the SDK |
| `zlib-ng-compat-devel` | `libs/util`, files-neo |
| `freetype-devel`, `fontconfig-devel`, `harfbuzz-devel`, `libicu-devel`, `libpng-devel`, `libjpeg-turbo-devel`, `libwebp-devel`, `expat-devel` | Skia (system libraries) and libs/util |
| `openssl-devel`, `libsecret-devel`, `tesseract-devel`, `leptonica-devel` | `tools/files-neo` |
| `mpv-devel` | `tools/files-neo` and `libs/video`: libmpv is dlopen'd at run time, but the types come from `<mpv/client.h>`/`<mpv/render_gl.h>`, and files-neo's CMakeLists always defines `MYSHELL_HAVE_MPV`, so without the headers the build fails (`'MpvApi' does not name a type`) |
| `libbpf-devel` | `system/` netmon (optional; only for `./install.sh --system`) |

### Runtime

| Package | Used for |
|---|---|
| `swayidle` | idle dimming and suspend |
| Material Symbols Rounded (variable TTF, Apache-2.0; not in Fedora's repos: `material-icons-fonts` is the old static set, without the FILL/wght axes) | every icon in the UI. Shipped in `data/fonts/`, installed to `$PREFIX/share/stillwater-core/fonts/` (install.sh downloads it from google/material-design-icons if the repo copy is missing) |
| `swaylock` | install.sh lists it (the session locks with its own stillwater-lock) |
| `wlopm` | display power |
| `mpv`, `mpv-libs` | files-neo's video viewer |
| `screen-backlight` (this repo, `data/`) | the brightness keys, the top bar's scroll, the idle dim. Writes sysfs when it may, else logind's `SetBrightness` (systemd's `busctl`) |
| `myshell-autocorrect` (this repo, `tools/autocorrect`, C) | autocorrect: the input-method daemon the plugin starts when Settings > Input turns it on. Needs `pango-devel`/`cairo-devel` and `wayland-devel` (already listed); uses `hunspell-en` (dlopen'd) when present |

### One command

```bash
sudo dnf install -y cargo rust gcc gcc-c++ cmake clang ninja-build python3 git pkgconf \
    wayland-devel wayland-protocols-devel libxkbcommon-devel libinput-devel systemd-devel \
    libseat-devel mesa-libgbm-devel libdrm-devel mesa-libEGL-devel libglvnd-devel pixman-devel \
    cairo-devel pango-devel pam-devel libxcrypt-devel pulseaudio-libs-devel libcurl-devel \
    freetype-devel fontconfig-devel harfbuzz-devel libicu-devel libpng-devel libjpeg-turbo-devel \
    libwebp-devel zlib-ng-compat-devel expat-devel openssl-devel sqlite-devel tesseract-devel \
    leptonica-devel libsecret-devel libbpf-devel mpv mpv-libs mpv-devel swaylock swayidle wlopm
```

### Known problem in `./install.sh --deps`

On Fedora 45 its `dnf` line fails as a whole:
- `mesa-libGLES-devel` no longer exists. GLES (`pkgconfig(glesv2)`) now
  comes from `libglvnd-devel`.
- It leaves out packages the CMake build requires: `openssl-devel`,
  `sqlite-devel`, `tesseract-devel`, `leptonica-devel` and `libsecret-devel`
  (plus `libbpf-devel` for the system services).

Use the command above until the script is fixed.

## Steps

| # | Step | Status |
|---|---|---|
| 1 | Survey the machine and the build: the toolchain is missing, there is no Skia, sudo needs a password | done |
| 2 | Check every package name against the Fedora 45 repos | done |
| 3 | Clone Skia `chrome/m157` into `~/src/skia` (`git clone --depth 1`) | done (205 MB) |
| 4 | Install the dependencies (the command above, run by hand: it needs sudo) | done |
| 5 | Build Skia: `SKIA_PREFIX=~/.local/opt/skia-m157 scripts/skia-build.sh all` (fetches gn, expat, wuffs; ninja -j3 under nice/ionice). `all` leaves the build tree in `~/src/skia`; `scripts/skia-build.sh clean` deletes it | done: 1095 ninja steps, 47 MB in `~/.local/opt/skia-m157` (skia, skparagraph, skshaper, skunicode_core/icu, sksg, skottie, svg, jsonreader) |
| 5b | Meanwhile, on the fourth core: `cargo fetch --locked`, then `nice cargo build --release -p stillwater-core --locked -j1` (the same build install.sh runs, so its build step finds it done) | done (55 min) |
| 5c | The C++ build with install.sh's own configure line (`build/cpp-install`, protocols and Skia rpath under `/usr/local`), `-j3` under nice | done, after the `mpv-devel` fix (see the log) |
| 6 | `./install.sh` (run by hand: sudo; its build steps are no-ops now): release core (`cargo build --release -p stillwater-core`), the CMake build (`build/cpp-install`), install to `/usr/local`, session entry `/usr/share/wayland-sessions/stillwater.desktop`, `/var/lib/stillwater`, the switch helper | pending |
| 7 | Optional: `./install.sh --system` for the root services (userswitch, charge-limit, fan, memory, tuned, netmon, scaphandre) | not planned |
| 8 | Log out and pick "Stillwater" in GDM; check `~/.local/state/stillwater-core/session.log` and `stillwater-core msg plugin status` | pending |

## What gets installed

Under `/usr/local` (`PREFIX`):
- `bin/`: `stillwater-core`, `stillwater-session`, `stillwater-autostart`,
  `stillwater-settingsd`, `stillwater-overlay`, `stillwater-account-agent`,
  `stillwater-settings`, `stillwater-wallpaper-viewer`, `stillwater-files-neo`
- `lib/stillwater/libstillwater-interface.so` (the hot-reloaded plugin) and
  `lib/stillwater/settings-plugins/`
- `lib/stillwater/skia/` (Skia's shared libraries)
- `lib/stillwater-core/bin/stillwater-lock`
- `share/stillwater-core/protocols/`, `share/doc/stillwater-core/`, and the
  desktop, icon, D-Bus and portal files for Settings and files-neo
- `libexec/myshell/myshell-userswitchd`, `/etc/pam.d/myshell-switch`,
  `bin/myshell-user-session.sh` (the switch helper, installed on every run)

Outside it: `/usr/share/wayland-sessions/stillwater.desktop`,
`/usr/share/xdg-desktop-portal/portals/filesneo.portal`, and
`/var/lib/stillwater` (machine settings).

`./install.sh --uninstall` removes them (it keeps `/var/lib/stillwater`).

## Log

- **2026-11-30**: steps 1–3 done. Waiting on the dependency install (step 4).
- **2026-11-30**: dependencies installed. Versions: cargo/rustc 1.100.0, gcc 16.2.1,
  clang 23.1.6, cmake 4.3.0, ninja 1.13.2. Every pkg-config module resolves. Skia
  build and Rust core build started side by side.
- **2026-11-30**: Skia done. First C++ build stopped at 32% in files-neo: `mpv-devel` was
  missing from the list (now added above). Build resumed with `make -k` so the other
  targets finish; files-neo is rebuilt once `mpv-devel` is installed.
- **2026-11-30**: `mpv-devel` installed (headers in /usr/include/mpv); the running `make -k` build picks files-neo up when it gets there.
- **2026-11-30**: Rust core built: `target/release/stillwater-core`, 55 min 23 s on one core (`-j1`, alongside Skia and the C++ build). 115 MB: the release profile keeps debuginfo.
- **2026-11-30**: the `make -k` pass built everything except the plugin (undefined
  `video::Player`/`Thumbnailer` symbols at link) and files-neo. Cause: `libsw_video.a` had
  been compiled before `mpv-devel` was installed, and `mpv_api.hpp` picks mpv up with
  `__has_include`, so the player was compiled out, and make can't see that a system header
  appeared. Fix: `touch libs/video/video/mpv_api.hpp` and rebuild. Lesson: install every
  dependency before the first build, or delete `build/cpp-install` after adding one.
- **2026-11-30**: C++ build complete: all 8 programs plus the 2 Settings plugins
  (`libstillwater-interface.so` 9.6 MB, files-neo 3.7 MB). Skia shows as "not found" in ldd
  until install.sh puts it in `/usr/local/lib/stillwater/skia` (the build's rpath).
  Next: `./install.sh`.
- **2026-11-30**: installed and logged in: no icons ("Material Symbols Rounded not found").
  The UI (`libs/ui/ui/skia_gpu.cpp`) and settingsd (`svc/icon_theme.cpp`) only looked in
  telemetry-service's SDK and the MyShell repo, neither of which is on this machine. Fix:
  the font now ships in `data/fonts/` and is installed to
  `/usr/local/share/stillwater-core/fonts/`, which both search first
  (`MYSHELL_ICON_FONT`/`STILLWATER_ICON_FONT` still override). Rebuilt (42 s); rerun `./install.sh`.
- **2026-11-30**: icons still missing after the reinstall, though the hot reload worked
  (generation 2). It was a race in install.sh: the plugin was installed at 10:51:50.47, the core
  reloaded it at :51.36, the plugin looked for the font at :51.45, and install.sh copied the font
  at :51.97. The plugin looked once and gave up. Super+Ctrl+Shift+R restarts the supervised
  processes (files-neo, settingsd), not the plugin, which draws the shell, so it couldn't help.
  Fixes: install.sh now installs the plugin last, after Skia, the font, the protocol XMLs
  and the programs it starts; `ui::Gpu` (libs/ui/ui/skia_gpu.cpp, `iconsUp()`) retries a
  missing icon font at most every 2 s instead of giving up, and logs when it turns up.
- **2026-11-30**: first real session. Most things work. Two are missing:
  - **Autocorrect.** The plugin starts `myshell-autocorrect` when input.conf turns it on
    (`plugin/stillwater/protocols/autocorrect.cpp`, `data/stillwater-autostart`), but that daemon
    lives in the MyShell repo, which isn't on this machine, and this repo has no source for it.
  - **Brightness.** The keys and the top bar's scroll run `screen-backlight`, another MyShell-repo
    script, which isn't installed. And `/sys/class/backlight/amdgpu_bl1/brightness` is root-only
    here (the Chromebook had a udev rule that made it writable). GNOME gets around that through
    logind. Fix: `data/screen-backlight` (init, set, dim, roll-up, roll-to, get; same state file
    as before) writes sysfs when that's writable and otherwise calls logind's
    `Session.SetBrightness`. install.sh installs it to `$PREFIX/bin`. Tested on a fake device
    and on this panel through logind. Adaptive brightness (`libs/display`) still writes sysfs
    directly, so it can't work here yet.
- **2026-11-30**: autocorrect ported. The MyShell repo, cloned to `../qtwayland_compositor`
  (outside this repo, only read), holds the daemon in `ime/autocorrect`. Its `main` branch has
  an old copy (protocol v2: no Backspace-undo, no auto-closed brackets); the newest one, at
  commit a337d460 on `claude/compassionate-wright-skzm5l`, binds v4 like this repo. That one
  is now `tools/autocorrect` (plus `protocols/input-method-unstable-v2.xml`), built by the
  top-level CMake. Changes from the original: no `install()` rules (install.sh installs the
  binary and `$PREFIX/share/myshell-autocorrect`), the data dir is a cache variable, the
  ime-live-test target is dropped (it needs the wlroots compositor), and the daemon now
  honours Settings' "Auto-close brackets & quotes" (`MYSHELL_AUTOCLOSE_ENABLED`, which nothing
  read before). pairs-test and learn-test pass. Headless (`scripts/headless-shell.sh`, needs
  `-t 45` on this machine) it binds `zmyshell_autocorrect_v1` v4 and the input-method manager.
