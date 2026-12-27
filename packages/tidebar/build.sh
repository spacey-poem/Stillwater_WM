#!/usr/bin/env bash
# Builds Tidebar (dev.example.tidebar): packages/tidebar/build.sh [OUT_DIR]   (default build/plugin-pkg)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../sdk/scripts/build-app.sh" "$here" "${1:-$here/../../build/plugin-pkg}"
