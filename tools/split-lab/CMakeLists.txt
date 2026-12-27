# stillwater-split-lab: does the interface keep up when it's painted in a process of its own? A stand-in compositor (glass, a
# bar, a popout) with its canvases painted in place, on a raster thread (as today) and by another process over dmabufs.
# Standalone, not installed (main.cpp says what it measures):
#   cmake -S tools/split-lab -B build/split-lab && cmake --build build/split-lab -j4
#   build/split-lab/stillwater-split-lab            # every case, about a minute
#   build/split-lab/stillwater-split-lab --window   # look at it
cmake_minimum_required(VERSION 3.20)
project(stillwater-split-lab LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(PkgConfig REQUIRED)
pkg_check_modules(SL REQUIRED IMPORTED_TARGET wayland-client wayland-egl egl glesv2 gbm libdrm)
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Shared Skia install")
find_package(Skia REQUIRED CONFIG PATHS ${MYSHELL_SKIA_DIR} NO_DEFAULT_PATH)
# The kit (sw::ui_kit) from this checkout's libs/; only what the lab links is built.
if(NOT TARGET sw_ui_kit)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs EXCLUDE_FROM_ALL)
endif()
pkg_get_variable(WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${GEN})
set(XDG ${WL_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml)
add_custom_command(OUTPUT ${GEN}/xdg-shell-client-protocol.h ${GEN}/xdg-shell-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${XDG} ${GEN}/xdg-shell-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${XDG} ${GEN}/xdg-shell-protocol.c
    DEPENDS ${XDG})
add_executable(stillwater-split-lab main.cpp painters.cpp gfx.cpp window.cpp
    ${GEN}/xdg-shell-client-protocol.h ${GEN}/xdg-shell-protocol.c)
target_include_directories(stillwater-split-lab PRIVATE ${GEN})
target_compile_options(stillwater-split-lab PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers>)
target_link_libraries(stillwater-split-lab PRIVATE sw::ui_kit Skia::skia PkgConfig::SL)
set_target_properties(stillwater-split-lab PROPERTIES BUILD_RPATH "${Skia_LIBRARY_DIR}")
