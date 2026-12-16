#!/usr/bin/env bash
# A small FFmpeg for a portable build's music library (stillwater-app's media_tags.cpp: tags,
# durations, embedded covers). Demuxers for the scanner's file types (media_tags.cpp kExt), the
# parsers and audio decoders avformat_find_stream_info uses, nothing else: no programs, no
# network, no system libraries (autodetect off). About 3 MB.
#
# Shared, LGPL, named libavformat_sw.so.N (--build-suffix): stillwater-app opens it with
# dlopen(RTLD_LOCAL) beside libmpv's own system FFmpeg, and the distinct sonames keep the
# loader from handing one to the other. Run in the build container (scripts/dist/Containerfile).
#
#   scripts/dist/ffmpeg-build.sh PREFIX      (default /opt/stillwater-deps/ffmpeg)
#   FFMPEG_JOBS=4
set -euo pipefail

version=9.1
sha256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
prefix=${1:-/opt/stillwater-deps/ffmpeg}
jobs=${FFMPEG_JOBS:-$(nproc)}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cd "$work"
curl -fsSL -o ffmpeg.tar.xz "https://ffmpeg.org/releases/ffmpeg-$version.tar.xz"
echo "$sha256  ffmpeg.tar.xz" | sha256sum -c --quiet
tar xf ffmpeg.tar.xz
cd "ffmpeg-$version"

demuxers=mp3,flac,ogg,mov,matroska,wav,aiff,asf,ape,wv,aac,w64
parsers=mpegaudio,aac,flac,opus,vorbis
decoders=mp3,mp3float,aac,flac,vorbis,opus,alac,wavpack,ape

./configure --prefix="$prefix" --build-suffix=_sw \
    --enable-shared --disable-static --enable-pic \
    --disable-everything --disable-autodetect --disable-programs --disable-doc \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --disable-network --disable-x86asm \
    --enable-demuxer="$demuxers" --enable-parser="$parsers" --enable-decoder="$decoders"
make -j"$jobs"
make install
# The build looks FFmpeg up as libavformat etc. (only its headers: the libraries are opened at
# run time by their _sw sonames): plain-named copies of the _sw .pc files.
for pc in "$prefix"/lib/pkgconfig/lib*_sw.pc; do
    cp -f "$pc" "${pc%_sw.pc}.pc"
done
echo "FFmpeg $version (minimal) in $prefix: $(du -sh "$prefix/lib" | cut -f1)"
ls "$prefix/lib"/*.so.*
