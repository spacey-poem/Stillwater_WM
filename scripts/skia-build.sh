#!/bin/bash
# Skia for the plugin's canvases (docs/canvas.md): the chrome/mNNN branch,
# shared libraries, GL only, Fedora's freetype/fontconfig/harfbuzz/ICU/
# png/jpeg/webp/zlib, installed with headers and a CMake package. Text:
# skparagraph (patched to export its classes: upstream it has no export
# macro and only links statically), skshaper, skunicode (ICU). No SVG: the
# shared svg module needs Skia internals libskia doesn't export.
#
#   scripts/skia-build.sh [build|install|clean|all]   (default: all)
#
#   SKIA_MILESTONE  157               (the branch: chrome/m157)
#   SKIA_SRC        ~/src/skia        (checkout and build dir; `clean` deletes it)
#   SKIA_PREFIX     ~/.local/opt/skia-m$SKIA_MILESTONE
#   SKIA_JOBS       2                 (ninja -j; 8 GB machines: keep it low)
#   SKIA_PORTABLE   1: for a prebuilt release (docs/distribution.md): Skia's own ICU and
#                   libjpeg-turbo, compiled in with hidden symbols, instead of the system's
#                   (their sonames differ between distributions); the rest stays system
#   SKIA_GCC_INSTALL_DIR  the GCC whose libstdc++ clang compiles against (the build container's
#                   gcc-toolset, so Skia and the C++ build agree on one libstdc++)
#
# Plugins find it with find_package(Skia CONFIG) and link Skia::skia
# (plus Skia::skparagraph, Skia::skshaper, Skia::skunicode);
# the RPATH points at $SKIA_PREFIX/lib. Bumping the milestone means
# rebuilding every plugin against the new one (Skia has no stable ABI).
set -euo pipefail

milestone="${SKIA_MILESTONE:-157}"
src="${SKIA_SRC:-$HOME/src/skia}"
prefix="${SKIA_PREFIX:-$HOME/.local/opt/skia-m$milestone}"
jobs="${SKIA_JOBS:-3}"
portable="${SKIA_PORTABLE:-}"
out="$src/out/m$milestone${portable:+-portable}"
case "$(uname -m)" in
    x86_64) cpu=x64 ;;
    aarch64) cpu=arm64 ;;
    *) echo "skia-build.sh: unsupported CPU $(uname -m)" >&2; exit 1 ;;
esac
modules=(skparagraph skshaper skunicode sksg skottie svg)

