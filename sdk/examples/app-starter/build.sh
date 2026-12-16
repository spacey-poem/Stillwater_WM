#!/usr/bin/env bash
# Builds the starter: ./build.sh [OUT_DIR]   (default ./out: OUT_DIR/<id>/ and OUT_DIR/Starter.swapp)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
