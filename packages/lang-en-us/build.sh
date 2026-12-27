#!/usr/bin/env bash
# The English (US) language pack: build.sh [OUT_DIR]. Its words, fixes, keyboard and rules start out as the built-in's
# (tools/autocorrect/data), so they are kept there only; once built they are the pack's own copies.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
DATA="$here/../../tools/autocorrect/data" FREQ=en_US.freq exec "$here/../build-lang.sh" "$here" "$@"
