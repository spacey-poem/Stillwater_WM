#!/usr/bin/env bash
# Builds Skiff, the bar starter: ./build.sh [OUT_DIR]   (default ./out)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