fetch() {
    if [ ! -d "$src/.git" ]; then
        git clone --depth 1 --branch "chrome/m$milestone" https://skia.googlesource.com/skia "$src"
    fi
    cd "$src"
    [ -x bin/gn ] || python3 bin/fetch-gn

    # Third-party dependencies for svg (expat) and wuffs (GIF/image assets).
    mkdir -p third_party/externals
    if [ ! -d "third_party/externals/expat" ]; then
        git clone --depth 1 https://chromium.googlesource.com/external/github.com/libexpat/libexpat.git third_party/externals/expat
        (cd third_party/externals/expat && git fetch --depth 1 origin 6154446fccefbf3ca644894f598969113b0c7bcd && git checkout FETCH_HEAD)
    fi
    if [ ! -d "third_party/externals/wuffs" ]; then
        git clone --depth 1 https://skia.googlesource.com/external/github.com/google/wuffs-mirror-release-c.git third_party/externals/wuffs
    fi

    if [ -n "$portable" ]; then
        # ICU and libjpeg-turbo at the commits this branch's DEPS pins.
        local dep url
        for dep in icu libjpeg-turbo; do
            [ -d "third_party/externals/$dep/.git" ] && continue
            url=$(sed -n "s|.*\"third_party/externals/$dep\" *: *\"\([^\"]*\)\".*|\1|p" DEPS)
            [ -n "$url" ] || { echo "no $dep in DEPS" >&2; exit 1; }
            git init -q "third_party/externals/$dep"
            git -C "third_party/externals/$dep" fetch -q --depth 1 "${url%@*}" "${url##*@}"
            git -C "third_party/externals/$dep" checkout -q FETCH_HEAD
        done
        # Third-party code compiled in keeps its symbols to itself: the patch below exports
        # Skia's by default, and an exported jpeg_* or (unrenamed) ICU function would take
        # calls meant for the system's libjpeg or ICU in the same process. A config, not
        # cflags: GN puts a target's own flags before its configs', so only a config comes
        # after the default -fvisibility=default.
        python3 - <<'PYEOF'
p = "third_party/third_party.gni"
s = open(p).read()
if "sw_hidden" not in s:
    s = s.replace('  target(_mode, target_name) {\n    if (enabled) {',
                  '  config(target_name + "_sw_hidden") {\n    cflags = [ "-fvisibility=hidden" ]\n  }\n\n'
                  '  target(_mode, target_name) {\n    if (enabled) {', 1)
    s = s.replace('      if (defined(invoker.configs)) {\n        configs += invoker.configs\n      }',
                  '      if (defined(invoker.configs)) {\n        configs += invoker.configs\n      }\n'
                  '      configs += [ ":" + target_name + "_sw_hidden" ]', 1)
    assert s.count("sw_hidden") == 2, "third_party.gni changed upstream: update skia-build.sh"
    open(p, "w").write(s)
PYEOF
    fi

    # Make libskia.so and component modules export symbols by default so that
    # components (sksg, skottie, svg) can resolve Skia internals without hidden symbol errors.
    sed -i 's/"-fvisibility=hidden"/"-fvisibility=default"/g' gn/skia/BUILD.gn

    # Upstream components don't export classes with export macros when built as
    # shared libraries: compile them with default visibility.
    python3 - <<'PYEOF'
p = "modules/skparagraph/BUILD.gn"
s = open(p).read()
if "myshell_export" not in s:
    s = s.replace('skia_component("skparagraph") {', 'config("myshell_export") {\n    cflags = [ "-fvisibility=default" ]\n  }\n\n  skia_component("skparagraph") {\n    configs = [ ":myshell_export" ]', 1)
    open(p, "w").write(s)

for m in ["sksg", "skottie", "svg"]:
    p = f"modules/{m}/BUILD.gn"
    s = open(p).read()
    if "myshell_export" in s:
        continue
    idx = s.find(f'skia_component("{m}")')
    if idx != -1:
        s = s[:idx] + 'config("myshell_export") {\n  cflags = [ "-fvisibility=default" ]\n}\n\n' + s[idx:]
        s = s.replace('configs = [ "../../:skia_private" ]', 'configs = [\n    "../../:skia_private",\n    ":myshell_export",\n  ]', 1)
        open(p, "w").write(s)
PYEOF
}

# The GCC whose libstdc++ clang compiles Skia against: g++'s own, the one the C++ build (the
# plugin, the apps) uses, so both agree on one libstdc++. Left to itself clang takes the newest
# folder in /usr/lib/gcc, which can be a GCC whose C++ headers aren't installed: on Ubuntu 24.04
# clang-18 brings libgcc-14-dev but not libstdc++-14-dev, and every file then fails with
# "'string' file not found". Used only if this clang takes --gcc-install-dir (clang 16+) and can
# compile C++ with it; else clang's own choice, as before.
gcc_install_dir() {
    [ -n "${SKIA_GCC_INSTALL_DIR:-}" ] && { echo "$SKIA_GCC_INSTALL_DIR"; return; }
    command -v g++ >/dev/null || return 0
    local d; d=$(dirname "$(g++ -print-libgcc-file-name 2>/dev/null)")
    [ -d "$d" ] || return 0
    echo '#include <string>' | clang++ --gcc-install-dir="$d" -std=c++20 -x c++ -fsyntax-only - 2>/dev/null && echo "$d"
    return 0
}

