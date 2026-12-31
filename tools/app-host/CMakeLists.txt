# stillwater-app: a package's app part (app.wasm) in a process of its own (docs/plugins.md, "Apps").
# Built from the top-level CMakeLists only (it needs sw::plugin_draw, hence Skia). The plugin runtime
# is opened at run time (the interface layer's swr_dl.cpp): MYSHELL_WASM_LIB, else STILLWATER_WASM_LIB.
find_package(PkgConfig REQUIRED)
pkg_check_modules(APPHOST_DEPS REQUIRED IMPORTED_TARGET wayland-client wayland-egl egl glesv2 xkbcommon libsystemd libcurl)
# media (sdk/wit/media.wit): libmpv plays, libavformat reads tags and pictures (Fedora: mpv-libs-devel,
# ffmpeg-free-devel). Both are opened at run time, so only their headers are needed here: libmpv by
# libs/video's loader, FFmpeg by media_tags.cpp (the major version of these headers). A portable build
# carries its own FFmpeg (scripts/dist/ffmpeg-build.sh: libavformat_sw.so.N; PKG_CONFIG_PATH finds its
# headers, MYSHELL_FFMPEG_SUFFIX=_sw names it, MYSHELL_FFMPEG_RPATH is where it is installed).
pkg_check_modules(APPHOST_MPV REQUIRED mpv)
pkg_check_modules(APPHOST_MEDIA REQUIRED libavformat libavcodec libavutil)
set(MYSHELL_FFMPEG_SUFFIX "" CACHE STRING "FFmpeg library name suffix (a portable build's own: _sw)")
set(MYSHELL_FFMPEG_RPATH "" CACHE STRING "RPATH entry for a bundled FFmpeg (e.g. $ORIGIN/../lib/stillwater/ffmpeg)")
pkg_get_variable(APPHOST_WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(_gen ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${_gen})
set(_proto)
foreach(xml
    ${APPHOST_WL_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml
    ${APPHOST_WL_PROTOCOLS}/stable/viewporter/viewporter.xml
    ${APPHOST_WL_PROTOCOLS}/staging/fractional-scale/fractional-scale-v1.xml
    ${APPHOST_WL_PROTOCOLS}/staging/cursor-shape/cursor-shape-v1.xml
    ${APPHOST_WL_PROTOCOLS}/stable/tablet/tablet-v2.xml
    ${APPHOST_WL_PROTOCOLS}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
    ${APPHOST_WL_PROTOCOLS}/unstable/text-input/text-input-unstable-v3.xml
    ${APPHOST_WL_PROTOCOLS}/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/ext-background-effect-v1.xml
    ${CMAKE_CURRENT_SOURCE_DIR}/../../protocols/stillwater-touch-v1.xml)
    get_filename_component(base ${xml} NAME_WE)
    add_custom_command(OUTPUT ${_gen}/${base}-client-protocol.h ${_gen}/${base}-protocol.c
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${_gen}/${base}-client-protocol.h
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${_gen}/${base}-protocol.c
        DEPENDS ${xml})
    list(APPEND _proto ${_gen}/${base}-client-protocol.h ${_gen}/${base}-protocol.c)
endforeach()

set(_ext ${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/stillwater)
add_executable(stillwater-app main.cpp app.cpp reach.cpp stacks.cpp wl.cpp dnd.cpp frame.cpp folders.cpp endpoint_card.cpp net.cpp sockets.cpp outside.cpp media.cpp media_tags.cpp montage.cpp montage_graph.cpp mpris.cpp player.cpp video.cpp resolver.cpp installer.cpp compiled.cpp ${_ext}/ext/swr_dl.cpp ${_proto})
target_include_directories(stillwater-app PRIVATE ${_gen} ${CMAKE_CURRENT_SOURCE_DIR} ${_ext}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/include
    ${APPHOST_MPV_INCLUDE_DIRS} ${APPHOST_MEDIA_INCLUDE_DIRS})
target_compile_definitions(stillwater-app PRIVATE MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}" MYSHELL_FFMPEG_SUFFIX="${MYSHELL_FFMPEG_SUFFIX}" MYSHELL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(stillwater-app PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers>)
target_link_libraries(stillwater-app PRIVATE sw::net sw::services sw::plugin_draw sw::plugin_preview sw::plugins sw::ui_kit sw::ui_a11y sw::util sw::video PkgConfig::APPHOST_DEPS ${CMAKE_DL_LIBS})
set(_apphost_rpath "${MYSHELL_SKIA_RPATH}")
if(MYSHELL_FFMPEG_RPATH)
    list(APPEND _apphost_rpath "${MYSHELL_FFMPEG_RPATH}")
endif()
set_target_properties(stillwater-app PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${_apphost_rpath}")

# What an app's process may reach (outside.hpp), tried by itself: tests/outside.py runs it.
add_executable(app-outside-test EXCLUDE_FROM_ALL tests/outside_test.cpp outside.cpp net.cpp resolver.cpp ${_ext}/ext/swr_dl.cpp)
target_include_directories(app-outside-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${_ext} ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include
    ${APPHOST_MPV_INCLUDE_DIRS})
target_compile_definitions(app-outside-test PRIVATE MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}" MYSHELL_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(app-outside-test PRIVATE sw::net sw::plugins sw::util sw::video PkgConfig::APPHOST_DEPS ${CMAKE_DL_LIBS})

# A timeline's filter graph (montage_graph.hpp), what is refused and real ffmpeg over the rest.
if(BUILD_TESTING)
    add_executable(montage_graph_test tests/montage_graph_test.cpp montage_graph.cpp)
    target_link_libraries(montage_graph_test PRIVATE sw::util)
    add_test(NAME app-montage-graph COMMAND montage_graph_test)
    # Files played by descriptor, and lists of other files refused (Player::serveFiles).
    add_executable(serve_files_test tests/serve_files_test.cpp)
    target_link_libraries(serve_files_test PRIVATE sw::video)
    add_test(NAME app-serve-files COMMAND serve_files_test)
endif()
