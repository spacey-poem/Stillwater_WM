#!/usr/bin/env bash
# Builds and installs Stillwater (the Smithay core, the hot-reloaded Skia C++ UI plugin,
# Settings, files-neo, settingsd, overlay, account-agent, lock, and the GDM session entry).
# The session setup is data/myshell-core-autostart. The machine's root services
# (sign-in helper, charge limit, fan, memory, tuned, netmon) are system/install.sh, or
# ./install.sh --system for both.
#
#   ./install.sh --deps          install the build and runtime packages (dnf or apt), check
#                                them, and stop. Run it first on a new machine (INSTALL.md)
#   ./install.sh                 build (release) and install to /usr/local
#   ./install.sh --skia          also build Skia first if it isn't there
#                                (scripts/skia-build.sh: ~15 min on a fast machine,
#                                hours on a slow one)
#   ./install.sh --system        also all of the machine's root services (system/install.sh); without it
#                                the switch helper, app storage and those already here are updated
#   ./install.sh --uninstall     remove what was installed (its manifest)
#   ./install.sh --stage DIR     build and stage into DIR only: no root, nothing on this machine
#                                changes (packages; scripts/install-tree.sh DIR installs it later)
#   PREFIX=/usr ./install.sh     another prefix
#   DESTDIR=pkg ./install.sh     the same as --stage pkg
#   JOBS=2 ./install.sh          fewer parallel compile jobs (default: nproc, at most 4)
#   STILLWATER_CARGO_PROFILE=dist   the Rust build's profile (default release; dist: the
#                                prebuilt releases', docs/distribution.md)
#   STILLWATER_FFMPEG_DIR=DIR    carry this FFmpeg (scripts/dist/ffmpeg-build.sh: libavformat_sw.so.N)
#                                in $PREFIX/lib/stillwater/ffmpeg for the music library, instead
#                                of opening the system's (prebuilt releases)
#
# Options combine in any order (./install.sh --skia --system). Before building, the script
# checks every library the build needs and stops with the list of missing ones.
#
# Two halves: this script builds as you and stages every file into build/install-tree (with
# a manifest, $PREFIX/share/stillwater-core/manifest.d/core); scripts/install-tree.sh then
# installs that tree as root. A prebuilt release is such a tree with install-tree.sh as its
# install.sh. Every file goes to its place by rename, only when it changed: a running program
# keeps the file it has, and the running session's core reloads the plugin in place (hot
# reload). The core, the session script and the lock take effect at the next login.

set -euo pipefail

cd "$(dirname "$0")"
PREFIX=${PREFIX:-/usr/local}
DESTDIR=${DESTDIR:-}
# Display managers only look in the system's own session directory.
SESSION_DIR=${SESSION_DIR:-/usr/share/wayland-sessions}
PROTOCOLS_DIR="$PREFIX/share/stillwater-core/protocols"
SKIA_DIR=${MYSHELL_SKIA_DIR:-$HOME/.local/opt/skia-m157}
SKIA_LIB_DIR="$PREFIX/lib/stillwater/skia"
STATE_DIR=${STILLWATER_STATE_DIR:-${MYSHELL_STATE_DIR:-/var/lib/stillwater}}
CARGO_PROFILE=${STILLWATER_CARGO_PROFILE:-release}
CARGO_OUT=target/$CARGO_PROFILE
FFMPEG_DIR=${STILLWATER_FFMPEG_DIR:-}
FFMPEG_LIB_DIR="$PREFIX/lib/stillwater/ffmpeg"
# The bundled FFmpeg's headers (pkg-config: libavformat.pc beside its libavformat_sw.pc).
[ -n "$FFMPEG_DIR" ] && export PKG_CONFIG_PATH="$FFMPEG_DIR/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

SUDO=""
[ "$(id -u)" -eq 0 ] || SUDO="sudo"   # only --deps uses it: the install itself is install-tree.sh's

opt_deps="" opt_skia="" opt_system="" opt_uninstall="" opt_stage="$DESTDIR"
while [ $# -gt 0 ]; do
    case "$1" in
        --deps) opt_deps=1 ;;
        --skia) opt_skia=1 ;;
        --system) opt_system=1 ;;
        --uninstall) opt_uninstall=1 ;;
        --stage) opt_stage=${2:?--stage DIR}; shift ;;
        --stage=*) opt_stage=${1#--stage=} ;;
        -h|--help) sed -n '2,/^$/s/^# \{0,1\}//p' "$0"; exit 0 ;;
        *) echo "unknown option: $1 (./install.sh --help)" >&2; exit 2 ;;
    esac
    shift
done

if [ -n "$opt_uninstall" ]; then
    exec scripts/install-tree.sh --uninstall
fi

# ---- Dependencies --------------------------------------------------------------------------
# The package lists. INSTALL.md says what each one is for; keep the two in step.
# Build: every one is required (the build stops without it). Optional (runtime programs, and
# libbpf for --system's netmon): installed when the distribution has them, else skipped.
dnf_build=(
    cargo rust gcc gcc-c++ cmake pkgconf clang ninja-build python3 git curl
    wayland-devel wayland-protocols-devel libxkbcommon-devel libinput-devel systemd-devel
    libseat-devel mesa-libgbm-devel libdrm-devel mesa-libEGL-devel libglvnd-devel pixman-devel
    cairo-devel pango-devel pam-devel libxcrypt-devel pulseaudio-libs-devel libcurl-devel
    sqlite-devel openssl-devel libsecret-devel mpv-devel ffmpeg-free-devel
    freetype-devel fontconfig-devel harfbuzz-devel libicu-devel libpng-devel libjpeg-turbo-devel
    libwebp-devel zlib-ng-compat-devel expat-devel patchelf
    fuse3-devel fuse3 libargon2 pipewire-devel
)
dnf_optional=(speech-dispatcher swayidle swaylock wlopm mpv mpv-libs tesseract tesseract-langpack-eng hunspell-en acl libbpf-devel libmysofa)
apt_build=(
    cargo rustc gcc g++ cmake pkg-config clang ninja-build python3 git curl
    libwayland-dev wayland-protocols libxkbcommon-dev libinput-dev libudev-dev libsystemd-dev
    libseat-dev libgbm-dev libdrm-dev libegl-dev libgles-dev libpixman-1-dev
    libcairo2-dev libpango1.0-dev libpam0g-dev libcrypt-dev libpulse-dev libcurl4-openssl-dev
    libsqlite3-dev libssl-dev libsecret-1-dev libmpv-dev libavformat-dev libavcodec-dev libavutil-dev
    libfreetype-dev libfontconfig-dev libharfbuzz-dev libicu-dev libpng-dev libjpeg-dev
    libwebp-dev zlib1g-dev libexpat1-dev patchelf
    libfuse3-dev fuse3 libargon2-1 libpipewire-0.3-dev
)
apt_optional=(speech-dispatcher swayidle swaylock wlopm mpv libmpv2 tesseract-ocr tesseract-ocr-eng hunspell-en-us acl libbpf-dev libmysofa1)
# The WASM toolchain for the system plugin packages (the scratchpad, on by default): Rust's wasm32
# std, a wasm linker, wasm-tools. With rustup, its own wasm32 target instead of the distribution's std.
dnf_wasm=(rust-std-static-wasm32-unknown-unknown lld wasm-tools)
apt_wasm=(libstd-rust-dev-wasm32 lld wasm-tools)