configure() {
    mkdir -p "$out"
    local gcc_dir; gcc_dir=$(gcc_install_dir)
    local sys_icu=true sys_jpeg=true
    [ -n "$portable" ] && sys_icu=false sys_jpeg=false
    cat >"$out/args.gn" <<EOF
# Skia for the myshell-core plugin: shared, GL only, system libs${portable:+ but ICU and libjpeg-turbo}.
is_official_build = true
is_component_build = true
is_debug = false
cc = "clang"
cxx = "clang++"
target_cpu = "$cpu"
skia_use_system_icu = $sys_icu
skia_use_system_libjpeg_turbo = $sys_jpeg
EOF
    # Each library finds the others in its own folder: \$ORIGIN (gn's escape for a literal $).
    # Without it libskottie.so finds libsksg.so only through the program's RUNPATH, which isn't
    # inherited by dependencies: the plugin and the apps then fail to load.
    local ldflags='"-Wl,-rpath,\$ORIGIN"'
    if [ -n "$gcc_dir" ]; then
        echo "skia-build.sh: clang compiles against $gcc_dir (g++'s libstdc++)"
        echo "extra_cflags = [ \"--gcc-install-dir=$gcc_dir\" ]" >>"$out/args.gn"
        ldflags="\"--gcc-install-dir=$gcc_dir\", $ldflags"
    fi
    echo "extra_ldflags = [ $ldflags ]" >>"$out/args.gn"
    cat >>"$out/args.gn" <<'EOF'

skia_use_gl = true
skia_use_egl = true
skia_use_vulkan = false
skia_use_dawn = false
skia_enable_pdf = false
skia_enable_tools = false

skia_use_fontconfig = true
skia_use_freetype = true
skia_use_system_freetype2 = true
skia_use_system_harfbuzz = true
skia_use_system_libpng = true
skia_use_system_libwebp = true
skia_use_system_zlib = true
skia_use_expat = true
skia_use_system_expat = false

skia_use_wuffs = true
skia_use_dng_sdk = false
skia_use_piex = false
skia_use_libjxl_decode = false
skia_use_libavif = false

skia_enable_skshaper = true
skia_enable_skparagraph = true
skia_enable_skunicode = true
skia_enable_svg = true
skia_enable_skottie = true

# Chrome's allocator/raw_ptr checks: not inside the compositor.
skia_use_partition_alloc = false
EOF
    bin/gn gen "$out"
}

build() {
    fetch
    configure
    nice -n 15 ionice -c3 ninja -j"$jobs" -C "$out" skia "${modules[@]/#/modules/}"
}

# The defines a consumer compiles with: each target's public config, as gn
# reports it (the headers' inline code must agree with the library's).
defines_of() {
    local out_def
    if out_def=$(cd "$src" && bin/gn desc "$out" "$1" defines 2>&1); then
        echo "$out_def" | sed '/^$/d' | tr '\n' ';' | sed 's/;$//'
    fi
}

