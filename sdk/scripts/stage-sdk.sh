#!/usr/bin/env bash
# Single source of truth for staging or installing Stillwater SDK components.
#
# Usage:
#   stage-sdk.sh --root <repo_root> --build <build_dir> --dest <dir> [--mode package|install]

set -euo pipefail

ROOT=""
BUILD_DIR=""
DEST=""
MODE="package"

while [ $# -gt 0 ]; do
    case "$1" in
        --root)  ROOT="$2"; shift 2 ;;
        --build) BUILD_DIR="$2"; shift 2 ;;
        --dest)  DEST="$2"; shift 2 ;;
        --mode)  MODE="$2"; shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$ROOT" ] || [ -z "$BUILD_DIR" ] || [ -z "$DEST" ]; then
    echo "Usage: $0 --root <repo_root> --build <build_dir> --dest <dir> [--mode package|install]" >&2
    exit 2
fi

SDK_DIR="$ROOT/sdk"

if [ "$MODE" = "package" ]; then
    rm -rf "$DEST"
    INC_DIR="$DEST/include"
    LIB_DIR="$DEST/lib"
    SHARE_DIR="$DEST/share/stillwater-sdk"
    SCRIPTS_DIR="$DEST/scripts"
elif [ "$MODE" = "install" ]; then
    INC_DIR="$DEST/include/stillwater-sdk"
    LIB_DIR="$DEST/lib"
    SHARE_DIR="$DEST/share/stillwater-sdk"
    SCRIPTS_DIR="$DEST/share/stillwater-sdk/scripts"
else
    echo "Invalid --mode: $MODE (expected package or install)" >&2
    exit 2
fi

install -d \
    "$LIB_DIR/cmake/StillwaterSDK" \
    "$INC_DIR/ui/kit" \
    "$INC_DIR/stillwater" \
    "$INC_DIR/util" \
    "$INC_DIR/services" \
    "$INC_DIR/video" \
    "$INC_DIR/files-neo" \
    "$INC_DIR/settings" \
    "$SHARE_DIR/protocols" \
    "$SCRIPTS_DIR"

# Static libraries & CMake package config
install -m644 \
    "$BUILD_DIR/libs/ui/libsw_ui_kit.a" \
    "$BUILD_DIR/libs/util/libsw_util.a" \
    "$BUILD_DIR/libs/services/libsw_services.a" \
    "$BUILD_DIR/libs/video/libsw_video.a" \
    "$LIB_DIR/"
install -m644 "$SDK_DIR/cmake/StillwaterSDKConfig.cmake" "$LIB_DIR/cmake/StillwaterSDK/StillwaterSDKConfig.cmake"

# Headers
cp -a "$ROOT/libs/ui/ui/kit/." "$INC_DIR/ui/kit/"
install -m644 "$ROOT"/libs/ui/ui/*.hpp "$INC_DIR/ui/"
cp -a "$ROOT/plugin/include/stillwater/." "$INC_DIR/stillwater/"
cp -a "$ROOT/libs/util/util/." "$INC_DIR/util/"
cp -a "$ROOT/libs/services/services/." "$INC_DIR/services/"
cp -a "$ROOT/libs/video/video/." "$INC_DIR/video/"
install -m644 \
    "$ROOT/tools/files-neo/plugin.hpp" \
    "$ROOT/tools/files-neo/fs_model.hpp" \
    "$ROOT/tools/files-neo/plugin_registry.hpp" \
    "$INC_DIR/files-neo/"
install -m644 \
    "$ROOT/tools/settings/plugin.hpp" \
    "$ROOT/tools/settings/pages.hpp" \
    "$ROOT/tools/settings/power_prefs.hpp" \
    "$ROOT/tools/settings/fan_curve.hpp" \
    "$ROOT/tools/settings/settingsd_client.hpp" \
    "$INC_DIR/settings/"

# Wayland protocol XMLs, and Skia install scripts
install -m644 "$ROOT"/protocols/*.xml "$SHARE_DIR/protocols/"
install -m755 "$SDK_DIR/scripts/install-skia.sh" "$SCRIPTS_DIR/install-skia.sh"
install -m755 "$ROOT/scripts/skia-build.sh" "$SCRIPTS_DIR/skia-build.sh"

# Starters & examples
if [ "$MODE" = "package" ]; then
    STARTERS_DIR="$DEST/starters"
    EXAMPLES_DIR="$DEST/examples"
else
    STARTERS_DIR="$SHARE_DIR/starters"
    EXAMPLES_DIR="$SHARE_DIR/examples"
    install -d "$DEST/bin"
    install -m755 "$BUILD_DIR/tools/settings/stillwater-settings" "$DEST/bin/stillwater-settings"
fi

install -d "$STARTERS_DIR/settings" "$STARTERS_DIR/files-neo" "$EXAMPLES_DIR/files-plugin" "$EXAMPLES_DIR/bar-widget" "$EXAMPLES_DIR/desktop-widget"
cp -a "$ROOT/tools/settings/." "$STARTERS_DIR/settings/"
rm -rf "$STARTERS_DIR/settings/tests" "$STARTERS_DIR/settings/build"
install -m644 "$ROOT/tools/files-neo/prefs.hpp" "$ROOT/tools/files-neo/prefs.cpp" "$STARTERS_DIR/files-neo/"

install -m644 \
    "$SDK_DIR/examples/files-plugin/sample_plugin.hpp" \
    "$SDK_DIR/examples/files-plugin/sample_plugin.cpp" \
    "$SDK_DIR/examples/files-plugin/Makefile" \
    "$SDK_DIR/examples/files-plugin/README.md" \
    "$EXAMPLES_DIR/files-plugin/"

install -m644 \
    "$SDK_DIR/examples/bar-widget/scratchpad_widget.cpp" \
    "$SDK_DIR/examples/bar-widget/Makefile" \
    "$SDK_DIR/examples/bar-widget/README.md" \
    "$EXAMPLES_DIR/bar-widget/"

install -m644 \
    "$SDK_DIR/examples/desktop-widget/weather_widget.cpp" \
    "$SDK_DIR/examples/desktop-widget/Makefile" \
    "$SDK_DIR/examples/desktop-widget/README.md" \
    "$EXAMPLES_DIR/desktop-widget/"

if [ "$MODE" = "package" ]; then
    install -m644 "$SDK_DIR/package/Makefile.sdk" "$DEST/Makefile"
    install -m644 "$SDK_DIR/README.md" "$DEST/README.md"
fi

# Apps (WebAssembly packages): wit/, docs/apps.md, scripts/build-app.sh, examples/app-* beside the rest.
if [ "$MODE" = "package" ]; then
    "$SDK_DIR/scripts/stage-app-sdk.sh" "$DEST"
else
    "$SDK_DIR/scripts/stage-app-sdk.sh" "$SHARE_DIR"
fi
