cmake_minimum_required(VERSION 3.16)
project(stillwater-lock LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# The session's lock screen and user switch prompt (main.cpp).
find_package(PkgConfig REQUIRED)
# libsystemd: sd-bus for fprintd (the fingerprint reader, ../../libs/util/util/fprint.cpp).
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET wayland-client xkbcommon cairo pangocairo fontconfig libsystemd)
# libcrypt's header only: pin.cpp opens libcrypt.so.2 or .so.1 at run time (Debian names it .so.1).
pkg_check_modules(CRYPT REQUIRED libcrypt)
pkg_get_variable(WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(GEN ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${GEN})
set(PROTO_SOURCES)
foreach(xml
        ${WL_PROTOCOLS}/staging/ext-session-lock/ext-session-lock-v1.xml
        ${WL_PROTOCOLS}/staging/fractional-scale/fractional-scale-v1.xml
        ${WL_PROTOCOLS}/stable/viewporter/viewporter.xml)
    get_filename_component(base ${xml} NAME_WE)
    add_custom_command(OUTPUT ${GEN}/${base}-client-protocol.h ${GEN}/${base}-protocol.c
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${GEN}/${base}-client-protocol.h
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${GEN}/${base}-protocol.c
        DEPENDS ${xml})
    list(APPEND PROTO_SOURCES ${GEN}/${base}-client-protocol.h ${GEN}/${base}-protocol.c)
endforeach()

# The theme: the Skia UI's own reader, curves and role fallbacks
# (app_theme.json; no Qt), with theme_shim.cpp for the read-only configPath helper.
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()
add_executable(stillwater-lock main.cpp art.cpp glyphs.cpp keyboard.cpp lock_words.cpp look.cpp pin.cpp status.cpp theme_shim.cpp view.cpp
    # (The keys alone: nothing that draws with Skia.)
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/shell_ui/shell_ui/prompts/osk_keys.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/account.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/face.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/fprint.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/lock_theme.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/login_look.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/qsettings_ini.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/time_format.cpp
    ${PROTO_SOURCES})
target_include_directories(stillwater-lock PRIVATE ${GEN} ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/shell_ui)
target_include_directories(stillwater-lock PRIVATE ${CRYPT_INCLUDE_DIRS})
target_link_libraries(stillwater-lock PRIVATE sw::theme PkgConfig::DEPS pam ${CMAKE_DL_LIBS})
# install.sh copies the binary from the build tree, so it keeps the build rpath: no rpath at all
# (it links only system libraries), or a release would carry the build machine's library folders.
set_target_properties(stillwater-lock PROPERTIES BUILD_WITH_INSTALL_RPATH ON)
target_compile_options(stillwater-lock PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter>)

add_executable(lock_words_test EXCLUDE_FROM_ALL lock_words_test.cpp lock_words.cpp)
