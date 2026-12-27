#!/usr/bin/env bash
# Builds Tidepool (a shell part: a bar widget whose popout is egui): ./build.sh [OUT_DIR]   (default ./out)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
