#!/usr/bin/env bash
# Builds Driftdock (a shell part: a laid-out sealed bar): ./build.sh [OUT_DIR]   (default ./out)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
