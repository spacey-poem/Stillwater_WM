cmake_minimum_required(VERSION 3.16)
project(stillwater-interface LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/DevOverrides.cmake)
if(NOT TARGET sw_util)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../libs ${CMAKE_CURRENT_BINARY_DIR}/libs)
endif()

# The Stillwater interface layer myshell-core loads (--plugin / MYSHELL_CORE_PLUGIN)
# and reloads whenever this file changes. plugin/starter is the template.
add_library(stillwater-interface SHARED
    interface.cpp
    iface_config.cpp
    ipc/server.cpp
    ipc/windows_json.cpp
    ipc/events.cpp
    ipc/session.cpp
    ipc/lock_controls.cpp
    ipc/palette.cpp
    ipc/timers.cpp
    ipc/palette_native.cpp
    ipc/palette_library.cpp
    ipc/palette_settings.cpp
    ipc/shell_bus_glue.cpp
    protocols/layer_shadow.cpp
    protocols/settings.cpp
    protocols/background_effect.cpp
    protocols/session_apps.cpp
    protocols/hero.cpp
    protocols/appmenu.cpp
    protocols/autocorrect.cpp
    protocols/capture_monitor.cpp
    roles/account_agent.cpp
    roles/tiling.cpp
    roles/capacity.cpp
    roles/launches.cpp
    roles/dialogs.cpp
    glue/x11_glue.cpp
    roles/x11_places.cpp
    roles/fixed_workspaces.cpp
    roles/game_workspace.cpp
    roles/agent_workspace.cpp
    roles/solo_workspaces.cpp
    roles/extra_outputs.cpp
    roles/output_previews.cpp
    roles/output_workspaces.cpp
    roles/pip.cpp
    roles/float_containers.cpp
    roles/floating.cpp
    roles/decoration.cpp
    roles/tile_drag.cpp
    roles/split_handles.cpp
    roles/overview.cpp
    roles/window_motion.cpp
    roles/glass_stills.cpp
    roles/swipe.cpp
    roles/user_switch.cpp
    policy/key_rules.cpp
    policy/keys.cpp
    policy/game_keys.cpp
    policy/languages.cpp
    policy/shortcuts.cpp
    policy/switcher.cpp
    policy/coming_going.cpp
    glue/login_look_glue.cpp
    policy/kbd_idle.cpp
    policy/rim_bench.cpp
    policy/supervisor.cpp
    policy/heartbeat.cpp
    policy/display_frame.cpp
    policy/layers.cpp
    policy/windows.cpp
    policy/usage.cpp
    glue/ui_glue.cpp
    glue/brightness_glue.cpp
    parts/bar_part.cpp
    parts/clipboard_part.cpp
    parts/file_watch.cpp
    glue/housekeeping_glue.cpp
    parts/comeback.cpp
    parts/keep_apps.cpp
    parts/sound_places.cpp
    parts/spatial_part.cpp
    glue/spatial_glue.cpp
    parts/shell_words.cpp
    parts/speech_part.cpp
    parts/osk_part.cpp
    glue/osk_glue.cpp
    glue/rotation_glue.cpp
    glue/speech_glue.cpp
    glue/web_agent_talk.cpp
    glue/comeback_glue.cpp
    parts/bar_right.cpp
    glue/control_glue.cpp
    glue/icon_menu_glue.cpp
    glue/bar_part_glue.cpp
    glue/topbar_glue.cpp
    glue/app_menu_glue.cpp
    glue/strip_menu_glue.cpp
    glue/drag_hover_glue.cpp
    glue/capture_program.cpp
    glue/picture_program.cpp
    glue/screenshot_glue.cpp
    glue/scroll_capture_glue.cpp
    glue/screencast_glue.cpp
    glue/notify_glue.cpp
    glue/polkit_glue.cpp
    glue/overlay_glue.cpp
    glue/cast_pick_glue.cpp
    glue/remote_desktop_glue.cpp
    parts/web_agent.cpp
    glue/web_agent_glue.cpp
    glue/web_agent_windows.cpp
    glue/hung_glue.cpp
    glue/session_glue.cpp
    glue/desktop_glue.cpp
    glue/theme_sync.cpp
    glue/reminder_glue.cpp
    glue/shell_actions.cpp
    styles/bar_style_registry.cpp
    glue/bar_style_glue.cpp
    glue/ext_glue.cpp
    glue/package_style_glue.cpp
    parts/icon_pack.cpp
    glue/app_icons_glue.cpp
    glue/system_glue.cpp
    glue/bar_menu_glue.cpp
    # The lock PIN's file and PAM check, shared with myshell-lock.
    ../../tools/lock/pin.cpp
)

