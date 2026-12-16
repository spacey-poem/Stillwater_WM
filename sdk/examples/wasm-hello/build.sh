#!/usr/bin/env bash
# Builds the hello plugin (a shell part: a bar widget and a command): ./build.sh [OUT_DIR]   (default ./out)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