install_() {
    cd "$src"
    rm -rf "$prefix" && mkdir -p "$prefix/lib" "$prefix/lib/cmake/Skia"
    local l
    for l in skia skparagraph skshaper skunicode_core skunicode_icu sksg skottie svg jsonreader; do
        [ -f "$out/lib$l.so" ] && cp -a "$out/lib$l.so" "$prefix/lib/"
    done
    # Headers keep Skia's own layout (they include "include/..." and
    # "modules/<m>/include/..." from the root).
    cp -a include "$prefix/"
    # Internal headers the installed ones include (skunicode: SkUTF.h, skresources: SkTHash.h).
    mkdir -p "$prefix/src/core" && cp -a src/core/*.h "$prefix/src/core/"
    # Public headers include skcms (colour management) from modules/.
    mkdir -p "$prefix/modules/skcms/src"
    cp -a modules/skcms/skcms.h "$prefix/modules/skcms/"
    cp -a modules/skcms/src/skcms_public.h "$prefix/modules/skcms/src/"
    for m in "${modules[@]}" skresources; do
        mkdir -p "$prefix/modules/$m"
        cp -a "modules/$m/include" "$prefix/modules/$m/"
    done
    # Skottie public headers include internal parser headers from modules/skottie/src/
    cp -a modules/skottie/src "$prefix/modules/skottie/"
    local core paragraph shaper unicode sksg skottie svg
    core="$(defines_of //:skia_public);SK_GL"
    paragraph=$(defines_of //modules/skparagraph:public_config)
    shaper=$(defines_of //modules/skshaper:public_config)
    unicode=$(defines_of //modules/skunicode:public_config)
    sksg=$(defines_of //modules/sksg:public_config)
    skottie=$(defines_of //modules/skottie:public_config)
    svg=$(defines_of //modules/svg:public_config)
    cat >"$prefix/lib/cmake/Skia/SkiaConfig.cmake" <<EOF
# Skia chrome/m$milestone (scripts/skia-build.sh in myshell-core).
get_filename_component(_skia_root "\${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(Skia_VERSION $milestone)
function(_skia_lib name file defines)
    add_library(Skia::\${name} SHARED IMPORTED)
    set_target_properties(Skia::\${name} PROPERTIES
        IMPORTED_LOCATION "\${_skia_root}/lib/\${file}"
        INTERFACE_INCLUDE_DIRECTORIES "\${_skia_root}"
        INTERFACE_COMPILE_DEFINITIONS "\${defines}"
        INTERFACE_COMPILE_FEATURES cxx_std_17)
endfunction()
if(NOT TARGET Skia::skia)
    _skia_lib(skia libskia.so "$core")
    _skia_lib(skunicode libskunicode_core.so "$unicode")
    add_library(Skia::skunicode_icu SHARED IMPORTED)
    set_target_properties(Skia::skunicode_icu PROPERTIES IMPORTED_LOCATION "\${_skia_root}/lib/libskunicode_icu.so")
    _skia_lib(skshaper libskshaper.so "$shaper")
    _skia_lib(skparagraph libskparagraph.so "$paragraph")
    _skia_lib(sksg libsksg.so "$sksg")
    _skia_lib(skottie libskottie.so "$skottie")
    _skia_lib(svg libsvg.so "$svg")
    if(EXISTS "\${_skia_root}/lib/libjsonreader.so")
        _skia_lib(jsonreader libjsonreader.so "")
    endif()
    foreach(_m skunicode skshaper skparagraph sksg skottie svg jsonreader)
        if(TARGET Skia::\${_m})
            set_property(TARGET Skia::\${_m} APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::skia)
        endif()
    endforeach()
    set_property(TARGET Skia::skunicode APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::skunicode_icu)
    set_property(TARGET Skia::skparagraph APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::skshaper Skia::skunicode)
    set_property(TARGET Skia::skshaper APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::skunicode)
    set_property(TARGET Skia::skottie APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::sksg Skia::skshaper Skia::skunicode)
    if(TARGET Skia::jsonreader)
        set_property(TARGET Skia::skottie APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::jsonreader)
    endif()
    set_property(TARGET Skia::svg APPEND PROPERTY INTERFACE_LINK_LIBRARIES Skia::skshaper Skia::skunicode)
endif()
set(Skia_LIBRARY_DIR "\${_skia_root}/lib")
EOF
    echo "installed Skia m$milestone in $prefix: $(du -sh "$prefix" | cut -f1)"
    ls "$prefix/lib"
}

case "${1:-all}" in
    build) build ;;
    install) install_ ;;
    clean) rm -rf "$src"; echo "deleted $src" ;;
    all) build; install_ ;;
    *) echo "usage: $0 [build|install|clean|all]" >&2; exit 2 ;;
esac
