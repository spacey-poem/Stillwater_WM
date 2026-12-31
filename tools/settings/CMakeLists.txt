cmake_minimum_required(VERSION 3.20)
project(stillwater-settings LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET wayland-client wayland-egl egl glesv2 xkbcommon libsystemd libcurl)
set(MYSHELL_SKIA_DIR "$ENV{HOME}/.local/opt/skia-m157" CACHE PATH "Shared Skia install")
find_package(Skia REQUIRED CONFIG PATHS ${MYSHELL_SKIA_DIR})
set(MYSHELL_SKIA_RPATH "${Skia_LIBRARY_DIR}" CACHE PATH "Skia runtime library directory")
pkg_get_variable(WL_PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(GEN ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${GEN})

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/CMakeLists.txt")
    set(_SW_PROTO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../protocols")
    set(_SW_FILES_PREFS "${CMAKE_CURRENT_SOURCE_DIR}/../files-neo/prefs.cpp")
    set(_SW_TILING_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/stillwater/roles" "${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/include")  # lanes.hpp
    set(_SW_FPRINT "${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util/util/fprint.cpp")  # fprintd (not in sw_util: sd-bus)
    if(NOT TARGET sw_util)
        add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
    endif()
else()
    set(STILLWATER_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Stillwater SDK root")
    find_package(StillwaterSDK REQUIRED CONFIG PATHS "${STILLWATER_SDK_DIR}" NO_DEFAULT_PATH)
    set(_SW_PROTO_DIR "${STILLWATER_PROTOCOLS_DIR}")
    set(_SW_FILES_PREFS "${CMAKE_CURRENT_SOURCE_DIR}/../files-neo/prefs.cpp")
    # The SDK has lanes.hpp beside plugin.h (stage-sdk.sh).
    set(_SW_TILING_DIRS "${STILLWATER_SDK_ROOT}/include/stillwater" "${STILLWATER_SDK_ROOT}/include/stillwater-sdk/stillwater")
    # The SDK copies libs/util/util whole (stage-sdk.sh), sources included.
    set(_SW_FPRINT "${STILLWATER_SDK_ROOT}/include/util/fprint.cpp")
    if(NOT EXISTS "${_SW_FPRINT}")
        set(_SW_FPRINT "${STILLWATER_SDK_ROOT}/include/stillwater-sdk/util/fprint.cpp")
    endif()
endif()

set(PROTO_SOURCES)
foreach(xml
    ${WL_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml
    ${WL_PROTOCOLS}/stable/viewporter/viewporter.xml
    ${WL_PROTOCOLS}/staging/fractional-scale/fractional-scale-v1.xml
    ${WL_PROTOCOLS}/staging/cursor-shape/cursor-shape-v1.xml
    ${WL_PROTOCOLS}/staging/xdg-activation/xdg-activation-v1.xml
    ${WL_PROTOCOLS}/stable/tablet/tablet-v2.xml
    ${WL_PROTOCOLS}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
    ${WL_PROTOCOLS}/unstable/text-input/text-input-unstable-v3.xml
    ${_SW_PROTO_DIR}/ext-background-effect-v1.xml
    ${_SW_PROTO_DIR}/stillwater-touch-v1.xml
    ${_SW_PROTO_DIR}/myshell-settings-v1.xml)
    get_filename_component(base ${xml} NAME_WE)
    add_custom_command(OUTPUT ${GEN}/${base}-client-protocol.h ${GEN}/${base}-protocol.c
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${GEN}/${base}-client-protocol.h
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${GEN}/${base}-protocol.c
        DEPENDS ${xml})
    list(APPEND PROTO_SOURCES ${GEN}/${base}-client-protocol.h ${GEN}/${base}-protocol.c)
endforeach()

add_executable(stillwater-settings main.cpp single_instance.cpp app.cpp edge_rim.cpp access.cpp sidebar.cpp content.cpp notices.cpp notice_queue.cpp terminal.cpp pages.cpp
    net_usage.cpp net_broker.cpp screen_usage.cpp power_prefs.cpp appearance_prefs.cpp display_prefs.cpp
    wl/display.cpp wl/egl.cpp wl/input.cpp
    pages/wifi.cpp pages/system_network.cpp pages/bluetooth.cpp pages/location.cpp pages/battery.cpp pages/sound.cpp pages/player.cpp pages/appearance.cpp pages/style.cpp pages/cursor.cpp pages/windows.cpp pages/display.cpp pages/rotation.cpp pages/desktop_preview.cpp pages/experiments.cpp blur_trace.cpp pages/timers.cpp pages/time.cpp pages/language.cpp pages/ime.cpp ime_store.cpp pages/pointer.cpp pointer_prefs.cpp pages/keys.cpp shortcut_keys.cpp pages/startup.cpp pages/lock.cpp pages/signin.cpp fingerprint_pam.cpp ${_SW_FPRINT} pages/options.cpp ${_SW_FILES_PREFS} pages/calendars.cpp pages/capture.cpp pages/permissions.cpp pages/screen_time.cpp pages/disk_cleanup.cpp pages/app_menus.cpp pages/agent.cpp pages/speech.cpp pages/accessibility.cpp pages/assign_workspaces.cpp pages/plugins_page.cpp pages/packages.cpp pages/desktop.cpp pages/tray.cpp pages/notifications.cpp fan_curve.cpp
    plugins/register.cpp plugin_ui.cpp ../../plugin/stillwater/ext/swr_dl.cpp
    ${PROTO_SOURCES})
target_include_directories(stillwater-settings PRIVATE ${GEN} ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(pages/desktop_preview.cpp PROPERTIES INCLUDE_DIRECTORIES "${_SW_TILING_DIRS}")
target_compile_options(stillwater-settings PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wno-unused-parameter;-Wno-missing-field-initializers;-fno-rtti>)
target_link_libraries(stillwater-settings PRIVATE sw::ui_a11y sw::plugin_draw sw::plugin_fetch sw::plugin_preview sw::net sw::ui_kit sw::ui_terminal sw::plugins sw::services sw::speech sw::video sw::util PkgConfig::DEPS ${CMAKE_DL_LIBS} Threads::Threads)
target_include_directories(stillwater-settings PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../plugin/stillwater)
target_compile_definitions(stillwater-settings PRIVATE MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}")
set_target_properties(stillwater-settings PROPERTIES ENABLE_EXPORTS ON BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${MYSHELL_SKIA_RPATH}")

# The settings plugins are installed in lib/stillwater/settings-plugins/: a relative rpath
# (install.sh's, written for bin/) points from there; an absolute one stays as it is.
string(REPLACE "$ORIGIN/../lib/stillwater/" "$ORIGIN/../" _sw_settings_plugin_rpath "${MYSHELL_SKIA_RPATH}")
foreach(_plg power cooling)
    add_library(${_plg}_settings_plugin SHARED plugins/${_plg}_plugin.cpp)
    target_include_directories(${_plg}_settings_plugin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${_plg}_settings_plugin PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fno-rtti -fvisibility=hidden)
    target_link_libraries(${_plg}_settings_plugin PRIVATE sw::ui_kit sw::services sw::util)
    set_target_properties(${_plg}_settings_plugin PROPERTIES
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins"
        BUILD_WITH_INSTALL_RPATH ON
        INSTALL_RPATH "${_sw_settings_plugin_rpath}")
endforeach()
include(CTest)
if(BUILD_TESTING)
    add_executable(settings-registry-test tests/registry.cpp pages.cpp)
    target_include_directories(settings-registry-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-registry-test PRIVATE sw::util)
    add_test(NAME settings-registry COMMAND settings-registry-test)

    add_executable(settings-netusage-test tests/net_usage.cpp net_usage.cpp)
    target_include_directories(settings-netusage-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-netusage-test PRIVATE sw::plugins sw::net sw::util Threads::Threads)
    add_test(NAME settings-netusage COMMAND settings-netusage-test)

    add_executable(settings-screen-usage-test tests/screen_usage.cpp screen_usage.cpp)
    target_include_directories(settings-screen-usage-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-screen-usage-test PRIVATE sw::services sw::util Threads::Threads)
    add_test(NAME settings-screen-usage COMMAND settings-screen-usage-test)

    add_executable(settings-disk-cleanup-test tests/disk_cleanup.cpp)
    target_include_directories(settings-disk-cleanup-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-disk-cleanup-test PRIVATE sw::services sw::util Threads::Threads)
    add_test(NAME settings-disk-cleanup COMMAND settings-disk-cleanup-test)

    add_executable(settings-player-test tests/player_prefs.cpp)
    target_link_libraries(settings-player-test PRIVATE sw::video)
    add_test(NAME settings-player COMMAND settings-player-test)

    add_executable(settings-timers-test tests/timers.cpp)
    target_include_directories(settings-timers-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-timers-test PRIVATE sw::services)
    add_test(NAME settings-timers COMMAND settings-timers-test)

    add_executable(settings-fan-curve-test tests/fan_curve.cpp fan_curve.cpp)
    target_include_directories(settings-fan-curve-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-fan-curve-test PRIVATE sw::services)
    add_test(NAME settings-fan-curve COMMAND settings-fan-curve-test)

    add_executable(settings-energy-test tests/energy.cpp)
    target_include_directories(settings-energy-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-energy-test PRIVATE sw::services)
    add_test(NAME settings-energy COMMAND settings-energy-test)

    add_executable(settings-shortcuts-test tests/shortcuts.cpp shortcut_keys.cpp pointer_prefs.cpp)
    target_include_directories(settings-shortcuts-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-shortcuts-test PRIVATE sw::ui_kit sw::util PkgConfig::DEPS Threads::Threads)
    add_test(NAME settings-shortcuts COMMAND settings-shortcuts-test)

    add_executable(settings-fingerprint-pam-test tests/fingerprint_pam.cpp fingerprint_pam.cpp)
    target_include_directories(settings-fingerprint-pam-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME settings-fingerprint-pam COMMAND settings-fingerprint-pam-test)

    add_executable(settings-power-test tests/power_prefs.cpp power_prefs.cpp)
    target_include_directories(settings-power-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-power-test PRIVATE sw::util)
    add_test(NAME settings-power COMMAND settings-power-test)

    add_executable(settings-appearance-test tests/appearance_prefs.cpp appearance_prefs.cpp)
    target_include_directories(settings-appearance-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-appearance-test PRIVATE sw::util)
    add_test(NAME settings-appearance COMMAND settings-appearance-test)

    add_executable(settings-display-test tests/display_prefs.cpp display_prefs.cpp)
    target_include_directories(settings-display-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-display-test PRIVATE sw::util)
    add_test(NAME settings-display COMMAND settings-display-test)

    add_executable(settings-notices-test tests/notice_queue.cpp notice_queue.cpp)
    target_include_directories(settings-notices-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME settings-notices COMMAND settings-notices-test)

    add_executable(settings-bluetooth-test tests/bluetooth.cpp)
    target_include_directories(settings-bluetooth-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-bluetooth-test PRIVATE sw::services sw::util sw::ui_kit PkgConfig::DEPS Threads::Threads)
    add_test(NAME settings-bluetooth COMMAND settings-bluetooth-test)

    add_executable(settings-location-test tests/location.cpp)
    target_include_directories(settings-location-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-location-test PRIVATE sw::services sw::util sw::ui_kit PkgConfig::DEPS Threads::Threads)
    add_test(NAME settings-location COMMAND settings-location-test)

    add_executable(settings-damage-test tests/damage.cpp)
    target_include_directories(settings-damage-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(settings-damage-test PRIVATE -fno-rtti)
    target_link_libraries(settings-damage-test PRIVATE sw::ui_kit)
    set_target_properties(settings-damage-test PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${MYSHELL_SKIA_RPATH}")
    add_test(NAME settings-damage COMMAND settings-damage-test)

    add_executable(settings-network-test tests/network.cpp pages.cpp)
    target_include_directories(settings-network-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-network-test PRIVATE sw::services sw::util sw::ui_kit PkgConfig::DEPS Threads::Threads)
    add_test(NAME settings-network COMMAND settings-network-test)

    add_executable(settings-ime-transfer-test tests/ime_transfer.cpp ime_store.cpp)
    target_include_directories(settings-ime-transfer-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(settings-ime-transfer-test PRIVATE sw::plugins sw::services sw::util PkgConfig::DEPS ${CMAKE_DL_LIBS} Threads::Threads)
    add_test(NAME settings-ime-transfer COMMAND settings-ime-transfer-test)
endif()
