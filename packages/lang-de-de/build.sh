#!/usr/bin/env bash
# The German language pack: build.sh [OUT_DIR]. Its data is made by ../lang-data.sh.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
exec "$here/../build-lang.sh" "$here" "$@"
