#!/usr/bin/env bash
# Builds the built-in spatial sound engine (dev.stillwater.spatial): packages/spatial/build.sh [OUT_DIR]   (default build/plugin-pkg)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../sdk/scripts/build-app.sh" "$here" "${1:-$here/../../build/plugin-pkg}"
