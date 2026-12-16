#!/usr/bin/env bash
# Install Skia (chrome/m157) for the Stillwater App SDK if not already present.
#
# Usage:
#   ./sdk/scripts/install-skia.sh            # build & install Skia if missing
#   ./sdk/scripts/install-skia.sh --deps     # also install system build dependencies
#   ./sdk/scripts/install-skia.sh --force    # rebuild even if already installed
#
# Environment variables:
#   MYSHELL_SKIA_DIR   Target prefix (default: ~/.local/opt/skia-m157)
#   SKIA_MILESTONE     Skia milestone branch (default: 157)
#   SKIA_JOBS          Parallel ninja jobs (default: 3)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
if [ -x "$SCRIPT_DIR/skia-build.sh" ]; then
    SKIA_BUILDER="$SCRIPT_DIR/skia-build.sh"
else
    SKIA_BUILDER="$REPO_ROOT/scripts/skia-build.sh"
fi

MILESTONE="${SKIA_MILESTONE:-157}"
SKIA_DIR="${MYSHELL_SKIA_DIR:-$HOME/.local/opt/skia-m$MILESTONE}"
INSTALL_DEPS=0
FORCE=0

for arg in "$@"; do
    case "$arg" in
        --deps)  INSTALL_DEPS=1 ;;
        --force) FORCE=1 ;;
        -h|--help)
            sed -n '2,13p' "$0" | sed 's/^# \?//'
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

if [ "$INSTALL_DEPS" -eq 1 ]; then
    SUDO=""
    [ "$(id -u)" -ne 0 ] && SUDO="sudo"
    if command -v dnf >/dev/null 2>&1; then
        $SUDO dnf install -y clang ninja-build python3 git \
            freetype-devel fontconfig-devel harfbuzz-devel libicu-devel \
            libpng-devel libjpeg-turbo-devel libwebp-devel zlib-ng-compat-devel \
            mesa-libEGL-devel mesa-libGLES-devel
    elif command -v apt-get >/dev/null 2>&1; then
        $SUDO apt-get update
        $SUDO apt-get install -y clang ninja-build python3 git \
            libfreetype-dev libfontconfig-dev libharfbuzz-dev libicu-dev \
            libpng-dev libjpeg-turbo8-dev libwebp-dev zlib1g-dev \
            libegl-dev libgles-dev
    else
        echo "Unsupported package manager. Install clang, ninja, python3, git, freetype, fontconfig, harfbuzz, icu, libpng, libjpeg-turbo, libwebp, zlib, EGL/GLES." >&2
        exit 1
    fi
fi

if [ "$FORCE" -eq 0 ] && [ -f "$SKIA_DIR/lib/cmake/Skia/SkiaConfig.cmake" ]; then
    echo "Skia m$MILESTONE is already installed at $SKIA_DIR"
    exit 0
fi

if [ ! -x "$SKIA_BUILDER" ]; then
    echo "Missing $SKIA_BUILDER" >&2
    exit 1
fi

echo "==> Installing Skia m$MILESTONE into $SKIA_DIR"
SKIA_MILESTONE="$MILESTONE" SKIA_PREFIX="$SKIA_DIR" "$SKIA_BUILDER" all