target_include_directories(stillwater-interface PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/lock
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/spatial
)

# X11 windows' real processes (glue/x11_clients.cpp): libxcb, asked of xwayland-satellite's Xwayland.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(XCB QUIET IMPORTED_TARGET xcb)
endif()
target_sources(stillwater-interface PRIVATE glue/x11_clients.cpp)
if(XCB_FOUND)
    target_link_libraries(stillwater-interface PRIVATE PkgConfig::XCB)
    target_compile_definitions(stillwater-interface PRIVATE MYSHELL_HAVE_XCB)
endif()

target_link_libraries(stillwater-interface PRIVATE
    sw::plugins
    sw::util
    sw::services
    sw::display
    sw::speech
    ${CMAKE_DL_LIBS}
    pam
)

# Third-party plugins (ext/, docs/plugins.md): drawn on the kit, so only with Skia. The runtime,
# libstillwater_wasm (cargo build --release -p stillwater-wasm), is opened at run time, not linked:
# MYSHELL_WASM_LIB is where to look first (install.sh: $PREFIX/lib/stillwater).
get_filename_component(MYSHELL_WASM_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../target/release/libstillwater_wasm.so" ABSOLUTE)
set(MYSHELL_WASM_LIB "${MYSHELL_WASM_SRC}" CACHE FILEPATH "Where the interface layer opens the plugin runtime first")
target_include_directories(stillwater-interface PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../crates/plugin-runtime/include)
if(TARGET sw::shell_ui)
    target_sources(stillwater-interface PRIVATE ext/ext_host.cpp ext/ext_background.cpp ext/ext_draw.cpp ext/ext_bar.cpp ext/ext_popout.cpp ext/ext_system.cpp ext/swr_dl.cpp)
    target_link_libraries(stillwater-interface PRIVATE sw::plugin_draw)
    target_compile_definitions(stillwater-interface PRIVATE MYSHELL_WASM_LIB="${MYSHELL_WASM_LIB}")
else()
    target_sources(stillwater-interface PRIVATE ext/ext_stub.cpp)
endif()

if(TARGET sw::shell_ui)
    target_link_libraries(stillwater-interface PRIVATE sw::shell_ui)
    # Not $ORIGIN, unlike the programs: the core dlopens a copy of this library from
    # $XDG_RUNTIME_DIR (hot reload), where $ORIGIN would point. install.sh passes the installed
    # Skia directory ($PREFIX/lib/stillwater/skia); a dev build uses where Skia was found.
    set(MYSHELL_PLUGIN_SKIA_RPATH "" CACHE STRING "Absolute RPATH for Skia in the interface layer (empty: MYSHELL_SKIA_RPATH)")
    set(_sw_plugin_rpath "${MYSHELL_PLUGIN_SKIA_RPATH}")
    if(NOT _sw_plugin_rpath)
        set(_sw_plugin_rpath "${MYSHELL_SKIA_RPATH}")
    endif()
    if(_sw_plugin_rpath MATCHES "ORIGIN")
        message(WARNING "stillwater-interface: a relative Skia rpath (${_sw_plugin_rpath}) breaks after the core copies the plugin: set MYSHELL_PLUGIN_SKIA_RPATH to the installed Skia directory")
    endif()
    set_target_properties(stillwater-interface PROPERTIES
        INSTALL_RPATH "${_sw_plugin_rpath}"
        BUILD_WITH_INSTALL_RPATH ON
    )
endif()

# The protocol XMLs handed to the core's bridge: this project's protocols/,
# unless installed elsewhere (install.sh passes
# -DMYSHELL_PROTOCOLS_DIR=$PREFIX/share/myshell-core/protocols).
get_filename_component(MYSHELL_PROTOCOLS_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../protocols" ABSOLUTE)
set(MYSHELL_PROTOCOLS_DIR "${MYSHELL_PROTOCOLS_SRC}" CACHE PATH "Where the plugin reads the protocol XMLs at run time")
target_compile_definitions(stillwater-interface PRIVATE MYSHELL_PROTOCOLS_DIR="${MYSHELL_PROTOCOLS_DIR}")
# Where the system's helpers are (system/install.sh: myshell-audio-focus): install.sh passes its PREFIX.
set(STILLWATER_PREFIX "/usr/local" CACHE STRING "The install prefix")
target_compile_definitions(stillwater-interface PRIVATE STILLWATER_BINDIR="${STILLWATER_PREFIX}/bin")

# Only myshell_module_init is exported; nothing else can clash with the
# core or with the previous version still mapped during a reload.
set_target_properties(stillwater-interface PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_link_options(stillwater-interface PRIVATE -Wl,--no-undefined)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # STB_GNU_UNIQUE would make dlclose() a no-op and bind the next version
    # to this one's statics.
    target_compile_options(stillwater-interface PRIVATE -fno-gnu-unique)
endif()
target_compile_options(stillwater-interface PRIVATE -Wall -Wextra)

# A part that needs no core: run by hand or by ctest.
if(TARGET sw::shell_ui)
    add_executable(bar_right_test EXCLUDE_FROM_ALL parts/bar_right_test.cpp parts/bar_right.cpp)
    target_include_directories(bar_right_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../include)
    target_link_libraries(bar_right_test PRIVATE sw::shell_ui sw::services)
    set_target_properties(bar_right_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(icon_pack_test EXCLUDE_FROM_ALL parts/icon_pack_test.cpp parts/icon_pack.cpp)
    target_include_directories(icon_pack_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../include)
    target_link_libraries(icon_pack_test PRIVATE sw::shell_ui sw::services sw::plugins)
    set_target_properties(icon_pack_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(shell_words_test EXCLUDE_FROM_ALL parts/shell_words_test.cpp parts/shell_words.cpp)
    target_include_directories(shell_words_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/ui ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/shell_ui)
    target_link_libraries(shell_words_test PRIVATE sw::services)
    set_target_properties(shell_words_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(comeback_test EXCLUDE_FROM_ALL parts/comeback_test.cpp parts/comeback.cpp)
    target_include_directories(comeback_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../include)
    set_target_properties(comeback_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(file_watch_test EXCLUDE_FROM_ALL parts/file_watch_test.cpp parts/file_watch.cpp)
    target_include_directories(file_watch_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    set_target_properties(file_watch_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(keep_apps_test EXCLUDE_FROM_ALL parts/keep_apps_test.cpp parts/keep_apps.cpp)
    set_target_properties(keep_apps_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(web_agent_test EXCLUDE_FROM_ALL parts/web_agent_test.cpp parts/web_agent.cpp)
    target_include_directories(web_agent_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/util)
    set_target_properties(web_agent_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(sound_places_test EXCLUDE_FROM_ALL parts/sound_places_test.cpp parts/sound_places.cpp)
    target_include_directories(sound_places_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include ${CMAKE_CURRENT_SOURCE_DIR}/../../libs/spatial)
    set_target_properties(sound_places_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endif()
