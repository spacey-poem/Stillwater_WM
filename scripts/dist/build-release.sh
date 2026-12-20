#!/usr/bin/env bash
# Builds a prebuilt Stillwater release inside the build container (scripts/dist/Containerfile;
# start it with scripts/dist/container.sh build). Mounts: /src the checkout (read-only), /deps a
# volume for Skia and FFmpeg (built once, kept), /work a volume for the build trees (kept, so a
# rebuild is incremental), /out where the tarballs go.
#
#   PROFILE=dist|release   the Rust profile (default dist: fat LTO, slow; release for a quick try)
#   JOBS=N                 parallel jobs (default: nproc, at most 4)
#   PREFIX=/usr/local      where the tree installs (the code still assumes /usr/local in places)
#
# Output in /out:
#   stillwater-<version>-<arch>.tar.xz   stillwater-<version>-<arch>/install.sh (scripts/install-tree.sh),
#                                        runtime-packages.txt (what it names when libraries are missing),
#                                        licenses/ (scripts/dist/collect-licenses.py)
#                                        and tree/ (the staged install: the core and the root services
#                                        system/install.sh stages). Unpack anywhere, run ./install.sh
#                                        [--system]; ./install.sh --uninstall removes it.
#   stillwater-<version>-<arch>-debug.tar.xz   the debug info (unpack at /usr/lib/debug)
#   check-libs.txt                       the portability report (scripts/dist/check-libs.sh)
set -euo pipefail

profile=${PROFILE:-dist}
jobs=${JOBS:-$(nproc)}
[ "$jobs" -gt 4 ] && jobs=4
prefix=${PREFIX:-/usr/local}
arch=$(uname -m)
gcc_dir=$(echo /opt/rh/gcc-toolset-14/root/usr/lib/gcc/*-redhat-linux/14)

git config --global --add safe.directory /src
version=$(git -C /src describe --tags --always --dirty 2>/dev/null || echo unknown)
echo "==> Stillwater $version for $arch (Rust profile $profile, $jobs jobs, prefix $prefix)"

# ---- Skia and FFmpeg, once ----
if [ ! -f /deps/skia/lib/cmake/Skia/SkiaConfig.cmake ]; then
    echo "==> Skia (portable: its own ICU and libjpeg-turbo; about an hour on 4 cores)"
    SKIA_PORTABLE=1 SKIA_SRC=/deps/skia-src SKIA_PREFIX=/deps/skia SKIA_JOBS="$jobs" \
        SKIA_GCC_INSTALL_DIR="$gcc_dir" /src/scripts/skia-build.sh all
fi
# Its licence files, kept beside the install: CI caches /deps/skia, not the source tree.
if [ -d /deps/skia-src ]; then
    for f in LICENSE modules/skcms/LICENSE third_party/externals/{expat/expat/COPYING,wuffs/LICENSE,icu/LICENSE,libjpeg-turbo/LICENSE.md}; do
        install -Dm 644 "/deps/skia-src/$f" "/deps/skia/licenses/$f"
    done
fi
if ! ls /deps/ffmpeg/lib/libavformat_sw.so.* >/dev/null 2>&1; then
    echo "==> FFmpeg (minimal, for the music library's tags)"
    FFMPEG_JOBS="$jobs" /src/scripts/dist/ffmpeg-build.sh /deps/ffmpeg
fi

# ---- The source: the working tree as git sees it (uncommitted changes included) ----
echo "==> Copying the checkout"
mkdir -p /work/src
(cd /src && git ls-files -z -co --exclude-standard) | (cd /src && tar --null -T - -cf -) | tar -xf - -C /work/src
cd /work/src

# ---- Build and stage ----
rm -rf /work/stage /work/stage.debug
DESTDIR=/work/stage PREFIX="$prefix" JOBS="$jobs" \
    STILLWATER_CARGO_PROFILE="$profile" STILLWATER_FFMPEG_DIR=/deps/ffmpeg MYSHELL_SKIA_DIR=/deps/skia \
    ./install.sh
# The root services that run on any distribution (system/install.sh: userswitch, storage, netmon,
# scaphandre, wasm-compiler), staged with their manifests; the release's install.sh --system turns them on.
DESTDIR=/work/stage PREFIX="$prefix" STILLWATER_SYSTEM_BUILD=/work/src/build/system system/install.sh

# ---- Split, check, pack ----
scripts/dist/split-debuginfo.sh /work/stage /work/stage.debug
set +e
scripts/dist/check-libs.sh /work/stage | tee /out/check-libs.txt
portable=${PIPESTATUS[0]}
set -e
name="stillwater-$version-$arch"
rm -rf /work/pack && mkdir -p "/work/pack/$name"
mv /work/stage "/work/pack/$name/tree"
install -m 755 scripts/install-tree.sh "/work/pack/$name/install.sh"
install -m 644 scripts/dist/runtime-packages.txt "/work/pack/$name/runtime-packages.txt"
# The licences of everything compiled in (THIRD_PARTY.md): they have to travel with the binaries.
scripts/dist/collect-licenses.py "/work/pack/$name/licenses" --skia-src /deps/skia/licenses
tar -C /work/pack --owner=0 --group=0 -cf - "$name" | xz -T0 -6 > "/out/$name.tar.xz"
mv "/work/pack/$name/tree" /work/stage
tar -C /work/stage.debug -cf - . | xz -T0 -6 > "/out/$name-debug.tar.xz"
echo
echo "==> /out/$name.tar.xz ($(du -h "/out/$name.tar.xz" | cut -f1)), debug info $(du -h "/out/$name-debug.tar.xz" | cut -f1)"
[ "$portable" = 0 ] && echo "    portable: check-libs passed" || echo "    NOT portable yet: see check-libs.txt"
exit "$portable"
