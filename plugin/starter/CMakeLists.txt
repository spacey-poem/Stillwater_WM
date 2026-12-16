cmake_minimum_required(VERSION 3.16)
project(myshell-interface LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# The interface layer myshell-preview loads (--plugin / MYSHELL_PREVIEW_PLUGIN)
# and reloads whenever this file changes.
add_library(myshell-interface SHARED starter.cpp)
target_include_directories(myshell-interface PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)

# The protocol XMLs the plugin hands to the compositor's bridge (this
# project's protocols/).
get_filename_component(MYSHELL_PROTOCOLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../protocols" ABSOLUTE)
target_compile_definitions(myshell-interface PRIVATE MYSHELL_PROTOCOLS_DIR="${MYSHELL_PROTOCOLS_DIR}")

# Only myshell_module_init is exported; nothing else can clash with the
# compositor or with the previous version still mapped during a reload.
set_target_properties(myshell-interface PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
target_link_options(myshell-interface PRIVATE -Wl,--no-undefined)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC marks inline statics and template statics STB_GNU_UNIQUE, which
    # makes dlclose() a no-op and binds the next version to the old one's
    # copies: off, so every reload really is the new code.
    target_compile_options(myshell-interface PRIVATE -fno-gnu-unique)
endif()
target_compile_options(myshell-interface PRIVATE -Wall -Wextra)

# Optional: Skia (scripts/skia-build.sh) for the canvas demo; without it the
# demo paints with plain GL clears. A shared libskia, found by RPATH.
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Skia install prefix (scripts/skia-build.sh)")
find_package(Skia CONFIG QUIET PATHS "${MYSHELL_SKIA_DIR}" NO_DEFAULT_PATH)
if(Skia_FOUND)
    message(STATUS "canvas demo: Skia m${Skia_VERSION} from ${MYSHELL_SKIA_DIR}")
    target_link_libraries(myshell-interface PRIVATE Skia::skia)
    target_compile_definitions(myshell-interface PRIVATE MYSHELL_HAVE_SKIA)
    set_target_properties(myshell-interface PROPERTIES BUILD_RPATH "${Skia_LIBRARY_DIR}" INSTALL_RPATH "${Skia_LIBRARY_DIR}")
else()
    message(STATUS "canvas demo: no Skia in ${MYSHELL_SKIA_DIR}, plain GL")
endif()
