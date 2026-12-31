add_library(sw_util STATIC
    util/account.cpp
    util/app_entry.cpp
    util/appimage.cpp
    util/config.cpp
    util/desktop_launcher.cpp
    util/file_attribution.cpp
    util/gradient.cpp
    util/i18n.cpp
    util/icon_theme_spec.cpp
    util/icons.cpp
    util/kbd_backlight.cpp
    util/kit_svg.cpp
    util/lock_theme.cpp
    util/login_look.cpp
    util/map_provider.cpp
    util/pe_icon.cpp
    util/session_apps.cpp
    util/material_palette.cpp
    util/qsettings_ini.cpp
    util/shortcuts.cpp
    util/time_format.cpp
    util/usage.cpp
    util/window_buttons.cpp
    util/workspace_assignments.cpp
)
add_library(sw::util ALIAS sw_util)
sw_apply_lib_defaults(sw_util)

target_include_directories(sw_util PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
find_package(ZLIB REQUIRED)
target_link_libraries(sw_util PUBLIC ZLIB::ZLIB)

if(BUILD_TESTING OR MYSHELL_TESTS)
    # util/pe_icon.cpp on PE files it builds: bitmap and PNG icons, the encoder, cut and corrupted files
    add_executable(pe_icon_test tests/pe_icon_test.cpp)
    target_link_libraries(pe_icon_test PRIVATE sw::util)
    target_compile_options(pe_icon_test PRIVATE -Wall -Wextra)
    set_target_properties(pe_icon_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME pe_icon COMMAND pe_icon_test)

    # util/face.cpp (Visage over sd-bus) against a stand-in daemon on a private bus
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(FACE_SYSTEMD QUIET IMPORTED_TARGET libsystemd)
        find_program(FACE_DBUS_RUN_SESSION dbus-run-session)
        if(FACE_SYSTEMD_FOUND AND FACE_DBUS_RUN_SESSION)
            find_package(Threads REQUIRED)
            add_executable(face_test tests/face_test.cpp util/face.cpp)
            target_include_directories(face_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
            target_link_libraries(face_test PRIVATE PkgConfig::FACE_SYSTEMD Threads::Threads)
            target_compile_options(face_test PRIVATE -Wall -Wextra)
            set_target_properties(face_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
            add_test(NAME face COMMAND ${FACE_DBUS_RUN_SESSION} -- $<TARGET_FILE:face_test>)
        endif()
    endif()

    # util/tile_capacity.hpp and the interface layer's tiles (roles/tile_tree.hpp, header only); the tiling model's own test
    add_executable(tile_capacity_test tests/tile_capacity_test.cpp)
    target_link_libraries(tile_capacity_test PRIVATE sw::util)
    target_include_directories(tile_capacity_test PRIVATE ${CMAKE_SOURCE_DIR}/plugin/include ${CMAKE_SOURCE_DIR}/plugin/stillwater/roles)
    target_compile_options(tile_capacity_test PRIVATE -Wall -Wextra)
    set_target_properties(tile_capacity_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(lanes_test ${CMAKE_SOURCE_DIR}/tools/dwindle-lab/lanes_test.cpp)
    target_include_directories(lanes_test PRIVATE ${CMAKE_SOURCE_DIR}/plugin/include ${CMAKE_SOURCE_DIR}/plugin/stillwater/roles)
    target_compile_options(lanes_test PRIVATE -O2 -Wall -Wextra)
    set_target_properties(lanes_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME lanes COMMAND lanes_test)
    add_test(NAME tile_capacity COMMAND tile_capacity_test)

    add_executable(workspace_assignments_test tests/workspace_assignments_test.cpp)
    target_link_libraries(workspace_assignments_test PRIVATE sw::util)
    target_compile_options(workspace_assignments_test PRIVATE -Wall -Wextra)
    set_target_properties(workspace_assignments_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME workspace_assignments COMMAND workspace_assignments_test)

    # util/login_look.cpp: a person's look for the login screen, packed, laid out, and what is refused
    add_executable(login_look_test tests/login_look_test.cpp)
    target_link_libraries(login_look_test PRIVATE sw::util)
    target_compile_options(login_look_test PRIVATE -Wall -Wextra)
    set_target_properties(login_look_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME login_look COMMAND login_look_test)

    add_executable(window_buttons_test tests/window_buttons_test.cpp)
    target_link_libraries(window_buttons_test PRIVATE sw::util)
    target_compile_options(window_buttons_test PRIVATE -Wall -Wextra)
    set_target_properties(window_buttons_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME window_buttons COMMAND window_buttons_test)

    add_executable(i18n_test tests/i18n_test.cpp)
    target_link_libraries(i18n_test PRIVATE sw::util)
    target_compile_options(i18n_test PRIVATE -Wall -Wextra)
    set_target_properties(i18n_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME i18n COMMAND i18n_test)

    add_executable(time_format_test tests/time_format_test.cpp)
    target_link_libraries(time_format_test PRIVATE sw::util)
    target_compile_options(time_format_test PRIVATE -Wall -Wextra)
    set_target_properties(time_format_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME time_format COMMAND time_format_test)
endif()
