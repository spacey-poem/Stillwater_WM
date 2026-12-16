# StillwaterSDK CMake package configuration
get_filename_component(_sw_sdk_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(STILLWATER_SDK_ROOT "${_sw_sdk_root}")
set(STILLWATER_PROTOCOLS_DIR "${_sw_sdk_root}/share/stillwater-sdk/protocols")

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(_SW_UTIL_DEPS REQUIRED IMPORTED_TARGET libsystemd libcurl sqlite3 freetype2 harfbuzz)
pkg_check_modules(_SW_SVC_DEPS  REQUIRED IMPORTED_TARGET libsystemd libpulse)

if(NOT TARGET Skia::skia)
    set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Shared Skia install")
    find_package(Skia REQUIRED CONFIG PATHS "${MYSHELL_SKIA_DIR}")
endif()

if(NOT TARGET sw_util)
    add_library(sw_util STATIC IMPORTED)
    set_target_properties(sw_util PROPERTIES
        IMPORTED_LOCATION "${_sw_sdk_root}/lib/libsw_util.a"
        INTERFACE_INCLUDE_DIRECTORIES "${_sw_sdk_root}/include"
        INTERFACE_LINK_LIBRARIES "PkgConfig::_SW_UTIL_DEPS;Threads::Threads")
    add_library(sw::util ALIAS sw_util)
endif()

if(NOT TARGET sw_ui_kit)
    add_library(sw_ui_kit STATIC IMPORTED)
    set_target_properties(sw_ui_kit PROPERTIES
        IMPORTED_LOCATION "${_sw_sdk_root}/lib/libsw_ui_kit.a"
        INTERFACE_INCLUDE_DIRECTORIES "${_sw_sdk_root}/include"
        INTERFACE_COMPILE_DEFINITIONS "MYSHELL_HAVE_SKIA"
        INTERFACE_LINK_LIBRARIES "sw::util;Skia::skia;Skia::skshaper;Skia::skunicode;Skia::skottie;Skia::svg")
    add_library(sw::ui_kit ALIAS sw_ui_kit)
endif()

if(NOT TARGET sw_services)
    add_library(sw_services STATIC IMPORTED)
    set_target_properties(sw_services PROPERTIES
        IMPORTED_LOCATION "${_sw_sdk_root}/lib/libsw_services.a"
        INTERFACE_INCLUDE_DIRECTORIES "${_sw_sdk_root}/include"
        INTERFACE_LINK_LIBRARIES "sw::util;PkgConfig::_SW_SVC_DEPS;Threads::Threads")
    add_library(sw::services ALIAS sw_services)
endif()

if(NOT TARGET sw_video)
    add_library(sw_video STATIC IMPORTED)
    set_target_properties(sw_video PROPERTIES
        IMPORTED_LOCATION "${_sw_sdk_root}/lib/libsw_video.a"
        INTERFACE_INCLUDE_DIRECTORIES "${_sw_sdk_root}/include"
        INTERFACE_LINK_LIBRARIES "sw::util;${CMAKE_DL_LIBS}")
    add_library(sw::video ALIAS sw_video)
endif()

set(StillwaterSDK_FOUND TRUE)
