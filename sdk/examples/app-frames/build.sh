#!/usr/bin/env bash
# Builds the frames example (dev.stillwater.frames: app.wasm + manifest):
#   examples/app-frames/build.sh [OUT_DIR]
# Default OUT_DIR: build/plugin-pkg inside a Stillwater checkout (the probes read it there), else ./out.
# The SDK's scripts/build-app.sh does the work (what it needs: see there).
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
default="$here/out"
[ -f "$root/crates/plugin-runtime/Cargo.toml" ] && default="$root/build/plugin-pkg"
exec "$here/../../scripts/build-app.sh" "$here" "${1:-$default}"
