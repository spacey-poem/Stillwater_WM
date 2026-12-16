# Distribution: one build, installed anywhere

The goal: users install prebuilt binaries (a tarball, then COPR/OBS/AUR packages built from the
same tree); nobody compiles Stillwater on a low-end machine. One build per CPU architecture
(x86_64, aarch64) per release, made in CI inside an old-glibc container.

## The release build (scripts/dist/container.sh)

```bash
scripts/dist/container.sh image             # once: AlmaLinux 9 (glibc 2.34), gcc-toolset-14, Rust
scripts/dist/container.sh build             # build/dist/stillwater-<version>-<arch>.tar.xz (+ -debug, check-libs.txt)
PROFILE=release JOBS=2 scripts/dist/container.sh build   # quicker Rust build, fewer jobs
scripts/dist/container.sh shell             # look around inside, same mounts
```

- `Containerfile`: the build machine. GCC 14 from gcc-toolset-14 (its libstdc++_nonshared.a links
  the C++ library parts newer than GCC 11 into each binary: only GLIBCXX_3.4.29 needed at run
  time); clang for Skia; libwayland 1.22 (built: AlmaLinux's 1.19 lacks wl_surface v6 and wl_seat v9),
  wayland-protocols 1.45 and mpv 0.41's API headers, pinned by checksum.
- `build-release.sh` (inside): builds Skia (`SKIA_PORTABLE=1 scripts/skia-build.sh`: Skia's own ICU
  and libjpeg-turbo, their symbols hidden) and FFmpeg (`ffmpeg-build.sh`) once into the
  `stillwater-el9-deps` volume, copies the working tree (uncommitted changes too), stages with
  `install.sh` (`STILLWATER_CARGO_PROFILE`, `STILLWATER_FFMPEG_DIR`) and `system/install.sh` (the
  portable root services: userswitch, storage, netmon, scaphandre), splits, checks, packs.
- The checkout is mounted read-only: the container never touches this tree's `build/` or `target/`.

## The tarball and its install

```
stillwater-<version>-<arch>/
  install.sh               scripts/install-tree.sh
  runtime-packages.txt     scripts/dist/runtime-packages.txt
  tree/                    the staged install: usr/local/..., usr/share/wayland-sessions/...
```

After installing, `install.sh` runs ldd over what it installed and, for anything missing, prints
the install command for this distribution's packages (`runtime-packages.txt`: required and
recommended, per `/etc/os-release` ID; the root services' libraries are reported apart).

`./install.sh` (asks sudo) puts `tree/` in place; `--system` also turns on the root services the tree
carries; `--uninstall` removes what the last install listed. The same script installs a source
build: `./install.sh` stages into `build/install-tree`, then runs it.

- **Manifests**: `$PREFIX/share/stillwater-core/manifest.d/core` (install.sh's files),
  `system-<service>` (each `system/*/install.sh`), `system-setup`. Each file goes in by rename and
  only when it changed (content and mode), so running programs keep theirs; a file the previous
  manifest listed and the tree no longer has is removed; the interface layer goes last (hot reload).
  Then the state folder (`/var/lib/stillwater`), the icon cache and SELinux labels.
- **The root services** (`system/`): `lib.sh` stages each service's files (`PREFIX`, `DESTDIR`);
  `setup.sh`, installed as `$PREFIX/libexec/stillwater/stillwater-system-setup`, turns them on
  (`activate`, `remove`, `pam on|off|status`). Units, udev rules, tmpfiles, sysctl and zram
  drop-ins go to `$PREFIX/lib/...` for `/usr` and `/usr/local` (systemd reads both), else `/etc`.
  Paths in units are filled in at staging (`@LIBEXECDIR@`), paths in the daemons at compile time
  (`STILLWATER_BINDIR`). `/etc/pam.d/myshell-switch` is written at activation for the
  distribution's stack (password-auth + postlogin, common-*, system-login). Storage's PAM lines go
  through an authselect custom profile or a pam-auth-update profile (docs/storage.md), never into
  another package's file. Activation moves an older install's files out of `/etc/systemd/system`,
  `/opt/myshell` and the system PAM folder.
- **charge-limit, fan, memory, tuned** are one machine's tuning (a Chromebook EC, its memory and
  power): installed only from a checkout (`system/install.sh` with no arguments, live), never in a
  release.
- **The icon font** is in the repository (`data/fonts/`): the build needs no network (COPR, OBS).

## Tested on clean distributions: smoke-test.sh, CI

```bash
scripts/dist/smoke-test.sh build/dist/stillwater-<version>-x86_64.tar.xz        # all six
scripts/dist/smoke-test.sh TARBALL docker.io/library/debian:12                  # one
```

In a clean container of each target (Debian 12 and 13, Ubuntu 24.04, Fedora 43 and 45, Arch):
installs only the *required* packages from `runtime-packages.txt`, runs the tarball's
`install.sh` (it must report nothing missing), checks every file in the core's manifest resolves
its libraries, then, when the machine has a GPU render node, starts the installed session as an
ordinary account (`stillwater-session` with `STILLWATER_CORE_BACKEND=headless`): the plugin must
load, the core, settingsd and files-neo must still run after the start, the session log must
have no load failures or crashes, and a screenshot is kept. Results per distribution in
`build/dist/smoke/<image>/` (result.txt, install.log, session.log, headless.png, processes.txt).

`.github/workflows/release.yml`: on a `v*` tag or by hand (profile dist or release). The build
job runs `container.sh image` and `container.sh build` (`DEPS_DIR` on the Actions cache: Skia
and FFmpeg build once per change to their scripts), then the smoke job runs on each distribution
(hosted runners have no GPU: install and library checks only), then a tag gets a draft GitHub
release with the tarballs.

## Tools (scripts/dist/)

```bash
./install.sh --stage build/stage            # stage a full install (no root, touches nothing else)
scripts/dist/split-debuginfo.sh build/stage # strip in place; debug info to build/stage.debug
scripts/dist/check-libs.sh build/stage      # would it load on other distributions?
cargo build --profile dist                  # CI's Rust build (fat LTO; target/dist/)
```

- `check-libs.sh` (like auditwheel): every library a file needs is a system library
  (`scripts/dist/system-libs.txt`, sonames every target distribution ships) or carried in the tree
  and reached through the file's rpath; rpaths are `$ORIGIN/...` or inside the tree's own prefix;
  symbol versions no newer than `--glibc 2.34 --glibcxx 3.4.29 --cxxabi 1.3.13` (AlmaLinux 9 with
  GCC 11's libstdc++, the build container). Exit 1 on any problem.
- `split-debuginfo.sh`: Fedora-style split: `<path>.debug` beside a `.gnu_debuglink`; unpack the
  debug tree under `/usr/lib/debug`. Idempotent.
- `[profile.dist]` (Cargo.toml): release + fat LTO, one codegen unit, line tables only. install.sh
  keeps `release` (fat LTO takes hours on a small laptop).

## Rpaths

Programs and the settings plugins find Skia through `$ORIGIN` (`bin/` → `../lib/stillwater/skia`,
`settings-plugins/` → `../skia`). The interface layer cannot: the core dlopens a *copy* of it from
`$XDG_RUNTIME_DIR` (hot reload), so it gets the absolute `$PREFIX/lib/stillwater/skia`
(`MYSHELL_PLUGIN_SKIA_RPATH`). It also compiles in `MYSHELL_PROTOCOLS_DIR` and `MYSHELL_WASM_LIB`,
so the tree is built for one prefix (`/usr` for packages). `STILLWATER_PREFIX` (CMake) gives the
plugin and the system daemons `STILLWATER_BINDIR`; several `/usr/local/...` literals in the code
(trusted_so.cpp, desktop_widget_registry.cpp, files-neo's plugin dirs, ime_store.cpp) still assume
`/usr/local` and need the same define.

## Libraries the release does not take from the system

| Library | What it was for | Now |
|---|---|---|
| OpenSSL (files-neo) | SHA-1 archive ids, PKCE SHA-256, vault PIN PBKDF2, random bytes | `tools/files-neo/digest.cpp` on GLib + `getrandom()`; byte-identical (`digest_test`: published vectors; checked against `openssl kdf`) |
| tesseract, leptonica (files-neo) | OCR in the image viewer | the `tesseract` program (`tesseract stdin stdout`), as the screenshot OCR already ran it: optional, any version |
| libmpv (stillwater-app) | music playback | `libs/video`'s loader (dlopen `libmpv.so.2`); without it: no playback, the library still works |
| FFmpeg (stillwater-app) | tags, durations, covers | dlopen(RTLD_LOCAL) of the major version the headers describe: the system's `libavformat.so.N` in a native build, the release's own `libavformat_sw.so.N` (`ffmpeg-build.sh`: demuxers only, ~3 MB) in `lib/stillwater/ffmpeg`. Local and `_sw`-named so libmpv's FFmpeg and ours never bind to each other |
| libcrypt (lock) | the PIN's yescrypt hash | dlopen `libcrypt.so.2`, else `.so.1` (Debian's name for the same libxcrypt) |
| libcrypt (plugin) | nothing | link dropped |
| OpenSSL (storage) | Argon2id (OpenSSL 3.2+), AES-256-GCM, HMAC-SHA512 | Argon2id: `argon2id_hash_raw` from libargon2, dlopened (cryptsetup's dependency everywhere). The rest: libcrypto dlopened, `.so.4` (Fedora 45+) then `.so.3` (Debian 12's 3.0 on), the same twelve functions in both (`keystore.cpp`). Key files are byte-compatible across all of them; the PAM module needs no OpenSSL (`explicit_bzero`) |
| libfuse3 (archive, vault) | archives and vaults as folders | static 3.16.2 in the container build: the soname is `.so.3` on some targets, `.so.4` on others (Fedora 45, Arch). `fusermount3` stays the system's (the fuse3 package) |
| ICU, libjpeg (Skia) | text, JPEG | compiled into Skia (portable build), symbols hidden |

## Source rules the old build machine enforces

- **Wayland binds**: cap every bind by the run-time library's own `wl_X_interface.version` as well
  as the compositor's offer and the code's maximum (the `BIND` macros in files-neo, Settings and
  stillwater-app; the wallpaper viewer). Built with 1.22 headers, a binary on Debian 12 (1.21)
  must not bind `wl_compositor` v6 or `wl_seat` v9: libwayland would get events it can't decode.
- **libcurl**: AlmaLinux has 7.76. Protocol limits go through `stillwater::curl::httpOnly()`
  (`libs/util/util/curl_compat.hpp`), not `CURLOPT_PROTOCOLS_STR` (7.85).
- **GCC 14**: the container's compiler is older than Fedora's; the release build is the test.
- **Kernel headers 5.14, glibc 2.34**: newer kernel API is defined from the kernel's ABI when the
  headers lack it (netmon's fanotify pidfd, with a fallback when the kernel refuses it), and
  `<linux/fs.h>` comes after `<sys/mount.h>` (they clash the other way round before glibc 2.36).
- **Libraries whose soname differs between distributions** (OpenSSL 3/4, libcrypt 1/2, libmpv,
  FFmpeg) are opened with dlopen, never linked.
- **Rpaths of binaries copied from the build tree** (install.sh installs most from there): set
  `BUILD_WITH_INSTALL_RPATH`, or the build rpath (the container's `/usr/local/lib64`) ships.

## Where it stands (December 2026)

Container build (AlmaLinux 9, release profile): **all 32 ELF files pass** `check-libs.sh` (glibc
<= 2.34, GLIBCXX <= 3.4.29, CXXABI <= 1.3.13, every library on the system list or in the tree),
the root services included. The tarball is 30 MB (xz; 99 MB unpacked after the split), its debug
info 39 MB.

The tarball's `./install.sh --system`, tested in systemd containers of Debian 12 and Fedora 45:
every binary resolves its libraries; the units load from `/usr/local/lib/systemd/system`, the
sockets are enabled and active, myshell-userswitchd and stillwater-storaged start (storaged with
OpenSSL 3.0 on Debian, 4.0 on Fedora); `/etc/pam.d/myshell-switch` comes out with common-* on
Debian and password-auth + postlogin on Fedora; `pam on` goes through pam-auth-update and
through an authselect custom profile; a second install changes 0 files; `--uninstall` stops the
services, undoes PAM (authselect back to `local`) and leaves nothing under `/usr/local`. Not
tested there: a real sign-in (GDM) and netmon's eBPF on a real kernel.

The smoke test (release profile, this laptop's GPU): **6 of 6 pass**: Debian 12, Debian 13,
Ubuntu 24.04, Fedora 43, Fedora 45, Arch. With only the required packages, the session comes up
headless as an ordinary account in each and draws the full desktop. The apt names work on the
t64 releases (Debian 13, Ubuntu 24.04) through their Provides.

Before, the Fedora 45 build: 24 ELF files, 1 portable; staged tree 295 MB → 86 MB
after the split (the core 112 MB → 15 MB; 48 MB of debug info). The remaining failures there are
glibc 2.38–2.44 and GLIBCXX 3.4.30–3.4.32 symbol versions, which the container build removes.

## Next

1. Run the workflow on GitHub once (it has only been run locally, piece by piece) and time the
   dist profile on a hosted runner.
2. aarch64: the same container on an ARM runner or VM.
3. Packages: the COPR question (from source, Skia in the source RPM, or the prebuilt tree).
