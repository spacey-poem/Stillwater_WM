#!/usr/bin/env bash
# Builds Topics: ./build.sh [OUT_DIR]   (default ./out: OUT_DIR/<id>/ and OUT_DIR/Topics.swapp)
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$here/out}"
