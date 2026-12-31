# Installing Stillwater

Installing takes three steps: install the packages, build and install, then log in.
`install.sh` works with **dnf** (Fedora) and **apt** (Debian, Ubuntu).

```bash
git clone <this repository> Stillwater_WM && cd Stillwater_WM
./install.sh --deps      # 1. packages (asks for sudo), then a check
./install.sh --skia      # 2. build Skia (first time only), the core and the C++ parts; install
                         # 3. log out and pick "Stillwater" in the display manager
```

The first login sets itself up: the look, a wallpaper, your system's clock format
and time zone. The README's "The first start" says what it picks. To see it again, log out
and move `~/.config/MyShell/TelemetryService.conf` and
`~/.config/stillwater/shell_layout.conf` away.

After that, run `./install.sh` again whenever you want to update. The running
session hot-reloads the plugin. A new core, session script or lock takes effect
at the next login.

## Supported systems

| System | Status |
|---|---|
| Fedora 45 | tested (the list below was checked against the Fedora 45 repositories) |
| Debian 13 (trixie), Ubuntu 25.04+ | package list written, not yet tested |
| Debian 12, Ubuntu 24.04 and older | their Rust is too old (the core needs 1.85+). Install Rust with [rustup](https://rustup.rs) first, then follow the steps |

You need about 10 GB of free disk space for the Rust build, Skia and the C++ build.
Builds are slow on small machines: on a 4-core AMD A6 laptop with 10 GB of RAM,
Skia took about an hour and the Rust core took 55 minutes.

## 1. Dependencies: `./install.sh --deps`

This step installs every package the build needs, plus the optional runtime
programs, and then checks them. It stops after the check and builds nothing.

**Run it before the first build.** A library added after the first build can be
missed without any error. For example, if mpv's headers arrive late, the video
player stays compiled out, and the build then fails at link time.
If that happens, delete `build/cpp-install` and build again.

If you prefer to install by hand, use the commands below.

### Fedora (dnf)

```bash
sudo dnf install -y cargo rust gcc gcc-c++ cmake pkgconf clang ninja-build python3 git curl \
    wayland-devel wayland-protocols-devel libxkbcommon-devel libinput-devel systemd-devel \
    libseat-devel mesa-libgbm-devel libdrm-devel mesa-libEGL-devel libglvnd-devel pixman-devel \
    cairo-devel pango-devel pam-devel libxcrypt-devel pulseaudio-libs-devel libcurl-devel \
    sqlite-devel openssl-devel libsecret-devel mpv-devel ffmpeg-free-devel \
    freetype-devel fontconfig-devel harfbuzz-devel libicu-devel libpng-devel libjpeg-turbo-devel \
    libwebp-devel zlib-ng-compat-devel expat-devel \
    fuse3-devel fuse3 libargon2
# optional
sudo dnf install -y swayidle swaylock wlopm mpv mpv-libs speech-dispatcher tesseract tesseract-langpack-eng hunspell-en acl libbpf-devel
# the WASM toolchain (the scratchpad); with rustup: rustup target add wasm32-unknown-unknown instead of the std
sudo dnf install -y rust-std-static-wasm32-unknown-unknown lld wasm-tools
```

### Debian / Ubuntu (apt)

```bash
sudo apt-get update
sudo apt-get install -y cargo rustc gcc g++ cmake pkg-config clang ninja-build python3 git curl \
    libwayland-dev wayland-protocols libxkbcommon-dev libinput-dev libudev-dev libsystemd-dev \
    libseat-dev libgbm-dev libdrm-dev libegl-dev libgles-dev libpixman-1-dev \
    libcairo2-dev libpango1.0-dev libpam0g-dev libcrypt-dev libpulse-dev libcurl4-openssl-dev \
    libsqlite3-dev libssl-dev libsecret-1-dev libmpv-dev libavformat-dev libavcodec-dev libavutil-dev \
    libfreetype-dev libfontconfig-dev libharfbuzz-dev libicu-dev libpng-dev libjpeg-dev \
    libwebp-dev zlib1g-dev libexpat1-dev \
    libfuse3-dev fuse3 libargon2-1
# optional
sudo apt-get install -y swayidle swaylock wlopm mpv libmpv2 speech-dispatcher tesseract-ocr tesseract-ocr-eng hunspell-en-us acl libbpf-dev
# the WASM toolchain (the scratchpad); with rustup: rustup target add wasm32-unknown-unknown instead of the std
sudo apt-get install -y libstd-rust-dev-wasm32 lld wasm-tools
```

Where `wasm-tools` isn't packaged, `--deps` builds it with `cargo install --locked wasm-tools`.

On apt, `--deps` first checks that each package exists in your release. It
lists any it can't find and installs the rest. The check that follows then
names the libraries that are still missing, so you know which package to look
for under another name.

### What each package is for

| Fedora | Debian / Ubuntu | Needed by |
|---|---|---|
| `cargo`, `rust` | `cargo`, `rustc` | the core (`crates/compositor`, Rust 1.85+) |
| `gcc`, `gcc-c++`, `cmake`, `pkgconf` | `gcc`, `g++`, `cmake`, `pkg-config` | the plugin, libraries and tools (C++20) |
| `clang`, `ninja-build`, `python3`, `git`, `curl` | same names | Skia (`scripts/skia-build.sh`) |
| `wayland-devel`, `wayland-protocols-devel`, `libxkbcommon-devel` | `libwayland-dev`, `wayland-protocols`, `libxkbcommon-dev` | the core and every Wayland client |
| `libinput-devel`, `systemd-devel`, `libseat-devel` | `libinput-dev`, `libudev-dev`, `libsystemd-dev`, `libseat-dev` | the core (input, DRM session); libsystemd for settingsd and the services |
| `mesa-libgbm-devel`, `libdrm-devel`, `mesa-libEGL-devel`, `libglvnd-devel`, `pixman-devel` | `libgbm-dev`, `libdrm-dev`, `libegl-dev`, `libgles-dev`, `libpixman-1-dev` | the renderer; EGL/GLES for the Skia clients |
| `cairo-devel`, `pango-devel`, `pam-devel`, `libxcrypt-devel` | `libcairo2-dev`, `libpango1.0-dev`, `libpam0g-dev`, `libcrypt-dev` | the lock screen, autocorrect, the sign-in helper |
| `pulseaudio-libs-devel`, `libcurl-devel`, `sqlite-devel` | `libpulse-dev`, `libcurl4-openssl-dev`, `libsqlite3-dev` | audio, settings, settingsd |
| `libsecret-devel`, `mpv-devel` | `libsecret-1-dev`, `libmpv-dev` | files-neo; mpv's headers for the video library and the music player (libmpv itself is opened at run time) |
| `ffmpeg-free-devel` | `libavformat-dev`, `libavcodec-dev`, `libavutil-dev` | the music player's tags and covers (stillwater-app) |
| `openssl-devel` | `libssl-dev` | the encrypted app storage (`system/`: OpenSSL 3's headers; at run time libcrypto 3 or 4 and `libargon2` / `libargon2-1`) |
| `freetype-devel`, `fontconfig-devel`, `harfbuzz-devel`, `libicu-devel`, `libpng-devel`, `libjpeg-turbo-devel`, `libwebp-devel`, `zlib-ng-compat-devel`, `expat-devel` | `libfreetype-dev`, `libfontconfig-dev`, `libharfbuzz-dev`, `libicu-dev`, `libpng-dev`, `libjpeg-dev`, `libwebp-dev`, `zlib1g-dev`, `libexpat1-dev` | Skia and the UI libraries |
| `fuse3-devel`, `fuse3`, `libargon2` | `libfuse3-dev`, `fuse3`, `libargon2-1` | Files' Vault (`myshell-vault`) and archives opened as folders (`myshell-archive`): FUSE's headers, `fusermount3` to mount them, Argon2 for a vault's password |
| *optional:* `swayidle` | `swayidle` | idle dimming and suspend |
| *optional:* `swaylock`, `wlopm` | `swaylock`, `wlopm` | the fallback lock; display power |
| *optional:* `mpv`, `mpv-libs` | `mpv`, `libmpv2` | files-neo's video viewer, the music player's playback |
| *optional:* `tesseract`, `tesseract-langpack-eng` | `tesseract-ocr`, `tesseract-ocr-eng` | text recognition (screenshots, files-neo's image viewer) |
| *optional:* `speech-dispatcher` | `speech-dispatcher` | reading aloud, the screen reader |
| *optional:* `hunspell-en` | `hunspell-en-us` | autocorrect's spelling dictionary |
| *optional:* `acl` | `acl` | shared permissions on `/var/lib/stillwater` |
| *optional:* `libbpf-devel` | `libbpf-dev` | netmon, only for `./install.sh --system` |
| *WASM:* `rust-std-static-wasm32-unknown-unknown`, `lld`, `wasm-tools` | `libstd-rust-dev-wasm32`, `lld`, `wasm-tools` | the system plugin packages (the scratchpad, on by default); without them install.sh installs no scratchpad. Rust's wasm32 std, the `wasm-ld` linker (install.sh names it to cargo when rustc has no `rust-lld`), the component tool |

The repository ships two runtime pieces of its own: the icon font, Material
Symbols Rounded, in `data/fonts/`, and the `screen-backlight` script.
`install.sh` installs both.

## 2. Build and install: `./install.sh`

```bash
./install.sh --skia      # the first time: builds Skia into ~/.local/opt/skia-m157 if it isn't there
./install.sh             # later: rebuild and install what changed
```

The script first checks the dependencies. If anything is missing, it stops
with a list and tells you to run `--deps`. Then it builds and installs:

1. Skia, only with `--skia`, and only if `~/.local/opt/skia-m157` doesn't
   already have it. Without Skia, the UI, Settings and files-neo are not built.
2. The Rust core (`cargo build --release`).
3. The C++ build in `build/cpp-install`: the plugin, the libraries and every tool.
4. The stage: everything the install puts in place, in `build/install-tree`
   (no root needed), with a list of its files
   (`share/stillwater-core/manifest.d/core`).
5. The install of that stage to `/usr/local` (`scripts/install-tree.sh`, with
   `sudo`). Only changed files are replaced, each in one step; files an
   earlier install had that this one doesn't are removed; the plugin goes
   last, so a running session reloads it only once everything it needs is in
   place.
6. The session entry `/usr/share/wayland-sessions/stillwater.desktop`, the
   machine settings folder `/var/lib/stillwater`, and the sign-in switch helper.

You can combine the options in any order:

| Option | |
|---|---|
| `--deps` | install and check the packages, then stop |
| `--skia` | build Skia first if it's missing |
| `--system` | also install the machine's root services (`system/install.sh`): userswitch, storage, netmon, scaphandre, and this machine's charge-limit, fan, memory, tuned |
| `--uninstall` | remove what the last install listed (keeps `/var/lib/stillwater`; root services: `stillwater-system-setup remove`) |
| `PREFIX=/usr` | install somewhere other than `/usr/local` |
| `--stage DIR` (or `DESTDIR=DIR`) | build and stage into `DIR` only, for packaging; `scripts/install-tree.sh DIR` installs it later |
| `JOBS=2` | fewer compile jobs (default: the number of cores, at most 4) |
| `MYSHELL_SKIA_DIR=…` | use a Skia installed somewhere else |

On a slow or low-memory machine, use `JOBS=2 SKIA_JOBS=2 ./install.sh --skia`.
To delete Skia's build tree (`~/src/skia`) after it is installed, run
`scripts/skia-build.sh clean`.

## 3. Log in

Log out, then pick **Stillwater** in GDM (or another display manager).

If something is wrong:

- the session log is `~/.local/state/stillwater-core/session.log`
- `stillwater-core msg plugin status` shows the plugin's path and generation

## What gets installed

Under `/usr/local` (`PREFIX`):
- `bin/`: `stillwater-core`, `stillwater-session`, `stillwater-autostart`,
  `screen-backlight`, `stillwater-settingsd`, `stillwater-overlay`,
  `stillwater-account-agent`, `stillwater-settings`, `stillwater-wallpaper-viewer`,
  `stillwater-files-neo`, `myshell-autocorrect`
- `lib/stillwater/libstillwater-interface.so` (the hot-reloaded plugin) and
  `lib/stillwater/settings-plugins/`
- `lib/stillwater/skia/` (Skia's shared libraries)
- `lib/stillwater-core/bin/stillwater-lock`
- `share/stillwater-core/` (protocols, fonts), `share/myshell-autocorrect/`,
  `share/doc/stillwater-core/`, and the desktop, icon, D-Bus and portal files
  for Settings and files-neo
- `libexec/myshell/myshell-userswitchd`, `bin/myshell-user-session.sh`, its units in
  `lib/systemd/system/`, and `/etc/pam.d/myshell-switch` (written for your
  distribution's PAM stack): the switch helper, installed on every run
- `libexec/stillwater/stillwater-system-setup`: turns the root services on and off
  (`activate`, `remove`, `pam on|off|status`)

Outside `/usr/local`: `/usr/share/wayland-sessions/stillwater.desktop`,
`/usr/share/xdg-desktop-portal/portals/filesneo.portal` and `stillwater.portal`, and `/var/lib/stillwater`.

## Troubleshooting

- **The build fails with undefined `video::Player` symbols, or with `'MpvApi' does not name a type`.**
  mpv's headers were installed after the first build. Run `rm -rf build/cpp-install && ./install.sh`.
- **No icons in the UI.** The log says "Material Symbols Rounded not found".
  Check that `/usr/local/share/stillwater-core/fonts/MaterialSymbolsRounded.ttf`
  exists. The UI retries every 2 s, so once the font is installed the icons appear.
- **Brightness keys do nothing.** `screen-backlight` writes to sysfs when it can,
  and otherwise asks logind. Check that it's installed (`which screen-backlight`).
- **`rustc … is too old`.** Install Rust with rustup (`curl https://sh.rustup.rs -sSf | sh`),
  open a new shell, and run `./install.sh` again.

The history of the first install, on Fedora 45, is in
[docs/install-log-fedora45.md](docs/install-log-fedora45.md).