# pkg-config modules the build looks up (the Rust core's, then the C++ build's).
pc_modules=(
    wayland-server wayland-client wayland-egl wayland-protocols xkbcommon libinput libudev
    libseat gbm libdrm pixman-1 egl glesv2 libsystemd cairo pangocairo libcrypt libpulse
    libcurl sqlite3 freetype2 harfbuzz libsecret-1 zlib mpv libavformat libavcodec libavutil
    fuse3 libpipewire-0.3
)
# Only Skia's own build needs these.
pc_skia=(fontconfig icu-uc libpng libjpeg libwebp)

# Reports what is missing; returns 1 when the build can't go ahead.
check_deps() {
    local missing=() tools=() m need_skia=$1
    for m in cargo rustc cmake pkg-config wayland-scanner; do
        command -v "$m" >/dev/null || tools+=("$m")
    done
    if [ -n "$need_skia" ]; then
        for m in clang ninja python3 git; do command -v "$m" >/dev/null || tools+=("$m"); done
    fi
    if command -v pkg-config >/dev/null; then
        local mods=("${pc_modules[@]}")
        [ -n "$need_skia" ] && mods+=("${pc_skia[@]}")
        for m in "${mods[@]}"; do pkg-config --exists "$m" || missing+=("$m"); done
    fi
    [ -f /usr/include/security/pam_appl.h ] || missing+=("pam (security/pam_appl.h)")
    if command -v rustc >/dev/null; then
        local v; v=$(rustc --version | sed -n 's/^rustc \([0-9]*\.[0-9]*\).*/\1/p')
        if [ -n "$v" ] && [ "$(printf '%s\n1.85\n' "$v" | sort -V | head -n1)" != "1.85" ]; then
            echo "error: rustc $v is too old: the core needs 1.85 or newer." >&2
            echo "       Install Rust with rustup (https://rustup.rs), or use a newer release (Debian 13+, Ubuntu 25.04+)." >&2
            return 1
        fi
    fi
    if [ ${#tools[@]} -gt 0 ] || [ ${#missing[@]} -gt 0 ]; then
        [ ${#tools[@]} -gt 0 ] && echo "missing programs: ${tools[*]}" >&2
        [ ${#missing[@]} -gt 0 ] && echo "missing libraries (pkg-config): ${missing[*]}" >&2
        echo "Install them first: ./install.sh --deps (see INSTALL.md)" >&2
        return 1
    fi
    for m in swayidle; do
        command -v "$m" >/dev/null || echo "note: $m not found: install it before logging in (idle dimming and suspend)" >&2
    done
    return 0
}

if [ -n "$opt_deps" ]; then
    skipped=()
    if command -v dnf >/dev/null; then
        echo "==> Installing the build packages (dnf)"
        $SUDO dnf install -y "${dnf_build[@]}"
        echo "==> Installing the runtime packages (dnf)"
        for p in "${dnf_optional[@]}"; do
            rpm -q "$p" >/dev/null 2>&1 || $SUDO dnf install -y -q "$p" || skipped+=("$p")
        done
    elif command -v apt-get >/dev/null; then
        echo "==> Installing the build packages (apt)"
        $SUDO apt-get update
        # A name this release doesn't have would fail the whole line: name it and go on
        # (the check below then says which library is still missing).
        avail=() unknown=()
        for p in "${apt_build[@]}"; do
            if apt-cache show "$p" >/dev/null 2>&1; then avail+=("$p"); else unknown+=("$p"); fi
        done
        [ ${#unknown[@]} -gt 0 ] && echo "note: not in this release's repositories: ${unknown[*]}" >&2
        $SUDO apt-get install -y "${avail[@]}"
        echo "==> Installing the runtime packages (apt)"
        for p in "${apt_optional[@]}"; do
            if apt-cache show "$p" >/dev/null 2>&1; then
                $SUDO apt-get install -y -q "$p" || skipped+=("$p")
            else
                skipped+=("$p")
            fi
        done
    else
        echo "No dnf or apt-get here: install the packages in INSTALL.md by hand." >&2
        exit 1
    fi
    echo "==> Installing the WASM toolchain (the scratchpad and other system plugin packages)"
    wasm_pkgs=()
    if command -v dnf >/dev/null; then wasm_pkgs=("${dnf_wasm[@]}"); else wasm_pkgs=("${apt_wasm[@]}"); fi
    if command -v rustup >/dev/null && rustup which rustc >/dev/null 2>&1; then
        # rustup's toolchain: its own wasm32 std, and its rust-lld; the distribution's std wouldn't match.
        rustup target add wasm32-unknown-unknown || skipped+=("rustup target wasm32-unknown-unknown")
        wasm_pkgs=("${wasm_pkgs[@]:1}")
    fi
    for p in "${wasm_pkgs[@]}"; do
        if command -v dnf >/dev/null; then
            rpm -q "$p" >/dev/null 2>&1 || $SUDO dnf install -y -q "$p" || skipped+=("$p")
        elif apt-cache show "$p" >/dev/null 2>&1; then
            $SUDO apt-get install -y -q "$p" || skipped+=("$p")
        else
            skipped+=("$p")
        fi
    done
    if ! command -v wasm-tools >/dev/null && [ ! -x "$HOME/.cargo/bin/wasm-tools" ]; then
        echo "  wasm-tools isn't packaged here: building it (cargo install, a few minutes)"
        cargo install --locked wasm-tools || skipped+=("wasm-tools (cargo install --locked wasm-tools)")
    fi
    [ ${#skipped[@]} -gt 0 ] && echo "note: optional packages not installed: ${skipped[*]} (INSTALL.md says what each is for)" >&2
    echo "==> Checking"
    if check_deps 1; then
        echo "All dependencies are in place. Next: ./install.sh --skia (first time) or ./install.sh"
        exit 0
    fi
    exit 1
fi

# Run as yourself: install-tree.sh asks for sudo when it installs. Under sudo, $HOME is root's
# (Ubuntu's sudo resets it), so Skia would be built into /root/.local/opt and a later run as
# yourself would not find it, and build/ would belong to root.
if [ "$(id -u)" -eq 0 ] && [ -n "${SUDO_USER:-}" ] && [ "$SUDO_USER" != root ]; then
    echo "error: run ./install.sh as yourself, without sudo: it asks for sudo when it installs." >&2
    echo "       (Under sudo, Skia would go to root's home and the next run would not find it.)" >&2
    exit 1
fi

# Left over from an earlier run under sudo: build output owned by root. Cargo would stop with
# "Permission denied (os error 13)" on target/<profile>/.cargo-lock, CMake on build/cpp-install.
# Only what this script writes and rebuilds, only when root owns something in it.
if [ "$(id -u)" -ne 0 ]; then
    stale=()
    for d in "$CARGO_OUT" build/cpp-install build/install-tree build/system; do
        [ -e "$d" ] || continue
        [ -n "$(find "$d" -user 0 -print -quit 2>/dev/null)" ] && stale+=("$d")
    done
    if [ ${#stale[@]} -gt 0 ]; then
        echo "==> Deleting build output an earlier sudo run left owned by root: ${stale[*]}"
        $SUDO rm -rf -- "${stale[@]}"
    fi
fi

need_skia=""
[ ! -f "$SKIA_DIR/lib/cmake/Skia/SkiaConfig.cmake" ] && [ -n "$opt_skia" ] && need_skia=1
check_deps "$need_skia" || exit 1

if [ ! -f "$SKIA_DIR/lib/cmake/Skia/SkiaConfig.cmake" ]; then
    if [ -n "$opt_skia" ]; then
        echo "==> Building Skia into $SKIA_DIR (scripts/skia-build.sh)"
        if ! SKIA_PREFIX="$SKIA_DIR" scripts/skia-build.sh all; then
            echo "error: Skia did not build (above). Nothing was installed. Fix that and run ./install.sh --skia again." >&2
            exit 1
        fi
    else
        # The plugin draws the whole UI with Skia: without it the session starts with nothing
        # on screen. Never install that by accident.
        echo "error: no Skia in $SKIA_DIR: the UI (the bar, the dock, the desktop), Settings and" >&2
        echo "       files-neo are drawn with it, so the session would have no UI. Build it with" >&2
        echo "       ./install.sh --skia (once), or point MYSHELL_SKIA_DIR at a Skia you have." >&2
        exit 1
    fi
fi

echo "==> Building Stillwater core (release)"
cargo build --profile "$CARGO_PROFILE" -p stillwater-core -p stillwater-between -p stillwater-capture -p stillwater-pictures -p stillwater-lock-view --locked 2>/dev/null || cargo build --profile "$CARGO_PROFILE" -p stillwater-core -p stillwater-between -p stillwater-capture -p stillwater-pictures -p stillwater-lock-view

echo "==> Building the plugin runtime (wasmtime: third-party plugins and plugin apps)"
wasm_ok=1
cargo build --profile "$CARGO_PROFILE" -p stillwater-wasm --locked 2>/dev/null || cargo build --profile "$CARGO_PROFILE" -p stillwater-wasm || wasm_ok=0
[ "$wasm_ok" = 1 ] || echo "note: the plugin runtime did not build: no plugin (the scratchpad included) runs" >&2

echo "==> Building C++ plugin, UI libraries, and tools (single CMake build)"
JOBS=${JOBS:-$(nproc)}
[ "$JOBS" -gt 4 ] && JOBS=4
# Skia's rpath: relative to each program ($ORIGIN, written for bin/; the settings plugins adjust it
# for lib/stillwater/settings-plugins/), so the build machine's paths stay out of the binaries.
# :STRING, not the variable's PATH type: CMake would turn a relative PATH into an absolute one.
# The interface layer alone gets the absolute installed path: the core loads a copy of it from
# $XDG_RUNTIME_DIR (hot reload), where $ORIGIN would point.
mkdir -p build
cmake -S . -B build/cpp-install -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DMYSHELL_DEV_OVERRIDES=OFF \
    -DMYSHELL_PROTOCOLS_DIR="$PROTOCOLS_DIR" \
    -DMYSHELL_SKIA_DIR="$SKIA_DIR" -DMYSHELL_SKIA_RPATH:STRING='$ORIGIN/../lib/stillwater/skia' \
    -DMYSHELL_PLUGIN_SKIA_RPATH="$SKIA_LIB_DIR" -DSTILLWATER_PREFIX="$PREFIX" \
    -DSTILLWATER_AUTOCORRECT_DATA="$PREFIX/share/myshell-autocorrect" \
    -DMYSHELL_WASM_LIB="$PREFIX/lib/stillwater/libstillwater_wasm.so" \
    -DMYSHELL_FFMPEG_SUFFIX="${FFMPEG_DIR:+_sw}" \
    -DMYSHELL_FFMPEG_RPATH:STRING="${FFMPEG_DIR:+\$ORIGIN/../lib/stillwater/ffmpeg}" >build/cpp-configure.log 2>&1 || {
    tail -n 30 build/cpp-configure.log >&2
    echo "error: CMake could not configure the C++ build (build/cpp-configure.log)" >&2
    exit 1
}
grep "stillwater " build/cpp-configure.log || true
cmake --build build/cpp-install -j"$JOBS"

# The plugin must have the UI in it (it links libskia): a cache from a configure that ran
# before Skia was there, or a Skia CMake could not use, builds one without it, silently.
if ! readelf -dW build/cpp-install/plugin/stillwater/libstillwater-interface.so | grep -q 'libskia\.so'; then
    echo "error: the plugin was built without Skia (CMake did not take $SKIA_DIR), so it has no UI." >&2
    echo "       Nothing was installed. Delete build/cpp-install and run ./install.sh again;" >&2
    echo "       look for 'stillwater ui:' in the configure output." >&2
    exit 1
fi

settings_bin=""
if [ -x build/cpp-install/tools/settings/stillwater-settings ]; then
    settings_bin=build/cpp-install/tools/settings/stillwater-settings
else
    echo "note: no Skia in $SKIA_DIR: stillwater-settings is not built (./install.sh --skia)" >&2
fi

files_bin=""
if [ -x build/cpp-install/tools/files-neo/stillwater-files-neo ]; then
    files_bin=build/cpp-install/tools/files-neo/stillwater-files-neo
fi

# ---- Stage ---------------------------------------------------------------------------------
# Every file into $STAGE at its final path, listed in the manifest. Nothing here needs root or
# touches the machine: scripts/install-tree.sh installs the tree.
if [ -n "$opt_stage" ]; then
    STAGE=$(mkdir -p "$opt_stage" && cd "$opt_stage" && pwd)
else
    STAGE=$PWD/build/install-tree
    rm -rf "$STAGE"   # a fresh tree each time: install-tree.sh compares contents, not dates
fi
MANIFEST_DIR="$PREFIX/share/stillwater-core/manifest.d"
staged=()

put() {  # MODE SRC DEST
    install -D -m"$1" "$2" "$STAGE$3"
    staged+=("$3")
}
put_sed() {  # MODE SRC DEST SED-SCRIPT
    local tmp; tmp=$(mktemp)
    sed "$4" "$2" >"$tmp"
    put "$1" "$tmp" "$3"
    rm -f "$tmp"
}

echo "==> Staging Stillwater ($PREFIX) in $STAGE"
put 755 "$CARGO_OUT/stillwater-core" "$PREFIX/bin/stillwater-core"
put 755 "$CARGO_OUT/stillwater-between" "$PREFIX/bin/stillwater-between"
put 755 "$CARGO_OUT/stillwater-capture" "$PREFIX/bin/stillwater-capture"
put 755 "$CARGO_OUT/stillwater-pictures" "$PREFIX/bin/stillwater-pictures"
put 755 data/stillwater-session "$PREFIX/bin/stillwater-session"
put 755 data/stillwater-autostart "$PREFIX/bin/stillwater-autostart"
# An account's first settings (the look, the bar, the clock format), copied once by the session.
put 755 data/stillwater-first-run "$PREFIX/bin/stillwater-first-run"
put 644 data/defaults/TelemetryService.conf "$PREFIX/share/stillwater-core/defaults/TelemetryService.conf"
put 644 data/defaults/shell_layout "$PREFIX/share/stillwater-core/defaults/shell_layout"
# Brightness (keys, top bar, idle dim): sysfs when writable, else logind (no root).
put 755 data/screen-backlight "$PREFIX/bin/screen-backlight"
put 755 data/kbd-backlight "$PREFIX/bin/kbd-backlight"
put 755 build/cpp-install/tools/lock/stillwater-lock "$PREFIX/lib/stillwater-core/bin/stillwater-lock"
put 755 build/cpp-install/tools/face-presence/stillwater-face-presence "$PREFIX/lib/stillwater-core/bin/stillwater-face-presence"
# What draws the lock and login screens, in a process shut off from everything (found beside the lock), and their themes.
put 755 "$CARGO_OUT/stillwater-lock-view" "$PREFIX/lib/stillwater-core/bin/stillwater-lock-view"
for f in crates/lock-view/themes/*.json; do
    put 644 "$f" "$PREFIX/share/stillwater/lock-themes/${f##*/}"
done
# Browser tabs in the dock menu and the palette: the extension (load it unpacked from
# $PREFIX/share/stillwater/chrome-tabs-extension; its key fixes its id) and its native messaging
# host, which Chrome and Chromium find only in their own folders under /etc.
tabs_bridge="$PREFIX/lib/stillwater-core/bin/stillwater-chrome-tabs-bridge"
put 755 build/cpp-install/tools/chrome-tabs/stillwater-chrome-tabs-bridge "$tabs_bridge"
for d in /etc/opt/chrome/native-messaging-hosts /etc/chromium/native-messaging-hosts; do
    put_sed 644 tools/chrome-tabs/org.myshell.chrometabs.json "$d/org.myshell.chrometabs.json" "s#@BRIDGE@#$tabs_bridge#"
done
for f in manifest.json background.js; do
    put 644 "tools/chrome-tabs/extension/$f" "$PREFIX/share/stillwater/chrome-tabs-extension/$f"
done
# Autocorrect: the input-method daemon and the scripts Settings and the session run.
put 755 build/cpp-install/tools/autocorrect/myshell-autocorrect "$PREFIX/bin/myshell-autocorrect"
for f in en_US.freq fixes.txt keyboard.json rules.json dicts/biomedical.dic; do   # the built-in's English
    put 644 "tools/autocorrect/data/$f" "$PREFIX/share/myshell-autocorrect/$f"
done
for f in install-medical-dict.sh sync-enchant-dict.sh; do
    put 755 "tools/autocorrect/data/$f" "$PREFIX/share/myshell-autocorrect/$f"
done
put 755 build/cpp-install/tools/settingsd/stillwater-settingsd "$PREFIX/bin/stillwater-settingsd"
put 755 build/cpp-install/tools/overlay/stillwater-overlay "$PREFIX/bin/stillwater-overlay"
# Screen sharing: xdg-desktop-portal-wlr's chooser is the compositor's share picker. Its config
# under this session's desktop name, for every account (the session also copies it into the
# person's own config, where a config of theirs would otherwise come first).
put 755 build/cpp-install/tools/cast-picker/stillwater-cast-picker "$PREFIX/bin/stillwater-cast-picker"
# (711, as Settings, stillwater-app and Files: it opens sealed settings, so nobody looks into it: docs/storage.md.)
put 711 build/cpp-install/tools/web-agent/stillwater-web-agent "$PREFIX/bin/stillwater-web-agent"
# What a window plays, heard from its side of the screen (docs/spatial-audio-plan.md; the engine is packages/spatial, below; on headphones, off as shipped, with the ears libmysofa has)
if [ -x build/cpp-install/tools/spatial/stillwater-spatial ]; then
    put 755 build/cpp-install/tools/spatial/stillwater-spatial "$PREFIX/bin/stillwater-spatial"
else
    echo "note: no libpipewire-0.3 (libpipewire-0.3-dev / pipewire-devel): stillwater-spatial isn't built; sound can't follow windows" >&2
fi
# Reading out, and dictation (docs/speech.md): by Speech Dispatcher, and by an engine the person chooses
put 755 build/cpp-install/tools/speech/stillwater-reader "$PREFIX/bin/stillwater-reader"
put 755 build/cpp-install/tools/speech/stillwater-dictate "$PREFIX/bin/stillwater-dictate"
put_sed 644 data/xdpw.conf "$PREFIX/share/stillwater-core/xdpw.conf" "s#@BINDIR@#$PREFIX/bin#"
put_sed 644 data/xdpw.conf /etc/xdg/xdg-desktop-portal-wlr/MyShellCore "s#@BINDIR@#$PREFIX/bin#"
# Remote control: the RemoteDesktop portal's backend. D-Bus starts it on each account's bus; the
# compositor takes requests only from this very file beside it (glue/remote_desktop_glue.cpp).
put 755 build/cpp-install/tools/remote-desktop/stillwater-remote-desktop "$PREFIX/bin/stillwater-remote-desktop"
put_sed 644 tools/remote-desktop/data/org.freedesktop.impl.portal.desktop.stillwater.service \
    "$PREFIX/share/dbus-1/services/org.freedesktop.impl.portal.desktop.stillwater.service" "s#@BINDIR@#$PREFIX/bin#"
put 644 tools/remote-desktop/data/stillwater.portal /usr/share/xdg-desktop-portal/portals/stillwater.portal
put 755 build/cpp-install/tools/account-agent/stillwater-account-agent "$PREFIX/bin/stillwater-account-agent"
[ -f data/stillwater-settings.desktop ] && put 644 data/stillwater-settings.desktop "$PREFIX/share/applications/stillwater-settings.desktop"
# Settings' own icon (the desktop entry's Icon=stillwater-settings), so it never depends on the icon theme.
put 644 data/stillwater-settings.svg "$PREFIX/share/icons/hicolor/scalable/apps/stillwater-settings.svg"

# Skia's libraries, for the plugin and the Settings/files-neo apps.
if [ -n "$settings_bin" ] || [ -n "$files_bin" ] || grep -q MYSHELL_HAVE_SKIA build/cpp-install/CMakeCache.txt 2>/dev/null || ldd build/cpp-install/plugin/stillwater/libstillwater-interface.so | grep -q libskia; then
    for lib in libskia.so libskshaper.so libskunicode_core.so libskunicode_icu.so libskparagraph.so libsksg.so libskottie.so libsvg.so libjsonreader.so; do
        [ -f "$SKIA_DIR/lib/$lib" ] || continue
        put 755 "$SKIA_DIR/lib/$lib" "$SKIA_LIB_DIR/$lib"
        # Skia's libraries find each other through their own RUNPATH ($ORIGIN): the program's
        # RUNPATH reaches only its direct dependencies, so without it libskottie.so can't find
        # libsksg.so and the plugin fails to load. Skia built before skia-build.sh added it:
        # patch the staged copy, or ask for a relink.
        if ! readelf -dW "$STAGE$SKIA_LIB_DIR/$lib" | grep -qE 'R(UN)?PATH.*\$ORIGIN'; then
            if ! command -v patchelf >/dev/null; then   # a small package: fetch it rather than relink Skia
                echo "==> Installing patchelf (to give Skia's libraries their \$ORIGIN runpath)"
                if command -v dnf >/dev/null; then $SUDO dnf install -y -q patchelf || true
                elif command -v apt-get >/dev/null; then $SUDO apt-get install -y -q patchelf || true; fi
            fi
            if command -v patchelf >/dev/null; then
                patchelf --set-rpath '$ORIGIN' "$STAGE$SKIA_LIB_DIR/$lib"
            else
                echo "error: $SKIA_DIR/lib/$lib has no \$ORIGIN runpath: Skia's libraries won't find each other." >&2
                echo "       Relink Skia (only the link steps rerun): SKIA_PREFIX=\"$SKIA_DIR\" scripts/skia-build.sh all" >&2
                echo "       or install patchelf, then run ./install.sh again." >&2
                exit 1
            fi
        fi
    done
fi

if [ -n "$settings_bin" ]; then
    put 711 "$settings_bin" "$PREFIX/bin/stillwater-settings"
    for plg in build/cpp-install/tools/settings/plugins/*.so; do
        [ -f "$plg" ] && put 755 "$plg" "$PREFIX/lib/stillwater/settings-plugins/$(basename "$plg")"
    done
fi
# How the controls look and move (docs/styles.md), and what checks, draws and chooses one.
if [ -x build/cpp-install/tools/style/stillwater-style ]; then
    put 755 build/cpp-install/tools/style/stillwater-style "$PREFIX/bin/stillwater-style"
fi
for f in data/styles/*.json; do
    put 644 "$f" "$PREFIX/share/stillwater/styles/${f##*/}"
done
# The wallpaper generator: Settings > Appearance opens it; the plugin runs it once on the first
# start for the default wallpaper.
if [ -x build/cpp-install/tools/wallpaper-viewer/stillwater-wallpaper-viewer ]; then
    put 755 build/cpp-install/tools/wallpaper-viewer/stillwater-wallpaper-viewer "$PREFIX/bin/stillwater-wallpaper-viewer"
fi

# The carried FFmpeg (STILLWATER_FFMPEG_DIR): the real files under their sonames
# (libavformat_sw.so.N), which is what stillwater-app asks for.
if [ -n "$FFMPEG_DIR" ]; then
    for lib in "$FFMPEG_DIR"/lib/lib*_sw.so.*; do   # .so.N and .so.N.M.P: the same file, copied once
        soname=$(readelf -dW "$lib" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')
        [ -n "$soname" ] && put 755 "$(readlink -f "$lib")" "$FFMPEG_LIB_DIR/$soname"
    done
fi
# Plugin apps (docs/plugins.md, "Apps"): the bar's openers start it (stillwater-app <package> <app>).
if [ -x build/cpp-install/tools/app-host/stillwater-app ]; then
    # 711, nobody's to read: the kernel then lets no other program of the person look into it while it
    # runs (docs/storage.md "Who can reach a space"). Files the same.
    put 711 build/cpp-install/tools/app-host/stillwater-app "$PREFIX/bin/stillwater-app"
    [ -f tools/app-host/stillwater-web-resolver ] && put 755 tools/app-host/stillwater-web-resolver "$PREFIX/share/stillwater/stillwater-web-resolver"
    [ -f tools/app-host/stillwater-media-extract ] && put 755 tools/app-host/stillwater-media-extract "$PREFIX/share/stillwater/stillwater-media-extract"
fi
# Package images (docs/plugins.md, "Package images"): pack, inspect and install .swapp / .swplugin.
if [ -x build/cpp-install/libs/plugins/stillwater-pkg ]; then
    put 755 build/cpp-install/libs/plugins/stillwater-pkg "$PREFIX/bin/stillwater-pkg"
fi
if [ "$wasm_ok" = 1 ] && [ -f "$CARGO_OUT/libstillwater_wasm.so" ]; then
    put 755 "$CARGO_OUT/libstillwater_wasm.so" "$PREFIX/lib/stillwater/libstillwater_wasm.so"
fi
# Preinstalled packages (docs/plugins.md "Preinstalled packages"): shipped root-owned, run as a third
# party's. Signed with the project's key (.secrets/signing.key, or STILLWATER_SIGNING_KEY) when there is
# one: then only updates signed with it go over them, and their storage is that key's. Without a key they
# ship unsigned and only the next install changes them.
preinstalled_key=${STILLWATER_SIGNING_KEY:-$PWD/.secrets/signing.key}
put_preinstalled() {
    local dir=$1
    local id; id=$(basename "$dir")
    rm -f "$dir/SIGNATURE"
    if [ -f "$preinstalled_key" ] && [ -x build/cpp-install/libs/plugins/stillwater-pkg ]; then
        STILLWATER_SIGNING_KEY="$preinstalled_key" build/cpp-install/libs/plugins/stillwater-pkg sign "$dir" >/dev/null ||
            echo "note: $id was not signed" >&2
    else
        echo "note: $id ships unsigned (no $preinstalled_key): it takes no updates" >&2
    fi
    # Every file of the folder (a signature names them all).
    local f
    while IFS= read -r f; do
        put 644 "$dir/$f" "$PREFIX/share/stillwater/preinstalled/$id/$f"
    done < <(cd "$dir" && find . -type f ! -name '.*' | sed 's#^\./##' | sort)
}
# System plugin packages (enabled the first time they are seen: manifest enabledByDefault). The
# scratchpad replaced the built-in one; it needs wasm-tools and Rust's wasm32 target to build.
wasm_missing=()
rust_sysroot=$(rustc --print sysroot 2>/dev/null || true)
[ -d "$rust_sysroot/lib/rustlib/wasm32-unknown-unknown" ] || [ -n "${SWR_WASM_SYSROOT:-}" ] ||
    wasm_missing+=("Rust's wasm32 std")
# rustc links wasm with rust-lld: rustup's toolchain carries it; distributions often don't (Ubuntu's
# rust-<ver>-lld points at an lld-<N> that isn't installed), so name wasm-ld (the lld package) to cargo.
if [ -z "${SWR_WASM_LD:-}${CARGO_TARGET_WASM32_UNKNOWN_UNKNOWN_LINKER:-}" ] && ! command -v rust-lld >/dev/null &&
    [ ! -x "$rust_sysroot/lib/rustlib/$(uname -m)-unknown-linux-gnu/bin/rust-lld" ] &&
    [ ! -x "$rust_sysroot/lib/rustlib/$(uname -m)-unknown-linux-gnu/bin/gcc-ld/wasm-ld" ]; then
    if command -v wasm-ld >/dev/null; then
        export CARGO_TARGET_WASM32_UNKNOWN_UNKNOWN_LINKER="$(command -v wasm-ld)"
    else
        wasm_missing+=("a wasm linker (lld)")
    fi
fi
command -v "${SWR_WASM_TOOLS:-wasm-tools}" >/dev/null || [ -x "$HOME/.cargo/bin/wasm-tools" ] ||
    wasm_missing+=("wasm-tools")
[ -x "$HOME/.cargo/bin/wasm-tools" ] && [ -z "${SWR_WASM_TOOLS:-}" ] && ! command -v wasm-tools >/dev/null && export SWR_WASM_TOOLS="$HOME/.cargo/bin/wasm-tools"
if [ ${#wasm_missing[@]} -gt 0 ]; then
    echo "note: no scratchpad (a WASM package, on by default): missing $(IFS=,; echo "${wasm_missing[*]}" | sed 's/,/, /g')." >&2
    echo "      ./install.sh --deps installs them; then run ./install.sh again." >&2
elif ! packages/scratchpad/build.sh build/plugin-pkg >build/scratchpad-build.log 2>&1; then
    echo "note: the scratchpad package did not build (build/scratchpad-build.log): no scratchpad" >&2
else
    put_preinstalled build/plugin-pkg/dev.stillwater.scratchpad
fi
# Tidebar (packages/tidebar): a whole bar drawn with egui, preinstalled; off (it asks to see apps and
# windows) until allowed and picked in Settings > Desktop > Bar.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/tidebar/build.sh build/plugin-pkg >build/tidebar-build.log 2>&1; then
        echo "note: Tidebar did not build (build/tidebar-build.log)" >&2
    else
        put_preinstalled build/plugin-pkg/dev.example.tidebar
    fi
fi
# Mac-like (packages/maclike): a strip on top and a dock, preinstalled; off, as Tidebar.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/maclike/build.sh build/plugin-pkg >build/maclike-build.log 2>&1; then
        echo "note: Mac-like did not build (build/maclike-build.log)" >&2
    else
        put_preinstalled build/plugin-pkg/dev.example.maclike
    fi
fi
# The system's video player (packages/player): a system package, on by default. D-Bus starts it (stillwater-app holds mpv, the
# package draws) when an app has something played: without it apps' videos don't play.
if [ ${#wasm_missing[@]} -gt 0 ]; then
    echo "note: no video player (a WASM package) for the same reason: apps' videos won't play." >&2
elif ! packages/player/build.sh build/plugin-pkg >build/player-build.log 2>&1; then
    echo "note: the video player did not build (build/player-build.log): apps' videos won't play" >&2
else
    for f in manifest.json app.wasm; do
        put 644 "build/plugin-pkg/dev.stillwater.player/$f" "$PREFIX/share/stillwater/plugins/dev.stillwater.player/$f"
    done
    put_sed 644 packages/player/data/org.myshell.Player.service "$PREFIX/share/dbus-1/services/org.myshell.Player.service" "s#@BINDIR@#$PREFIX/bin#"
fi
# What does the sound of "sound follows windows" (packages/spatial; docs/plugins.md "Spatial sound engines"): a system package, on by default.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/spatial/build.sh build/plugin-pkg >build/spatial-pkg-build.log 2>&1; then
        echo "note: the sound engine did not build (build/spatial-pkg-build.log): sounds only move between the two speakers" >&2
    else
        for f in manifest.json spatial.wasm settings.wasm; do
            put 644 "build/plugin-pkg/dev.stillwater.spatial/$f" "$PREFIX/share/stillwater/plugins/dev.stillwater.spatial/$f"
        done
    fi
fi
# The music player (packages/music): preinstalled, enabled by default (Settings > Plugins; it asks
# for files and media, and the person picks their music folder).
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/music/build.sh build/plugin-pkg >build/music-build.log 2>&1; then
        echo "note: the music package did not build (build/music-build.log): no music player" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.music
    fi
fi
# Archive browser (packages/archive): sandboxed lazy WASM archive plugin (enabled by default; falls back to myshell-archive).
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/archive/build.sh build/plugin-pkg >build/archive-pkg-build.log 2>&1; then
        echo "note: the archive package did not build (build/archive-pkg-build.log): using myshell-archive" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.archive
    fi
fi
# Package inspector (packages/pkg-inspector): sandboxed lazy WASM inspector for .deb/.rpm/.flatpakref/.flatpakrepo.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/pkg-inspector/build.sh build/plugin-pkg >build/pkg-inspector-build.log 2>&1; then
        echo "note: the pkg-inspector package did not build (build/pkg-inspector-build.log): using built-in package page" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.pkg-inspector
    fi
fi
# Windows program inspector (packages/win-inspector): sandboxed lazy WASM inspector for .exe/.msi/.dll.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/win-inspector/build.sh build/plugin-pkg >build/win-inspector-build.log 2>&1; then
        echo "note: the win-inspector package did not build (build/win-inspector-build.log): using built-in Windows page" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.win-inspector
    fi
fi
# Folder cards (packages/folder-cards): sandboxed lazy WASM Project/Git + Wine prefix cards.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/folder-cards/build.sh build/plugin-pkg >build/folder-cards-build.log 2>&1; then
        echo "note: the folder-cards package did not build (build/folder-cards-build.log): using built-in folder cards" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.folder-cards
    fi
fi
# Document cards (packages/doc-cards): sandboxed lazy WASM metadata cards for PDF, Office/ODF, Markdown, and text/code.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/doc-cards/build.sh build/plugin-pkg >build/doc-cards-build.log 2>&1; then
        echo "note: the doc-cards package did not build (build/doc-cards-build.log): using built-in document cards" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.doc-cards
    fi
fi
# Media cards (packages/media-cards): sandboxed lazy WASM metadata cards for images (EXIF), audio (lofty), and video (MP4/MKV).
if [ ${#wasm_missing[@]} -eq 0 ]; then
    if ! packages/media-cards/build.sh build/plugin-pkg >build/media-cards-build.log 2>&1; then
        echo "note: the media-cards package did not build (build/media-cards-build.log): using built-in media cards" >&2
    else
        put_preinstalled build/plugin-pkg/dev.stillwater.media-cards
    fi
fi
# The language packs, each with an engine and words of its own: off until turned on. Without them there is the built-in's English.
if [ ${#wasm_missing[@]} -eq 0 ]; then
    for lang in en-us fr-fr de-de; do
        id="dev.stillwater.lang.$lang"
        if ! "packages/lang-$lang/build.sh" build/plugin-pkg >"build/lang-$lang-build.log" 2>&1; then
            echo "note: the $lang language pack did not build (build/lang-$lang-build.log)" >&2
            continue
        fi
        while IFS= read -r f; do
            put 644 "build/plugin-pkg/$id/$f" "$PREFIX/share/stillwater/plugins/$id/$f"
        done < <(cd "build/plugin-pkg/$id" && find . -type f ! -name SIGNATURE -printf '%P\n')
    done
fi
# The app SDK (sdk/docs/apps.md): the WIT this WM speaks, the guide, build-app.sh and the examples, so
# apps can be built for this machine without the Stillwater source.
app_sdk_tmp=$(mktemp -d)
if sdk/scripts/stage-app-sdk.sh "$app_sdk_tmp/app-sdk" >/dev/null; then
    while IFS= read -r -d '' f; do
        rel=${f#"$app_sdk_tmp/app-sdk/"}
        if [ -x "$f" ]; then put 755 "$f" "$PREFIX/share/stillwater-sdk/$rel"; else put 644 "$f" "$PREFIX/share/stillwater-sdk/$rel"; fi
    done < <(find "$app_sdk_tmp/app-sdk" -type f -print0)
else
    echo "note: the app SDK wasn't staged: none installed in $PREFIX/share/stillwater-sdk" >&2
fi
rm -rf "$app_sdk_tmp"
if [ -n "$files_bin" ]; then
    put 711 "$files_bin" "$PREFIX/bin/stillwater-files-neo"
    # Archives as folders (tools/archive): Files looks beside itself first
    if [ -x build/cpp-install/tools/files-neo/myshell-archive ]; then
        put 755 build/cpp-install/tools/files-neo/myshell-archive "$PREFIX/bin/myshell-archive"
    else
        echo "note: no libfuse3 (libfuse3-dev / fuse3-devel): myshell-archive isn't built; Files can't open archives as folders" >&2
    fi
    # Thumbnails (tools/thumbnailer): posters, video storyboards, ThumbHash, for Files and vaults
    if [ -x build/cpp-install/tools/files-neo/myshell-thumbnailer ]; then
        put 755 build/cpp-install/tools/files-neo/myshell-thumbnailer "$PREFIX/bin/myshell-thumbnailer"
    else
        echo "note: no FFmpeg headers (ffmpeg-free-devel / libavformat-dev): myshell-thumbnailer isn't built; no video, PDF or audio thumbnails" >&2
    fi
    # Encrypted vaults (tools/vault): Files' Vault runs it
    if [ -x build/cpp-install/tools/files-neo/myshell-vault ]; then
        put 755 build/cpp-install/tools/files-neo/myshell-vault "$PREFIX/bin/myshell-vault"
    else
        echo "note: no libfuse3 or libsystemd headers: myshell-vault isn't built; Files' vaults won't open" >&2
    fi
    put_sed 644 tools/files-neo/data/myshell-files-neo.desktop "$PREFIX/share/applications/stillwater-files-neo.desktop" \
        "s#^Exec=myshell-files-neo#Exec=$PREFIX/bin/stillwater-files-neo#"
    put_sed 644 tools/files-neo/data/org.freedesktop.impl.portal.desktop.filesneo.service \
        "$PREFIX/share/dbus-1/services/org.freedesktop.impl.portal.desktop.filesneo.service" \
        "s#@BINDIR@#$PREFIX/bin#; s#myshell-files-neo#stillwater-files-neo#g"
    put 644 tools/files-neo/data/myshell-files-neo.svg "$PREFIX/share/icons/hicolor/scalable/apps/myshell-files-neo.svg"
    # xdg-desktop-portal reads portal descriptions from its own data folder only.
    put 644 tools/files-neo/data/filesneo.portal /usr/share/xdg-desktop-portal/portals/filesneo.portal
    put 644 tools/files-neo/data/myshellcore-portals.conf "$PREFIX/share/xdg-desktop-portal/myshellcore-portals.conf"
fi

# The icon font (Material Symbols Rounded, variable: the UI uses its FILL/wght axes and
# ligatures), kept in the repository (data/fonts/): builds without network (COPR, OBS).
if [ -s data/fonts/MaterialSymbolsRounded.ttf ]; then
    put 644 data/fonts/MaterialSymbolsRounded.ttf "$PREFIX/share/stillwater-core/fonts/MaterialSymbolsRounded.ttf"
    [ -f data/fonts/MaterialSymbols-LICENSE ] && put 644 data/fonts/MaterialSymbols-LICENSE "$PREFIX/share/stillwater-core/fonts/MaterialSymbols-LICENSE"
else
    echo "note: data/fonts/MaterialSymbolsRounded.ttf is missing (git lfs? a partial checkout): the UI will have no icons" >&2
fi

for f in protocols/*.xml; do put 644 "$f" "$PROTOCOLS_DIR/$(basename "$f")"; done
put 644 data/config.example.toml "$PREFIX/share/doc/stillwater-core/config.example.toml"
put 644 README.md "$PREFIX/share/doc/stillwater-core/README.md"
for f in LICENSE THIRD_PARTY.md LICENSES/*.txt; do put 644 "$f" "$PREFIX/share/doc/stillwater-core/$f"; done
# The interface in a process of its own (`interface=core` in core-session.conf keeps it in the core; docs/split-plan.md): the process, which
# finds what is beside the core as the core does, and the core's side of it.
# (711 as stillwater-app and Files: it may have plugins' storage keys, so nobody looks into it.)
put 711 build/cpp-install/plugin/split/stillwater-interface "$PREFIX/bin/stillwater-interface"
put 755 build/cpp-install/plugin/split/stillwater-person "$PREFIX/bin/stillwater-person"
put 755 build/cpp-install/plugin/split/librelay.so "$PREFIX/lib/stillwater/libstillwater-relay.so"
put 755 build/cpp-install/plugin/stillwater/libstillwater-interface.so "$PREFIX/lib/stillwater/libstillwater-interface.so"
# The display manager's session entry (called "Stillwater"): display managers only look in the
# system's own session folder.
put_sed 644 data/stillwater.desktop "$SESSION_DIR/stillwater.desktop" \
    "s#^Exec=stillwater-session#Exec=$PREFIX/bin/stillwater-session#; s#^TryExec=stillwater-core#TryExec=$PREFIX/bin/stillwater-core#"

# Where this machine's own install came from: Settings > Login screen types its system/install.sh into the terminal. Not in a
# release or a package.
if [ -z "$opt_stage" ]; then
    src=$(mktemp); echo "$PWD" >"$src"
    put 644 "$src" "$PREFIX/share/stillwater-core/source"
    rm -f "$src"
fi

mkdir -p "$STAGE$MANIFEST_DIR"
printf '%s\n' "${staged[@]}" | sort -u >"$STAGE$MANIFEST_DIR/core"
echo "  ${#staged[@]} files"

if [ -n "$opt_stage" ]; then
    echo "Staged in $STAGE (install it: scripts/install-tree.sh $STAGE; the root services: DESTDIR=$STAGE system/install.sh)"
    exit 0
fi

# ---- Install -------------------------------------------------------------------------------
scripts/install-tree.sh "$STAGE"

if [ -n "$opt_system" ]; then
    echo "==> The machine's root services (system/install.sh)"
    system/install.sh
else
    # The root services the installed programs talk to go with them: the switch helper and the apps' storage always, the
    # network monitor where it can be built, and whatever else system/install.sh put on this machine. Each is staged and
    # compared file by file; sudo is asked for only when one changed.
    system/services-current.sh "$PREFIX"
fi

if [ -n "${files_bin:-}" ]; then
    files_line="$PREFIX/bin/stillwater-files-neo (this session's file manager and picker; the next login starts it)"
else
    files_line="not built (needs Skia)"
fi
cat <<EOF

Installed Stillwater. Log out and pick "Stillwater" in the display manager.
  session log:        \${XDG_STATE_HOME:-~/.local/state}/stillwater-core/session.log
  plugin status:      stillwater-core msg plugin status
  files-neo:          $files_line
  hot reload:         the plugin reloads in the running session on every install; the core,
                      session script and lock take effect at the next login
  root services:      the switch helper, app storage and the ones already here are kept up to date;
                      all of them: ./install.sh --system, then stillwater-system-setup --help
EOF
