#!/usr/bin/env bash
# Builds Tideline (a shell part: a sealed bar's look): ./build.sh [OUT_DIR]   (default ./out)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
