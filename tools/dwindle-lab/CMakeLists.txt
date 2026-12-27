# stillwater-dwindle-lab: the tiling model (plugin/stillwater/roles/lanes.hpp) on a scale model of any screen: portrait,
# ultrawide, any size and scale. Standalone, not installed (lanes_test: the model's test):
#   cmake -S tools/dwindle-lab -B build/dwindle-lab && cmake --build build/dwindle-lab
#   build/dwindle-lab/stillwater-dwindle-lab [--screen 3440x1440@1.25] [--windows N] [--text] ...
cmake_minimum_required(VERSION 3.20)
project(stillwater-dwindle-lab LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DL REQUIRED IMPORTED_TARGET wayland-client xkbcommon)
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
add_executable(stillwater-dwindle-lab main.cpp ${GEN}/xdg-shell-client-protocol.h ${GEN}/xdg-shell-protocol.c)
target_include_directories(stillwater-dwindle-lab PRIVATE ${GEN} ${ROOT}/plugin/include ${ROOT}/plugin/stillwater/roles)
target_compile_options(stillwater-dwindle-lab PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers>)
target_link_libraries(stillwater-dwindle-lab PRIVATE Skia::skia PkgConfig::DL)
set_target_properties(stillwater-dwindle-lab PROPERTIES BUILD_RPATH "${Skia_LIBRARY_DIR}")

enable_testing()
add_executable(lanes_test lanes_test.cpp)
target_include_directories(lanes_test PRIVATE ${ROOT}/plugin/include ${ROOT}/plugin/stillwater/roles)
target_compile_options(lanes_test PRIVATE -Wall -Wextra)
add_test(NAME lanes COMMAND lanes_test)
