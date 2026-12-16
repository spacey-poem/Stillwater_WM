#!/usr/bin/env bash
# Prebuilt releases in the build container (docs/distribution.md), with podman.
#
#   scripts/dist/container.sh image    build the image (AlmaLinux 9, gcc-toolset-14, Rust)
#   scripts/dist/container.sh build    build a release: tarballs in build/dist/
#   scripts/dist/container.sh shell    a shell in the container, the same mounts
#   scripts/dist/container.sh clean    delete the volumes (Skia, FFmpeg, the build trees)
#
#   PROFILE=release JOBS=2 scripts/dist/container.sh build    (see build-release.sh)
#
# The checkout is mounted read-only and copied in, so the build never touches this tree's
# build/ or target/. Two volumes keep the slow parts: stillwater-el9-deps (Skia, FFmpeg: built
# once) and stillwater-el9-work (the build trees: later builds are incremental). DEPS_DIR=DIR and
# WORK_DIR=DIR use host folders instead (CI: .github/workflows/release.yml caches DEPS_DIR).
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
image=localhost/stillwater-build:el9
# DEPS_DIR / WORK_DIR: host folders instead of the volumes (CI caches DEPS_DIR between runs).
[ -z "${DEPS_DIR:-}" ] || mkdir -p "$DEPS_DIR"
[ -z "${WORK_DIR:-}" ] || mkdir -p "$WORK_DIR"
mounts=(--security-opt label=disable
        -v "$root:/src:ro"
        -v "${DEPS_DIR:-stillwater-el9-deps}:/deps"
        -v "${WORK_DIR:-stillwater-el9-work}:/work")
env=(-e "PROFILE=${PROFILE:-dist}" -e "JOBS=${JOBS:-}" -e "PREFIX=${PREFIX:-/usr/local}")

case "${1:-}" in
    image)
        podman build -t "$image" -f "$root/scripts/dist/Containerfile" "$root/scripts/dist"
        ;;
    build)
        mkdir -p "$root/build/dist"
        podman run --rm "${mounts[@]}" -v "$root/build/dist:/out" "${env[@]}" "$image" \
            nice -n 10 /src/scripts/dist/build-release.sh
        ;;
    shell)
        mkdir -p "$root/build/dist"
        podman run --rm -it "${mounts[@]}" -v "$root/build/dist:/out" "${env[@]}" "$image" bash
        ;;
    clean)
        podman volume rm -f stillwater-el9-deps stillwater-el9-work
        ;;
    *)
        sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//p}' "$0"
        exit 2
        ;;
esac
