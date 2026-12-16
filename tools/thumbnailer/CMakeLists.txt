# myshell-thumbnailer: one file's thumbnail record (ThumbHash, a WebP poster, a video's storyboard) in a
# process of its own, for Files (libs/ui thumbnail.cpp) and the vault (tools/vault thumbnailer.cpp).
# Skia decodes and encodes pictures; FFmpeg is opened at run time (only its headers here: the system's
# libav*.so.N, else a portable build's own, MYSHELL_FFMPEG_SUFFIX); PDFs go to poppler's pdftoppm.
find_package(PkgConfig REQUIRED)
pkg_check_modules(THUMB_FFMPEG libavformat libavcodec libavutil)
find_package(ZLIB REQUIRED)
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Shared Skia install")
find_package(Skia REQUIRED CONFIG PATHS ${MYSHELL_SKIA_DIR})
if(NOT THUMB_FFMPEG_FOUND)
    message(STATUS "myshell-thumbnailer: no FFmpeg headers (ffmpeg-free-devel / libavformat-dev): no thumbnails beyond Files' own")
    return()
endif()
set(MYSHELL_FFMPEG_SUFFIX "" CACHE STRING "FFmpeg library name suffix (a portable build's own: _sw)")
set(MYSHELL_FFMPEG_RPATH "" CACHE STRING "RPATH entry for a bundled FFmpeg (e.g. $ORIGIN/../lib/stillwater/ffmpeg)")

add_library(sw_thumbhash STATIC thumbhash.cpp)
target_include_directories(sw_thumbhash PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(sw_thumbhash PRIVATE -Wall -Wextra)

add_executable(myshell-thumbnailer main.cpp)
target_include_directories(myshell-thumbnailer PRIVATE ${THUMB_FFMPEG_INCLUDE_DIRS})
target_compile_definitions(myshell-thumbnailer PRIVATE MYSHELL_FFMPEG_SUFFIX="${MYSHELL_FFMPEG_SUFFIX}")
target_compile_options(myshell-thumbnailer PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
target_link_libraries(myshell-thumbnailer PRIVATE sw_thumbhash sw_vault_format Skia::skia Skia::svg ZLIB::ZLIB ${CMAKE_DL_LIBS})
set(_thumb_rpath "${MYSHELL_SKIA_RPATH}")
if(MYSHELL_FFMPEG_RPATH)
    list(APPEND _thumb_rpath "${MYSHELL_FFMPEG_RPATH}")
endif()
# Beside stillwater-files-neo and myshell-vault, where both look first
set_target_properties(myshell-thumbnailer PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tools/files-neo
    BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${_thumb_rpath}")

if(BUILD_TESTING)
    add_executable(thumbnailer_test tests/thumbnailer_test.cpp)
    target_link_libraries(thumbnailer_test PRIVATE sw_thumbhash sw_vault_format)
    target_compile_definitions(thumbnailer_test PRIVATE THUMBNAILER="$<TARGET_FILE:myshell-thumbnailer>")
    add_test(NAME thumbnailer COMMAND thumbnailer_test)
endif()
