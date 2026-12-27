# stillwater-audio-lab: can a window's sound be heard where the window is, up and down too, on earphones?
# Standalone, not installed:
#   cmake -S tools/audio-lab -B build/audio-lab && cmake --build build/audio-lab
#   build/audio-lab/stillwater-audio-lab [--file SONG] [--sofa EARS.sofa]... | --check | --wav OUT.wav | --shot OUT.png
cmake_minimum_required(VERSION 3.20)
project(stillwater-audio-lab LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(AL REQUIRED IMPORTED_TARGET wayland-client xkbcommon libpulse-simple)
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Shared Skia install")
find_package(Skia REQUIRED CONFIG PATHS ${MYSHELL_SKIA_DIR} NO_DEFAULT_PATH)
pkg_get_variable(WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${GEN})
set(XDG ${WL_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml)
add_custom_command(OUTPUT ${GEN}/xdg-shell-client-protocol.h ${GEN}/xdg-shell-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${XDG} ${GEN}/xdg-shell-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${XDG} ${GEN}/xdg-shell-protocol.c
    DEPENDS ${XDG})
add_executable(stillwater-audio-lab main.cpp engine.cpp ../../libs/spatial/spatial/ears.cpp sounds.cpp learn.cpp check.cpp
    ${GEN}/xdg-shell-client-protocol.h ${GEN}/xdg-shell-protocol.c)
target_include_directories(stillwater-audio-lab PRIVATE ${GEN} ../../libs/spatial)
target_compile_options(stillwater-audio-lab PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers>)
# The convolutions are plain loops: the compiler makes them SIMD only when sums may be reordered.
set_source_files_properties(engine.cpp PROPERTIES COMPILE_OPTIONS "-O3;-ffast-math")
target_link_libraries(stillwater-audio-lab PRIVATE Skia::skia PkgConfig::AL Threads::Threads ${CMAKE_DL_LIBS})
set_target_properties(stillwater-audio-lab PROPERTIES BUILD_RPATH "${Skia_LIBRARY_DIR}")
enable_testing()
add_test(NAME audio COMMAND stillwater-audio-lab --check)
