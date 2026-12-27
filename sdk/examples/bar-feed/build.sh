#!/usr/bin/env bash
# Builds Tidegauge (a shell part: a bar widget that shares with confined bars): ./build.sh [OUT_DIR]   (default ./out)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
